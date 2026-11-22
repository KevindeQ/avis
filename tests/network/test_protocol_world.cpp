// The Workbench ↔ World catalogue (docs/tasks/13-network.md §13.11, docs/design/02-communication.md §5.2–§5.7, §5.10)

#include "helpers/protocol_round_trip.h"

#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/protocol/world/asset.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world/discovery.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace
{
    using namespace avis::network;
    using namespace avis::network::protocol;
    using avis::tests::bytes_of;
    using avis::tests::compact_hex;
    using avis::tests::round_trip;
    using avis::tests::to_hex;

    world_host::sensor_model_info lidar_model(std::string schema)
    {
        return { .name = "raycast_mesh",
                 .version = "1.0.0",
                 .kind = world_host::sensor_kind::lidar,
                 .pose_bindings = { world_host::pose_binding::vehicle, world_host::pose_binding::world },
                 .world_content = { world_host::world_content::mesh, world_host::world_content::reflectivity },
                 .parameters_schema = std::move(schema),
                 .privileged = false,
                 .default_rate_hz = 10.0f };
    }

    world::world_entry sample_world(const std::size_t names, const std::string& suffix)
    {
        world::world_entry entry;
        entry.world_id = "kitti360_drive_" + suffix;
        entry.name = "KITTI-360 drive " + suffix;
        entry.manifest_hash = "5b1e0123456789abcdef0123456789ab";
        entry.extent.cells = { 0x1000'0000'0000'0001ull, 0x1000'0000'0000'0002ull };
        entry.extent.wgs84_min = { 48.98, 8.39 };
        entry.extent.wgs84_max = { 49.01, 8.45 };
        entry.capabilities = { world::world_capability::recorded_actors, world::world_capability::textures };
        for (std::size_t index = 0; index < names; ++index)
        {
            entry.routes.push_back(std::format("route_{:04}_{}", index, suffix));
            entry.spawns.push_back(std::format("spawn_{:04}_{}", index, suffix));
        }
        entry.recorded_time = { 0, 145'000'000'000 };
        entry.main_drive = "2013_05_28_drive_0000";
        return entry;
    }

    vehicle_state spawn_state()
    {
        vehicle_state state;
        state.pose.position = { 12.0, -3.5, 0.25 };
        state.pose.orientation = Eigen::Quaternionf{ 0.7071068f, 0.0f, 0.0f, 0.7071068f };
        state.speed = 0.0;
        return state;
    }
} // namespace

TEST_CASE("World discovery messages round trip", "[network][unit]")
{
    SECTION("describe_request")
    {
        const auto read = round_trip(world::describe_request{ .protocol_major = 1, .protocol_minor = 2 });
        CHECK(read.protocol_major == 1);
        CHECK(read.protocol_minor == 2);
        CHECK(world::describe_request::type == message_type::world_describe_request);
    }

    SECTION("describe_reply, populated")
    {
        world::describe_reply reply;
        reply.world_id = "local-world";
        reply.world_version = "0.2.0";
        reply.host_name = "lab-pc-3";
        reply.protocol_major = 1;
        reply.world_host_api_major = 1;
        reply.world_host_api_minor = 3;
        reply.binding = { binding_state::bound, "0123456789abcdef" };
        reply.worlds = { sample_world(3, "0000"), sample_world(0, "0002") };
        reply.datum = { 0, 2020.0 };
        reply.sensor_models = { lidar_model("type: object\n") };
        reply.world_services = { "world_info", "ground", "route" };
        reply.privileged_requests = { "world_geometry", "ideal_objects" };
        reply.gpu = { "NVIDIA RTX 4090", world::required_gpu_features };
        reply.debug_mode = { true, 600'000 };

        const world::describe_reply read = round_trip(reply);
        CHECK(read.binding.state == binding_state::bound);
        CHECK(read.binding.session_id == "0123456789abcdef");
        REQUIRE(read.worlds.size() == 2);
        CHECK(read.worlds[0].routes.size() == 3);
        CHECK(read.worlds[0].extent.wgs84_max == Eigen::Vector2d{ 49.01, 8.45 });
        CHECK(read.worlds[1].spawns.empty());
        REQUIRE(read.sensor_models.size() == 1);
        CHECK(read.sensor_models[0].pose_bindings.size() == 2);
        CHECK(read.sensor_models[0].world_content[1] == world_host::world_content::reflectivity);
        CHECK(read.gpu.supported());
        CHECK(read.debug_mode.lease_ms == 600'000);
    }

    SECTION("describe_reply, empty")
    {
        const world::describe_reply read = round_trip(world::describe_reply{});
        CHECK(read.worlds.empty());
        CHECK(read.sensor_models.empty());
        CHECK_FALSE(read.gpu.supported());
    }

    SECTION("connect and disconnect")
    {
        const auto request = round_trip(
            world::connect_request{ .protocol_major = 1,
                                    .protocol_minor = 0,
                                    .workbench_version = "0.2.0",
                                    .session_id = "0123456789abcdef",
                                    .as_host_id = "" });
        CHECK(request.session_id == "0123456789abcdef");
        CHECK(
            round_trip(world::connect_reply{ connect_status::version_mismatch, "w1" }).status ==
            connect_status::version_mismatch);
        round_trip(world::disconnect_request{});
        CHECK(
            round_trip(world::disconnect_reply{ reply_status::failed, "busy unloading" }).message == "busy unloading");
    }
}

TEST_CASE("World control messages round trip", "[network][unit]")
{
    SECTION("load_request, populated and empty")
    {
        world::load_request request;
        request.scenario_name = "lane follow";
        request.world_setup = "avis_world_setup: 1\nname: test\n";
        request.timestep_ns = 20'000'000;
        request.random_seed = 0xdead'beef'cafe'f00dull;
        request.duration_ns = 60'000'000'000;
        request.sun_override = world::sun_override{ 1.2f, 0.4f, 90'000.0f };
        request.hosts = {
            { "ego", 0, "start", std::string{ "recorded_drive" }, "shared", 0 },
            { "ghost", 1, "junction", std::nullopt, "ghosts", 1 },
        };
        const world::load_request read = round_trip(request);
        REQUIRE(read.duration_ns.has_value());
        CHECK(*read.duration_ns == 60'000'000'000);
        REQUIRE(read.sun_override.has_value());
        CHECK(read.sun_override->illuminance == 90'000.0f);
        REQUIRE(read.hosts.size() == 2);
        CHECK(read.hosts[0].route == std::optional<std::string>{ "recorded_drive" });
        CHECK_FALSE(read.hosts[1].route.has_value());
        CHECK(read.hosts[1].debug_mode == 1);

        const world::load_request empty = round_trip(world::load_request{});
        CHECK_FALSE(empty.duration_ns.has_value());
        CHECK_FALSE(empty.sun_override.has_value());
        CHECK(empty.hosts.empty());
    }

    SECTION("load_reply, every status")
    {
        world::load_reply reply;
        reply.message = "loaded";
        reply.diagnostics = { { severity::warning, "world.spawns[0].at", "3 cm above ground" } };
        reply.effective_world_setup = "avis_world_setup: 1\nactive_radius: 250m\n";
        reply.run_frame = { 0x1234, { 48.98, 8.39, 112.0 }, { 0, 2020.0 }, 2013.4 };
        reply.step_count = 3001;
        reply.hosts = { { "ego", make_entity_id(entity_source::world, 0, 1), spawn_state() } };
        for (auto status = std::uint8_t{ 0 }; status <= static_cast<std::uint8_t>(world::load_status::load_failed);
             ++status)
        {
            reply.status = static_cast<world::load_status>(status);
            const world::load_reply read = round_trip(reply);
            CHECK(read.status == reply.status);
            CHECK(read.step_count == 3001);
            REQUIRE(read.hosts.size() == 1);
            CHECK(read.hosts[0].initial_state.pose.position == spawn_state().pose.position);
            CHECK(read.run_frame.anchor_cell == 0x1234);
        }
        CHECK(round_trip(world::load_reply{}).diagnostics.empty());
    }

    SECTION("step_result, populated and empty")
    {
        world::step_result result;
        result.step_index = 42;
        result.status = world::step_status::host_fault;
        result.fault = { "ego", "model threw: division by zero" };
        result.sources = { { "", 100, 104 }, { "ego", 7, 9 } };
        result.sensor_ranges = { { "ego", 1, 20, 21 }, { "ego", 2, 5, 5 } };
        result.timings = { { "", { { "actors", 120 }, { "sensors", 4500 } } }, { "ego", { { "advance", 800 } } } };
        const world::step_result read = round_trip(result);
        CHECK(read.fault.host_id == "ego");
        REQUIRE(read.sources.size() == 2);
        CHECK(read.sources[1].stream_end == 9);
        REQUIRE(read.sensor_ranges.size() == 2);
        CHECK(read.sensor_ranges[1].first == read.sensor_ranges[1].end);
        REQUIRE(read.timings.size() == 2);
        CHECK(read.timings[0].phases[1].microseconds == 4500);

        const world::step_result empty = round_trip(world::step_result{});
        CHECK(empty.sources.empty());
        CHECK(empty.timings.empty());
    }

    SECTION("unload")
    {
        round_trip(world::unload_request{});
        CHECK(round_trip(world::unload_reply{}).status == reply_status::ok);
    }

    SECTION("asset_reply: the payload is the file itself")
    {
        world::asset_reply reply;
        reply.contents = { std::byte{ 'g' }, std::byte{ 'l' }, std::byte{ 'T' }, std::byte{ 'F' }, std::byte{ 2 } };
        const auto encoded = encode_message(0, reply);
        REQUIRE(encoded.has_value());
        const std::vector<std::byte> frame = bytes_of(*encoded);
        REQUIRE(frame.size() == frame_header_size + 5);
        CHECK(std::vector<std::byte>(frame.begin() + frame_header_size, frame.end()) == reply.contents);

        const world::asset_reply read = round_trip(reply);
        CHECK(read.contents == reply.contents);
        CHECK(round_trip(world::asset_reply{}).contents.empty());
    }
}

TEST_CASE("Status enums refuse values past their last", "[network][unit]")
{
    auto bytes = to_bytes(world::step_result{});
    REQUIRE(bytes.has_value());
    (*bytes)[8] = std::byte{ 9 }; // after step_index: one past end_of_data
    const auto read = from_bytes<world::step_result>(*bytes);
    REQUIRE_FALSE(read.has_value());
    CHECK(is_error(read.error(), protocol_error_kind::invalid_value));

    auto reply = to_bytes(world::connect_reply{});
    REQUIRE(reply.has_value());
    (*reply)[0] = std::byte{ 3 };
    CHECK_FALSE(from_bytes<world::connect_reply>(*reply).has_value());
}

TEST_CASE("Golden bytes of step_request, step_result and connect_reply", "[network][unit]")
{
    SECTION("step_request")
    {
        const world::step_request request{ .step_index = 5,
                                           .simulation_time_ns = 100'000'000,
                                           .delta_time_ns = 20'000'000 };
        const auto encoded = encode_message(5, request);
        REQUIRE(encoded.has_value());
        CHECK(
            to_hex(bytes_of(*encoded)) == compact_hex(
                                              // header: magic, 1.0, 0x0109, flags, 24 bytes, sequence 5
                                              "41564953 0100 0000 0901 0000 18000000 0500000000000000 "
                                              // step_index 5, t 100 ms, dt 20 ms
                                              "0500000000000000 00e1f50500000000 002d310100000000"));
    }

    SECTION("step_result with two sources and a sensor range")
    {
        world::step_result result;
        result.step_index = 5;
        result.sources = { { "", 10, 14 }, { "ego", 3, 5 } };
        result.sensor_ranges = { { "ego", 2, 7, 8 } };
        const auto encoded = encode_message(5, result);
        REQUIRE(encoded.has_value());
        CHECK(
            to_hex(bytes_of(*encoded)) == compact_hex(
                                              // header: magic, 1.0, 0x010a, flags, 99 bytes, sequence 5
                                              "41564953 0100 0000 0a01 0000 63000000 0500000000000000 "
                                              // step_index 5, status ok, fault {"", ""}
                                              "0500000000000000 00 00000000 00000000 "
                                              // sources: 2; the World 10..14; ego 3..5
                                              "02000000 "
                                              "00000000 0a00000000000000 0e00000000000000 "
                                              "03000000 65676f 0300000000000000 0500000000000000 "
                                              // sensor_ranges: 1; ego, sensor 2, 7..8
                                              "01000000 03000000 65676f 02000000 0700000000000000 0800000000000000 "
                                              // timings: 0
                                              "00000000"));
    }

    SECTION("connect_reply")
    {
        const auto encoded = encode_message(0, world::connect_reply{ connect_status::busy, "w1" });
        REQUIRE(encoded.has_value());
        CHECK(
            to_hex(bytes_of(*encoded)) == compact_hex(
                                              // header: magic, 1.0, 0x0104, flags, 7 bytes, sequence 0
                                              "41564953 0100 0000 0401 0000 07000000 0000000000000000 "
                                              // status busy, id "w1"
                                              "01 02000000 7731"));
    }
}

TEST_CASE("A large world_describe_reply stays under the request/reply limit", "[network][unit]")
{
    world::describe_reply reply;
    reply.world_id = "local-world";
    for (int index = 0; index < 20; ++index)
    {
        reply.worlds.push_back(sample_world(50, std::format("{:04}", index)));
    }
    // A schema of 4 KiB per model, larger than any built-in one
    for (int index = 0; index < 10; ++index)
    {
        reply.sensor_models.push_back(lidar_model(std::string(4096, 's')));
    }

    const auto size = encoded_size(reply);
    REQUIRE(size.has_value());
    CHECK(*size < payload_limit(message_class::request_reply));
    CHECK(class_of(world::describe_reply::type) == message_class::request_reply);
    REQUIRE(encode_message(0, reply).has_value());
}
