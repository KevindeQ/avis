// The World ↔ host catalogue and sensor payloads (docs/tasks/13-network.md §13.12,
// docs/design/02a-world-host-protocol.md §3–§9)

#include "helpers/protocol_round_trip.h"

#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/protocol/world_host/capture.h"
#include "avis/network/protocol/world_host/lockstep.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/network/protocol/world_host/world_services.h"
#include "avis/network/qoi.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <variant>
#include <vector>

namespace
{
    using namespace avis::network;
    using namespace avis::network::protocol;
    using namespace avis::network::protocol::world_host;
    using avis::tests::bytes_of;
    using avis::tests::round_trip;

    camera_calibration pinhole()
    {
        return { .model = camera_model::pinhole,
                 .width = 1408,
                 .height = 376,
                 .fx = 552.55,
                 .fy = 552.55,
                 .cx = 682.05,
                 .cy = 238.77,
                 .k1 = -0.1,
                 .k2 = 0.02,
                 .k3 = 0.001,
                 .p1 = 0.0002,
                 .p2 = -0.0001 };
    }

    sensor_sample_header header_of(const sensor_kind kind)
    {
        sensor_sample_header header;
        header.sensor_id = 3;
        header.kind = kind;
        header.model = "raycast_mesh";
        header.step_index = 42;
        header.capture_time_ns = 840'000'000;
        header.capture_end_time_ns = 940'000'000;
        header.sensor_pose.position = { 10.0, -2.5, 1.8 };
        header.status = sample_status::degraded;
        header.status_message = "tile 17 not loaded";
        return header;
    }

    request_prefix prefix()
    {
        return { "ego", 12, 3 };
    }

    // An rgb8 image with gradients and some noise, rows of row_stride bytes (padding 0)
    std::vector<std::uint8_t>
        test_image(const std::uint32_t width, const std::uint32_t height, const std::size_t stride)
    {
        std::mt19937 random{ 7 };
        std::uniform_int_distribution<int> noise(0, 3);
        std::vector<std::uint8_t> pixels(stride * height, 0);
        for (std::uint32_t y = 0; y < height; ++y)
        {
            for (std::uint32_t x = 0; x < width; ++x)
            {
                std::uint8_t* const pixel = pixels.data() + stride * y + std::size_t{ x } * 3;
                pixel[0] = static_cast<std::uint8_t>(x * 255 / width + noise(random));
                pixel[1] = static_cast<std::uint8_t>(y * 255 / height);
                pixel[2] = static_cast<std::uint8_t>((x / 64 + y / 64) % 2 == 0 ? 40 : 200);
            }
        }
        return pixels;
    }

    template<typename T>
    protocol_error_kind encode_error(const T& message)
    {
        const auto encoded = encode_message(0, message);
        REQUIRE_FALSE(encoded.has_value());
        for (const auto kind : { protocol_error_kind::invalid_value,
                                 protocol_error_kind::payload_too_large,
                                 protocol_error_kind::truncated_payload })
        {
            if (is_error(encoded.error(), kind))
            {
                return kind;
            }
        }
        return protocol_error_kind::ok;
    }
} // namespace

TEST_CASE("Lockstep messages round trip", "[network][unit]")
{
    SECTION("advance, every status")
    {
        const auto request = round_trip(advance_request{ 5, 100'000'000, 20'000'000 });
        CHECK(request.simulation_time_ns == 100'000'000);
        CHECK(request.delta_time_ns == 20'000'000);

        advance_reply reply;
        reply.step_index = 5;
        reply.fault_message = "integrator diverged";
        reply.vehicle_state.simulation_time_ns = 100'000'000;
        reply.vehicle_state.pose.position = { 1.0, 2.0, 0.0 };
        reply.vehicle_state.speed = -1.5;
        reply.vehicle_state.discontinuity = true;
        reply.request_count = 2;
        reply.timings = { { "integrate", 120 }, { "publish", 30 } };
        for (const auto status : { phase_status::ok, phase_status::host_fault, phase_status::out_of_order })
        {
            reply.status = status;
            const advance_reply read = round_trip(reply);
            CHECK(read.status == status);
            CHECK(read.vehicle_state.discontinuity);
            CHECK(read.vehicle_state.speed == -1.5);
            CHECK(read.timings.size() == 2);
        }
        CHECK(round_trip(advance_reply{}).timings.empty());
    }

    SECTION("observe, populated and empty")
    {
        observe_request request;
        request.step_index = 5;
        request.simulation_time_ns = 100'000'000;
        request.sensor_ranges = { { 1, 10, 11 }, { 2, 4, 4 } };
        request.contacts = {
            { make_entity_id(entity_source::host, 2, 1), contact_type::vehicle, 0.05f, { 2.0f, 0.9f, 0.4f } },
            { no_entity, contact_type::kerb, 0.01f, { 1.0f, -0.8f, 0.0f } },
        };
        request.on_drivable = false;
        const observe_request read = round_trip(request);
        CHECK(read.sensor_ranges == request.sensor_ranges);
        REQUIRE(read.contacts.size() == 2);
        CHECK(read.contacts[0].type == contact_type::vehicle);
        CHECK(read.contacts[1].point == Eigen::Vector3f{ 1.0f, -0.8f, 0.0f });
        CHECK_FALSE(read.on_drivable);
        CHECK(round_trip(observe_request{}).contacts.empty());

        const auto reply = round_trip(observe_reply{ 5, phase_status::ok, "", 40, 47, 1, { { "decide", 900 } } });
        CHECK(reply.stream_first == 40);
        CHECK(reply.stream_end == 47);
        CHECK(reply.request_count == 1);
    }

    SECTION("host_status, every state and phase")
    {
        for (auto state = std::uint8_t{ 0 }; state <= static_cast<std::uint8_t>(host_state::faulted); ++state)
        {
            for (auto phase = std::uint8_t{ 0 }; phase <= static_cast<std::uint8_t>(host_phase::publishing); ++phase)
            {
                const host_status status{ static_cast<host_state>(state), 9, static_cast<host_phase>(phase), 1500, 1 };
                const host_status read = round_trip(status);
                CHECK(read.state == status.state);
                CHECK(read.phase == status.phase);
                CHECK(read.phase_elapsed_ms == 1500);
            }
        }
    }
}

TEST_CASE("Registration messages round trip", "[network][unit]")
{
    SECTION("register_vehicle, with and without a display model, every status")
    {
        CHECK(class_of(register_vehicle_request::type) == message_class::bulk_request);

        register_vehicle_request request;
        request.host_id = "ego";
        request.world_host_api_major = 1;
        request.world_host_api_minor = 0;
        request.contact_mesh = std::vector<std::uint8_t>(5000, 0x11);
        request.display_model = std::vector<std::uint8_t>(300, 0x22);
        request.privileged = { true, false };
        const register_vehicle_request read = round_trip(request);
        CHECK(read.contact_mesh.size() == 5000);
        REQUIRE(read.display_model.has_value());
        CHECK(read.display_model->size() == 300);
        CHECK(read.privileged.world_geometry);
        CHECK_FALSE(read.privileged.ideal_objects);
        CHECK_FALSE(round_trip(register_vehicle_request{}).display_model.has_value());

        for (auto status = std::uint8_t{ 0 }; status <= static_cast<std::uint8_t>(register_status::invalid_mesh);
             ++status)
        {
            const register_vehicle_reply reply{
                static_cast<register_status>(status),
                make_entity_id(entity_source::world, 0, 7),
                { { severity::warning, "contact_mesh", "not closed" } },
            };
            const register_vehicle_reply reply_read = round_trip(reply);
            CHECK(reply_read.status == reply.status);
            CHECK(reply_read.vehicle_entity == reply.vehicle_entity);
            CHECK(reply_read.diagnostics.size() == 1);
        }
    }

    SECTION("subscribe, one sensor of each kind, and empty")
    {
        sensor_subscription camera;
        camera.name = "front";
        camera.kind = sensor_kind::camera;
        camera.model = "rasterized_camera";
        camera.mount.position = { 1.5, 0.0, 1.6 };
        camera.rate_hz = 10.0f;
        camera.phase_ns = 5'000'000;
        camera.kind_parameters = camera_kind_parameters{ .width = 1408,
                                                         .height = 376,
                                                         .format = pixel_format::rgb8,
                                                         .encoding = image_encoding::qoi,
                                                         .calibration = pinhole(),
                                                         .max_distance = 300.0f,
                                                         .see_own_vehicle = true };
        camera.parameters = "exposure: auto\n";

        sensor_subscription lidar;
        lidar.name = "roof";
        lidar.kind = sensor_kind::lidar;
        lidar.model = "raycast_mesh";
        lidar.kind_parameters = lidar_kind_parameters{ .encoding = lidar_encoding::quantized16,
                                                       .channels = lidar_channels::intensity | lidar_channels::ring };

        sensor_subscription gnss;
        gnss.name = "ins";
        gnss.kind = sensor_kind::gnss_imu;
        gnss.model = "ideal_gnss_imu";
        gnss.pose_binding = pose_binding::vehicle;
        gnss.kind_parameters = no_fields{};

        sensor_subscription infrastructure = camera;
        infrastructure.name = "gantry";
        infrastructure.pose_binding = pose_binding::world;
        infrastructure.rate_hz.reset();
        infrastructure.kind_parameters = camera_kind_parameters{};

        const subscribe_request read = round_trip(subscribe_request{ "ego", { camera, lidar, gnss, infrastructure } });
        REQUIRE(read.sensors.size() == 4);
        const auto& camera_read = std::get<camera_kind_parameters>(read.sensors[0].kind_parameters);
        CHECK(camera_read.width == std::optional<std::uint32_t>{ 1408 });
        CHECK(camera_read.encoding == std::optional{ image_encoding::qoi });
        REQUIRE(camera_read.calibration.has_value());
        CHECK(camera_read.calibration->k3 == 0.001);
        CHECK(camera_read.see_own_vehicle);
        CHECK(read.sensors[0].phase_ns == 5'000'000);
        const auto& lidar_read = std::get<lidar_kind_parameters>(read.sensors[1].kind_parameters);
        CHECK(lidar_read.channels == std::optional{ lidar_channels::intensity | lidar_channels::ring });
        CHECK(std::holds_alternative<no_fields>(read.sensors[2].kind_parameters));
        CHECK(read.sensors[3].pose_binding == pose_binding::world);
        CHECK_FALSE(read.sensors[3].rate_hz.has_value());
        CHECK_FALSE(std::get<camera_kind_parameters>(read.sensors[3].kind_parameters).width.has_value());

        CHECK(round_trip(subscribe_request{ "ego", {} }).sensors.empty());
    }

    SECTION("kind parameters of another kind are refused")
    {
        sensor_subscription lidar;
        lidar.kind = sensor_kind::lidar;
        lidar.kind_parameters = camera_kind_parameters{};
        CHECK(encode_error(subscribe_request{ "ego", { lidar } }) == protocol_error_kind::invalid_value);
        CHECK(std::holds_alternative<lidar_kind_parameters>(default_kind_parameters(sensor_kind::lidar)));
    }

    SECTION("subscribe_reply, accepted and refused")
    {
        subscribe_reply reply;
        reply.sensors = {
            { "front", 1, "avis/s/world/w/sensor/ego/1", "rate_hz: 10\n", pinhole(), {} },
            { "roof",
              2,
              "avis/s/world/w/sensor/ego/2",
              "rate_hz: 50\n",
              std::nullopt,
              { { severity::warning, "sensors[1].rate_hz", "clamped to the step rate" } } },
        };
        const subscribe_reply read = round_trip(reply);
        REQUIRE(read.sensors.size() == 2);
        CHECK(read.sensors[0].calibration.has_value());
        CHECK_FALSE(read.sensors[1].calibration.has_value());
        CHECK(read.sensors[1].diagnostics.size() == 1);

        const subscribe_reply refused = round_trip(
            subscribe_reply{
                subscribe_status::refused, {}, { { severity::error, "sensors[0].model", "unknown model" } } });
        CHECK(refused.status == subscribe_status::refused);
        CHECK(refused.diagnostics.size() == 1);
    }
}

TEST_CASE("Sensor samples round trip", "[network][unit]")
{
    SECTION("camera_image")
    {
        camera_image image;
        image.header = header_of(sensor_kind::camera);
        image.width = 4;
        image.height = 2;
        image.format = pixel_format::rgb8;
        image.row_stride = 16;
        image.data = std::vector<std::uint8_t>(32, 0x80);
        image.calibration = pinhole();
        const camera_image read = round_trip(image);
        CHECK(read.header.capture_end_time_ns == std::optional<std::int64_t>{ 940'000'000 });
        CHECK(read.header.status == sample_status::degraded);
        CHECK(read.data.size() == 32);
        CHECK(read.calibration.fx == 552.55);

        camera_image empty;
        empty.header.status = sample_status::no_data;
        CHECK(round_trip(empty).data.empty());
    }

    SECTION("a header of another kind is refused both ways")
    {
        camera_image image;
        image.header.kind = sensor_kind::lidar;
        CHECK(encode_error(image) == protocol_error_kind::invalid_value);

        // A lidar header in a camera_image frame
        lidar_points points;
        const auto lidar_frame = encode_message(0, points);
        REQUIRE(lidar_frame.has_value());
        std::vector<std::byte> bytes = bytes_of(*lidar_frame);
        // message_type is the u16 at offset 8 (framing.h)
        bytes[8] = static_cast<std::byte>(static_cast<std::uint16_t>(message_type::camera_image) & 0xff);
        bytes[9] = static_cast<std::byte>(static_cast<std::uint16_t>(message_type::camera_image) >> 8);
        const auto decoded = decode_message<camera_image>(bytes);
        REQUIRE_FALSE(decoded.has_value());
        CHECK(is_error(decoded.error(), protocol_error_kind::invalid_value));
    }

    SECTION("gnss_imu_record, with and without raw sub-records")
    {
        gnss_imu_record record;
        record.header = header_of(sensor_kind::gnss_imu);
        record.position_wgs84 = { 48.9844, 8.3906, 112.4 };
        record.position_run = { 10.0, 20.0, 0.3 };
        record.velocity = { 8.0, 0.1, 0.0 };
        record.attitude = Eigen::Quaterniond{ Eigen::AngleAxisd{ 0.3, Eigen::Vector3d::UnitZ() } };
        record.heading = 1.27;
        record.position_accuracy = { 0.02f, 0.02f, 0.05f };
        record.heading_accuracy = 0.001f;
        record.fix_type = gnss_fix_type::rtk_fixed;
        record.raw_imu = raw_imu{ { 0.0, 0.0, 0.01 }, { 0.1, 0.0, 9.81 } };
        record.raw_gnss = raw_gnss{ 14, 0.8f, 1.2f };
        const gnss_imu_record read = round_trip(record);
        CHECK(read.fix_type == gnss_fix_type::rtk_fixed);
        CHECK(read.attitude.coeffs() == record.attitude.coeffs());
        REQUIRE(read.raw_gnss.has_value());
        CHECK(read.raw_gnss->satellites == 14);

        gnss_imu_record plain;
        const gnss_imu_record plain_read = round_trip(plain);
        CHECK_FALSE(plain_read.raw_imu.has_value());
        CHECK_FALSE(plain_read.raw_gnss.has_value());
    }
}

TEST_CASE(
    "A 120,000-point quantized16 sweep with intensity is about 0.85 MB and decodes within 2.5 mm", "[network][unit]")
{
    constexpr std::uint32_t count = 120'000;
    std::mt19937 random{ 64 };
    std::uniform_real_distribution<float> azimuth(-3.14159f, 3.14159f);
    std::uniform_real_distribution<float> range(1.0f, 120.0f);
    std::uniform_real_distribution<float> elevation(-0.43f, 0.035f);

    std::vector<Eigen::Vector3f> originals;
    originals.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        const float a = azimuth(random);
        const float e = elevation(random);
        const float r = range(random);
        originals.emplace_back(r * std::cos(e) * std::cos(a), r * std::cos(e) * std::sin(a), r * std::sin(e));
    }

    lidar_points points;
    points.header = header_of(sensor_kind::lidar);
    points.encoding = lidar_encoding::quantized16;
    points.point_count = count;
    points.channels = lidar_channels::intensity;
    auto quantized = quantize_positions(originals);
    REQUIRE(quantized.has_value());
    points.quantized_positions = std::move(*quantized);
    points.intensity.resize(count);
    for (std::uint32_t i = 0; i < count; ++i)
    {
        points.intensity[i] = static_cast<std::uint8_t>(i % 251);
    }

    const auto encoded = encode_message(0, points);
    REQUIRE(encoded.has_value());
    const double size = static_cast<double>(encoded->size());
    CHECK(size > 0.85e6 * 0.95);
    CHECK(size < 0.85e6 * 1.05);

    const auto decoded = decode_message<lidar_points>(bytes_of(*encoded));
    REQUIRE(decoded.has_value());
    const auto positions = decode_positions(decoded->second);
    REQUIRE(positions.has_value());
    REQUIRE(positions->size() == count);
    float worst = 0.0f;
    for (std::uint32_t i = 0; i < count; ++i)
    {
        worst = std::max(worst, ((*positions)[i] - originals[i]).cwiseAbs().maxCoeff());
    }
    CHECK(worst <= 0.0025f + 1e-5f);
    CHECK(decoded->second.intensity == points.intensity);
    CHECK(channel(decoded->second, lidar_channels::intensity).size() == count);
    CHECK(channel(decoded->second, lidar_channels::ring).empty());
}

TEST_CASE("Lidar channel blocks follow the positions in bit order", "[network][unit]")
{
    lidar_points points;
    points.encoding = lidar_encoding::quantized16;
    points.point_count = 2;
    points.channels = lidar_channels::label | lidar_channels::intensity | lidar_channels::time_offset |
                      lidar_channels::color | lidar_channels::ring;
    points.quantized_positions = { { 1, 2, 3 }, { -1, -2, -3 } };
    points.intensity = { 0xa1, 0xa2 };
    points.ring = { 0xb1, 0xb2 };
    points.colors = { { 0xc1, 0xc2, 0xc3, 0xc4 }, { 0xc5, 0xc6, 0xc7, 0xc8 } };
    points.time_offsets = { 0x0d0d0d01, -1 };
    points.labels = { 0x0e01, 0x0e02 };

    const auto encoded = encode_message(0, points);
    REQUIRE(encoded.has_value());
    const auto all = bytes_of(*encoded);
    const std::vector<std::byte> tail(all.end() - 36, all.end()); // 12 + 2 + 2 + 8 + 8 + 4
    CHECK(
        avis::tests::to_hex(tail) == avis::tests::compact_hex(
                                         "010002000300 fffffeff fdff" // positions, i16x3 each
                                         " a1a2" // intensity
                                         " b1b2" // ring
                                         " c1c2c3c4 c5c6c7c8" // color
                                         " 010d0d0d ffffffff" // time_offset
                                         " 010e 020e")); // label

    const lidar_points read = round_trip(points);
    CHECK(read.labels == points.labels);
    CHECK(read.colors == points.colors);
    CHECK(read.positions.empty());
    CHECK(channel(read, lidar_channels::color).size() == 8);
    CHECK(channel(read, lidar_channels::time_offset).size() == 8);

    SECTION("float32 positions")
    {
        lidar_points floats;
        floats.encoding = lidar_encoding::float32;
        floats.point_count = 2;
        floats.positions = { { 1.0f, 2.0f, 3.0f }, { -0.5f, 0.25f, 100.0f } };
        const auto positions = decode_positions(round_trip(floats));
        REQUIRE(positions.has_value());
        CHECK(*positions == floats.positions);
    }

    SECTION("blocks the mask or the encoding leaves out must be empty, the rest point_count long")
    {
        lidar_points extra = points;
        extra.channels = lidar_channels::intensity;
        CHECK(encode_error(extra) == protocol_error_kind::invalid_value);

        lidar_points wrong_encoding = points;
        wrong_encoding.positions = { { 0.0f, 0.0f, 0.0f } };
        CHECK(encode_error(wrong_encoding) == protocol_error_kind::invalid_value);

        lidar_points short_block = points;
        short_block.labels.pop_back();
        CHECK(encode_error(short_block) == protocol_error_kind::invalid_value);
    }

    SECTION("quantize_positions refuses what an i16 can't hold")
    {
        const std::vector<Eigen::Vector3f> far{ { 170.0f, 0.0f, 0.0f } };
        CHECK(is_error(quantize_positions(far).error(), protocol_error_kind::invalid_value));
        CHECK(quantize_positions(far, 0.01f).has_value());
        const std::vector<Eigen::Vector3f> nan{ { std::nanf(""), 0.0f, 0.0f } };
        CHECK(is_error(quantize_positions(nan).error(), protocol_error_kind::invalid_value));
        CHECK(is_error(quantize_positions(far, 0.0f).error(), protocol_error_kind::invalid_value));
    }
}

TEST_CASE("A 1408 × 376 rgb8 image: raw ≈ 1.6 MB, QOI lossless, decode_pixels identical", "[network][unit]")
{
    constexpr std::uint32_t width = 1408;
    constexpr std::uint32_t height = 376;
    const std::vector<std::uint8_t> pixels = test_image(width, height, width * 3);

    camera_image raw;
    raw.header = header_of(sensor_kind::camera);
    raw.width = width;
    raw.height = height;
    raw.format = pixel_format::rgb8;
    raw.encoding = image_encoding::raw;
    raw.row_stride = width * 3;
    raw.data = pixels;
    raw.calibration = pinhole();

    const auto raw_frame = encode_message(0, raw);
    REQUIRE(raw_frame.has_value());
    const double raw_size = static_cast<double>(raw_frame->size());
    CHECK(raw_size > 1.6e6 * 0.95);
    CHECK(raw_size < 1.6e6 * 1.05);

    camera_image qoi = raw;
    qoi.encoding = image_encoding::qoi;
    qoi.row_stride = 0;
    auto encoded = qoi_encode(pixels, width, height, 3, width * 3);
    REQUIRE(encoded.has_value());
    qoi.data = std::move(*encoded);
    const auto qoi_frame = encode_message(0, qoi);
    REQUIRE(qoi_frame.has_value());
    CHECK(qoi_frame->size() < raw_frame->size());

    const auto raw_read = decode_message<camera_image>(bytes_of(*raw_frame));
    const auto qoi_read = decode_message<camera_image>(bytes_of(*qoi_frame));
    REQUIRE(raw_read.has_value());
    REQUIRE(qoi_read.has_value());
    const auto raw_pixels = decode_pixels(raw_read->second);
    const auto qoi_pixels = decode_pixels(qoi_read->second);
    REQUIRE(raw_pixels.has_value());
    REQUIRE(qoi_pixels.has_value());
    CHECK(raw_pixels->pixels == pixels);
    CHECK(qoi_pixels->pixels == raw_pixels->pixels);
    CHECK(qoi_pixels->width == width);
    CHECK(qoi_pixels->format == pixel_format::rgb8);

    SECTION("a padded raw image decodes to the same pixels")
    {
        camera_image padded = raw;
        padded.row_stride = width * 3 + 64;
        padded.data = test_image(width, height, padded.row_stride);
        const auto padded_pixels = decode_pixels(padded);
        REQUIRE(padded_pixels.has_value());
        CHECK(padded_pixels->pixels == pixels);
    }

    SECTION("what decode_pixels refuses")
    {
        camera_image bad = raw;
        bad.data.pop_back();
        CHECK(is_error(decode_pixels(bad).error(), protocol_error_kind::invalid_value));
        bad = raw;
        bad.row_stride = width * 3 - 1;
        CHECK(is_error(decode_pixels(bad).error(), protocol_error_kind::invalid_value));
        bad = qoi;
        bad.width = width - 1;
        CHECK(is_error(decode_pixels(bad).error(), protocol_error_kind::invalid_value));
        bad = qoi;
        bad.format = pixel_format::gray8;
        CHECK(is_error(decode_pixels(bad).error(), protocol_error_kind::invalid_value));
        bad = qoi;
        bad.encoding = image_encoding::png;
        CHECK(is_error(decode_pixels(bad).error(), protocol_error_kind::invalid_value));
    }

    SECTION("other formats decode raw")
    {
        camera_image depth;
        depth.width = 3;
        depth.height = 2;
        depth.format = pixel_format::depth_f32;
        depth.row_stride = 12;
        depth.data = std::vector<std::uint8_t>(24, 0x3f);
        const auto depth_pixels = decode_pixels(depth);
        REQUIRE(depth_pixels.has_value());
        CHECK(depth_pixels->pixels.size() == 24);
    }
}

TEST_CASE("World services round trip", "[network][unit]")
{
    SECTION("world_info")
    {
        CHECK(round_trip(world_info_request{ prefix() }).prefix == prefix());

        world_info_reply reply;
        reply.name = "KITTI-360 drive 0018";
        reply.provenance = "kitti360/2013_05_28_drive_0018_sync";
        reply.run_frame.anchor_cell = 0x1234;
        reply.extent = { 1, 2, 3, 4 };
        reply.classes = { { 1, "road", true, true, 0.3f }, { 2, "building", false, false, 0.0f } };
        reply.materials = { { 1, 0.9f, 0.012f } };
        reply.accuracies = { { 1, 0.05f, 0.08f } };
        const world_info_reply read = round_trip(reply);
        CHECK(read.anchor_level == 16);
        CHECK(read.tile_level == 20);
        CHECK(read.h_up == 2.0f);
        CHECK(read.h_down == 5.0f);
        REQUIRE(read.classes.size() == 2);
        CHECK(read.classes[0].drivable);
        CHECK(read.accuracies[0].vertical == 0.08f);
        CHECK(round_trip(world_info_reply{}).classes.empty());
    }

    SECTION("ground, points and corridor")
    {
        const auto points = round_trip(
            ground_request{
                prefix(),
                ground_points{ { { 1.0, 2.0, 0.5 }, { 1.0, 3.6, 0.5 }, { 3.8, 2.0, 0.5 }, { 3.8, 3.6, 0.5 } } } });
        REQUIRE(std::holds_alternative<ground_points>(points.query));
        CHECK(std::get<ground_points>(points.query).points.size() == 4);

        const auto corridor = round_trip(
            ground_request{
                prefix(),
                ground_corridor{ { { { 0.0, 0.0, 0.0 }, { 50.0, 0.0, 0.0 } }, 12.0f }, 0, { "known/key" } } });
        REQUIRE(std::holds_alternative<ground_corridor>(corridor.query));
        CHECK(std::get<ground_corridor>(corridor.query).corridor.width == 12.0f);
        CHECK(std::get<ground_corridor>(corridor.query).known_keys.size() == 1);

        ground_reply reply;
        reply.samples = { { false, 0.31, { 0.0f, 0.0f, 1.0f }, 1, 1, true }, { true, 0.0, {}, 0, 0, false } };
        reply.tiles = { { 77, 0x1234, 0x0123456789abcdefull, { 1.0, 2.0, 3.0 }, { 0, 0, -1 }, { 30, 30, 4 }, "k" } };
        reply.anchors = { { 0x1234, { 100.0, 200.0, 0.0 }, Eigen::Quaterniond::Identity() } };
        const ground_reply read = round_trip(reply);
        REQUIRE(read.samples.size() == 2);
        CHECK(read.samples[1].no_ground);
        CHECK(read.samples[0].height == 0.31);
        CHECK(read.tiles[0].hash == 0x0123456789abcdefull);
        CHECK(read.anchors.size() == 1);
    }

    SECTION("an unknown variant index is refused")
    {
        const auto encoded = encode_message(0, ground_request{ prefix(), ground_points{} });
        REQUIRE(encoded.has_value());
        auto bytes = bytes_of(*encoded);
        // The index is the byte before the empty points' u32 count, at the payload's end
        const std::size_t index_offset = encoded->size() - 4 - 1;
        REQUIRE(bytes[index_offset] == std::byte{ 0 });
        bytes[index_offset] = std::byte{ 2 };
        const auto decoded = decode_message<ground_request>(bytes);
        REQUIRE_FALSE(decoded.has_value());
        CHECK(is_error(decoded.error(), protocol_error_kind::invalid_value));
    }

    SECTION("route, plain and timed")
    {
        const auto request = round_trip(route_request{ prefix(), std::nullopt, true });
        CHECK_FALSE(request.name.has_value());
        CHECK(request.timed);
        CHECK(round_trip(route_request{ prefix(), "recorded_drive", false }).name == "recorded_drive");

        route_reply reply;
        reply.name = "recorded_drive";
        reply.points = { { 0, 0, 0 }, { 10, 0, 0 }, { 20, 5, 0 } };
        reply.speed_hints = { 8.0f, 8.5f, 7.0f };
        reply.length = 21.2;
        CHECK_FALSE(round_trip(reply).poses.has_value());
        reply.poses = std::vector<timed_pose>{ { 0, {} }, { 100'000'000, {} } };
        const route_reply read = round_trip(reply);
        REQUIRE(read.poses.has_value());
        CHECK(read.poses->at(1).time_ns == 100'000'000);
        CHECK(read.speed_hints.size() == 3);
    }
}

TEST_CASE("Privileged requests round trip", "[network][unit]")
{
    SECTION("world_geometry, circle and corridor")
    {
        world_geometry_request request;
        request.prefix = prefix();
        request.region = circle{ { 1.0, 2.0, 0.0 }, 150.0f };
        request.filter = keys::tile_filter::drivable;
        request.lod = 18;
        request.known_keys = { "a", "b" };
        const world_geometry_request read = round_trip(request);
        REQUIRE(std::holds_alternative<circle>(read.region));
        CHECK(std::get<circle>(read.region).radius == 150.0f);
        CHECK(read.filter == keys::tile_filter::drivable);
        CHECK(read.known_keys.size() == 2);

        request.region = corridor{ { { 0, 0, 0 }, { 100, 0, 0 } }, 30.0f };
        request.known_keys.clear();
        CHECK(std::holds_alternative<corridor>(round_trip(request).region));

        world_geometry_reply reply;
        reply.tiles = { tile_handle{ .tile_id = 5, .key = "avis/world/w/tile/5/20/0123456789abcdef/all" } };
        reply.anchors = { { 0x99, { 1, 2, 3 }, Eigen::Quaterniond::Identity() } };
        CHECK(round_trip(reply).tiles.at(0).tile_id == 5);

        const auto refused = round_trip(
            world_geometry_reply{ request_status::refused,
                                  { { severity::error, "privileged.world_geometry", "switched off" } },
                                  {},
                                  {} });
        CHECK(refused.status == request_status::refused);
        CHECK(refused.diagnostics.size() == 1);
    }

    SECTION("tile_payload, with and without normals")
    {
        CHECK(class_of(tile_payload::type) == message_class::bulk_reply);

        tile_payload payload;
        payload.positions = { { 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 1, 1, 0.1f } };
        payload.indices = { 0, 1, 2, 2, 1, 3 };
        payload.face_class = { 1, 1 };
        payload.face_material = { 3, 3 };
        payload.face_filled = { 0, 1 };
        const tile_payload read = round_trip(payload);
        CHECK(read.indices.size() == 6);
        CHECK(read.face_filled == std::vector<std::uint8_t>{ 0, 1 });
        CHECK_FALSE(read.normals.has_value());
        payload.normals = std::vector<Eigen::Vector3f>(4, Eigen::Vector3f::UnitZ());
        CHECK(round_trip(payload).normals->size() == 4);
    }

    SECTION("ideal_objects request, reply and record")
    {
        ideal_objects_request request;
        request.prefix = prefix();
        request.range = 80.0f;
        request.classes = { 10, 11 };
        request.noise = object_noise{ 0.1f, 0.01f, 0.05f, 0.02f };
        const ideal_objects_request read = round_trip(request);
        CHECK_FALSE(read.origin.has_value());
        CHECK(read.range == std::optional{ 80.0f });
        CHECK(read.occlusion == occlusion_mode::mesh);
        CHECK(read.min_visible == 0.1f);
        REQUIRE(read.noise.has_value());
        CHECK(read.noise->dropout_probability == 0.05f);

        ideal_objects_request exact;
        exact.origin = pose{};
        exact.occlusion = occlusion_mode::none;
        exact.frame = object_frame::run;
        CHECK(round_trip(exact).frame == object_frame::run);

        ideal_objects_reply reply;
        reply.step_index = 12;
        reply.simulation_time_ns = 240'000'000;
        reply.effective_range = 60.0f;
        reply.diagnostics = { { severity::warning, "range", "limited to the active set's radius" } };
        reply.objects = {
            { 1001,
              10,
              { 12.0, 3.0, 0.8 },
              { 4.5f, 1.8f, 1.5f },
              0.1f,
              { 5.0f, 0, 0 },
              {},
              1.0f,
              object_origin::recorded_actor },
            { make_entity_id(entity_source::host, 1, 1),
              10,
              {},
              {},
              0.0f,
              {},
              {},
              1.0f,
              object_origin::hosted_vehicle },
        };
        const ideal_objects_reply reply_read = round_trip(reply);
        REQUIRE(reply_read.objects.size() == 2);
        CHECK(reply_read.objects[1].origin_type == object_origin::hosted_vehicle);
        CHECK(reply_read.effective_range == std::optional{ 60.0f });

        const ideal_objects_record record = round_trip(ideal_objects_record{ request, reply });
        CHECK(record.request.prefix == prefix());
        CHECK(record.reply.objects.size() == 2);
    }
}

TEST_CASE("Capture messages round trip", "[network][unit]")
{
    capture_request request;
    request.kind = sensor_kind::camera;
    request.model = "rasterized_camera";
    request.world_pose.position = { 5.0, 5.0, 10.0 };
    request.kind_parameters = camera_kind_parameters{ .width = 640, .height = 480 };
    request.recorded_frame = true;
    const capture_request read = round_trip(request);
    CHECK(read.recorded_frame);
    CHECK(std::get<camera_kind_parameters>(read.kind_parameters).height == std::optional<std::uint32_t>{ 480 });

    request.kind = sensor_kind::gnss_imu;
    CHECK(encode_error(request) == protocol_error_kind::invalid_value);
    request.kind_parameters = no_fields{};
    CHECK(round_trip(request).kind == sensor_kind::gnss_imu);

    capture_reply reply;
    reply.header = header_of(sensor_kind::camera);
    reply.capture_id = "c1";
    reply.sample_key = "avis/s/world/w/capture/c1/sample";
    reply.recorded_key = "avis/s/world/w/capture/c1/recorded";
    const capture_reply reply_read = round_trip(reply);
    CHECK(reply_read.recorded_key == reply.recorded_key);
    CHECK(reply_read.header.model == "raycast_mesh");
    CHECK(
        round_trip(capture_reply{ request_status::refused, {}, {}, "", "", std::nullopt }).status ==
        request_status::refused);
}

TEST_CASE("A ground_reply of 1,000 points is small; a timed 20-minute route fits the bulk class", "[network][unit]")
{
    ground_reply ground;
    ground.samples.assign(1000, ground_sample{ false, 0.3, Eigen::Vector3f::UnitZ(), 1, 1, true });
    const auto ground_frame = encode_message(0, ground);
    REQUIRE(ground_frame.has_value());
    CHECK(ground_frame->size() < std::size_t{ 64 } << 10);

    CHECK(class_of(route_reply::type) == message_class::bulk_reply);
    route_reply route;
    route.name = "recorded_drive";
    route.points.assign(12'000, Eigen::Vector3d{ 1.0, 2.0, 3.0 });
    route.speed_hints.assign(12'000, 8.0f);
    route.poses = std::vector<timed_pose>(20 * 60 * 10);
    for (std::size_t i = 0; i < route.poses->size(); ++i)
    {
        (*route.poses)[i].time_ns = static_cast<std::int64_t>(i) * 100'000'000;
    }
    const auto route_frame = encode_message(0, route);
    REQUIRE(route_frame.has_value());
    CHECK(route_frame->size() < bulk_limit);
    const auto decoded = decode_message<route_reply>(bytes_of(*route_frame));
    REQUIRE(decoded.has_value());
    CHECK(decoded->second.poses->size() == 12'000);
    CHECK(decoded->second.poses->back().time_ns == 11'999ll * 100'000'000);
}
