// recorded_frames (docs/tasks/19-world.md §19.13, docs/design/05-world.md §8.4): on task 18.2's straight drive the
// recorded sweep for the matching frame, where and when it was measured, and degraded off the recorded pose; the sweep
// nearest to a step, no_data outside the recording; encodings and channels; and what refuses a subscription.

#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"
#include "world/recorded_pack.h"
#include "world/sensor_bench.h"
#include "world/sensors/built_in_models.h"
#include "world/sensors/recorded_frames.h"

#include "avis/dataset/blob_reader.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"

#include <Eigen/Geometry>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;
using avis::tests::decoded;
using avis::tests::sensor_bench;
using Catch::Matchers::ContainsSubstring;

namespace
{
    namespace protocol = network::protocol;
    namespace wh = network::protocol::world_host;
    namespace pack = avis::tests::dataset;

    class recorded_fixture : public avis::tests::runtime_fixture
    {
    protected:
        recorded_fixture()
        {
            REQUIRE(
                sensors::add_built_in_models(
                    models_, {}, { "Z:/no/such/root", AVIS_TEST_DATASET_DIRECTORY, written_.path() })
                    .has_value());
            avis::tests::play_straight_drive(bench_);
        }

        static wh::sensor_subscription lidar(std::string parameters = {})
        {
            wh::sensor_subscription subscription{ .name = "roof",
                                                  .kind = wh::sensor_kind::lidar,
                                                  .model = "recorded_frames",
                                                  .kind_parameters = wh::lidar_kind_parameters{} };
            subscription.mount.position = { 0.0, 0.0, 1.8 };
            subscription.parameters = std::move(parameters);
            return subscription;
        }

        void use_recording(const std::string& id)
        {
            std::ranges::find_if(bench_.run().manifest.drives, &world_asset::drive::main)->recording_id = id;
        }

        // The vehicle where the recording has it at step k, plus an offset
        protocol::vehicle_state at(const std::uint64_t k, const Eigen::Vector3d& offset = Eigen::Vector3d::Zero()) const
        {
            protocol::vehicle_state vehicle;
            vehicle.pose.position =
                bench_.road() + offset +
                Eigen::Vector3d{ avis::tests::straight_drive_mps * 0.02 * static_cast<double>(k), 0.0, 0.0 };
            return vehicle;
        }

        sensor_step produce(sensors::sensor_producer& producer, const std::uint64_t k, protocol::vehicle_state vehicle)
        {
            auto step = producer.produce(bench_.state(k, std::move(vehicle)));
            if (!step)
            {
                FAIL(step.error().message);
            }
            return std::move(*step);
        }

        wh::lidar_points
            sample(sensors::sensor_producer& producer, const std::uint64_t k, protocol::vehicle_state vehicle)
        {
            const sensor_step step = produce(producer, k, std::move(vehicle));
            REQUIRE(step.samples.size() == 1);
            return decoded<wh::lidar_points>(step.samples[0]);
        }

        wh::subscribe_reply reply_to(wh::sensor_subscription subscription)
        {
            return subscribe_sensors(
                       { .host_id = "host-a", .sensors = { std::move(subscription) } },
                       { .session_id = "0123456789abcdef",
                         .world_id = "world-0",
                         .host_id = "host-a",
                         .step_ns = avis::tests::bench_step_ns,
                         .registry = &models_,
                         .world = &bench_.run().manifest })
                .reply;
        }

        std::unique_ptr<sensors::sensor_producer> producer()
        {
            auto created = bench_.producer();
            if (!created)
            {
                FAIL(created.error().message);
            }
            return std::move(*created);
        }

        avis::tests::temporary_directory written_; // a dataset root
        sensors::sensor_model_registry models_;
        sensor_bench bench_{ models_ };
    };

    dataset::lidar_sweep sweep_of(std::vector<Eigen::Vector3f> positions)
    {
        dataset::lidar_sweep sweep;
        sweep.positions = std::move(positions);
        return sweep;
    }
} // namespace

TEST_CASE_METHOD(recorded_fixture, "recorded_frames serves the recorded sweep of the matching frame", "[world]")
{
    const subscription_outcome outcome = bench_.subscribe({ lidar() });
    CHECK_THAT(
        outcome.reply.sensors.at(0).effective_parameters,
        ContainsSubstring("rate_hz: 10\n") && ContainsSubstring("sensor: velodyne") &&
            ContainsSubstring("encoding: quantized16") &&
            ContainsSubstring("channels: [intensity, ring, time_offset]"));
    CHECK(outcome.reply.sensors.at(0).diagnostics.empty());

    const auto sensors = producer();
    for (std::uint64_t k = 0; k <= 50; ++k)
    {
        CAPTURE(k);
        const sensor_step step = produce(*sensors, k, at(k));
        REQUIRE(step.samples.size() == (k % 5 == 0 ? 1 : 0));
        if (k % 5 != 0)
        {
            continue;
        }
        const double frame = static_cast<double>(k / 5);
        const auto points = decoded<wh::lidar_points>(step.samples[0]);
        CHECK(points.header.status == wh::sample_status::ok);
        CHECK(points.header.status_message.empty());
        CHECK(step.events.empty());
        CHECK(points.header.capture_time_ns == static_cast<std::int64_t>(k) * avis::tests::bench_step_ns);
        // Where the sweep was measured, 3 ms after the frame
        const Eigen::Vector3d measured =
            bench_.road() + Eigen::Vector3d{ avis::tests::straight_drive_mps * (0.1 * frame + 0.003), 0.0, 1.8 };
        CHECK((points.header.sensor_pose.position - measured).norm() < 1e-6);

        REQUIRE(points.point_count == pack::lidar_rings * pack::lidar_columns);
        CHECK(points.scale == wh::default_lidar_scale);
        for (std::size_t i = 0; i < points.point_count; ++i)
        {
            const std::size_t ring = i / pack::lidar_columns;
            const std::size_t column = i % pack::lidar_columns;
            const Eigen::Vector3f position = points.quantized_positions[i].cast<float>() * points.scale;
            const Eigen::Vector3f recorded{ static_cast<float>(25.0 - frame),
                                            -4.0F + 0.5F * static_cast<float>(column),
                                            -1.0F + 0.5F * static_cast<float>(ring) };
            REQUIRE((position - recorded).cwiseAbs().maxCoeff() < 0.0026F);
            REQUIRE(points.ring[i] == ring);
            REQUIRE(points.intensity[i] == std::lround(static_cast<double>(column + 1) / 16.0 * 255.0));
            REQUIRE(points.time_offsets[i] == 3'000'000 + static_cast<std::int32_t>(column) * 6'250'000);
        }
        CHECK(points.labels.empty());
    }
}

TEST_CASE_METHOD(recorded_fixture, "recorded_frames is degraded off the recorded pose", "[world]")
{
    (void)bench_.subscribe({ lidar() });
    const auto sensors = producer();

    CHECK(sample(*sensors, 0, at(0, { 0.0, 0.04, 0.0 })).header.status == wh::sample_status::ok);
    const sensor_step step = produce(*sensors, 5, at(5, { 0.0, 0.10, 0.0 }));
    const auto off = decoded<wh::lidar_points>(step.samples.at(0));
    CHECK(off.header.status == wh::sample_status::degraded);
    CHECK_THAT(off.header.status_message, ContainsSubstring("the vehicle's pose is 0.10 m"));
    CHECK(off.point_count == pack::lidar_rings * pack::lidar_columns);
    REQUIRE(step.events.size() == 1);
    CHECK(step.events[0].kind == protocol::timeline_event_kind::sensor_degraded);
    // Still where it was measured, not where the vehicle is
    CHECK(std::abs(off.header.sensor_pose.position.y() - bench_.road().y()) < 1e-6);

    protocol::vehicle_state turned = at(10);
    turned.pose.orientation = Eigen::AngleAxisf{ 2.0F * std::numbers::pi_v<float> / 180.0F, Eigen::Vector3f::UnitZ() };
    CHECK(sample(*sensors, 10, turned).header.status == wh::sample_status::degraded);
    CHECK(sample(*sensors, 15, at(15)).header.status == wh::sample_status::ok);

    // A mount that isn't the rig's
    wh::sensor_subscription elsewhere = lidar();
    elsewhere.mount.position = { 0.0, 0.0, 2.0 };
    (void)bench_.subscribe({ elsewhere });
    const auto mounted = sample(*producer(), 0, at(0));
    CHECK(mounted.header.status == wh::sample_status::degraded);
    CHECK_THAT(mounted.header.status_message, ContainsSubstring("the mount is 0.20 m"));

    // Without recorded poses, the sample is at the capture's pose
    bench_.run().routes.clear();
    (void)bench_.subscribe({ lidar() });
    const auto unposed = sample(*producer(), 0, at(0));
    CHECK(unposed.header.status == wh::sample_status::degraded);
    CHECK_THAT(unposed.header.status_message, ContainsSubstring("no recorded pose"));
    CHECK((unposed.header.sensor_pose.position - bench_.road() - Eigen::Vector3d{ 0.0, 0.0, 1.8 }).norm() < 1e-6);
}

TEST_CASE_METHOD(recorded_fixture, "recorded_frames serves the sweep nearest to a step", "[world]")
{
    wh::sensor_subscription every_step = lidar();
    every_step.rate_hz = 50.0F;
    (void)bench_.subscribe({ every_step });
    const auto sensors = producer();
    // Sweeps at 3 ms, 103 ms, …: the first point's offset is its sweep's
    const std::vector<std::pair<std::uint64_t, std::int32_t>> expected{ { 0, 3 },  { 1, -17 }, { 2, -37 }, { 3, 43 },
                                                                        { 4, 23 }, { 5, 3 },   { 94, 23 } };
    for (const auto& [k, offset_ms] : expected)
    {
        CAPTURE(k);
        const auto points = sample(*sensors, k, at(k));
        CHECK(points.time_offsets.at(0) == offset_ms * 1'000'000);
        CHECK(points.header.status == (k < 94 ? wh::sample_status::ok : wh::sample_status::degraded));
    }
    // The last pose is at 1.9 s, the last sweep at 1.903 s, and a period after it there's nothing
    CHECK(sample(*sensors, 100, at(100)).header.status == wh::sample_status::degraded);
    const auto after = sample(*sensors, 101, at(101));
    CHECK(after.header.status == wh::sample_status::no_data);
    CHECK_THAT(after.header.status_message, ContainsSubstring("within 100 ms"));
    CHECK(after.point_count == 0);

    // Two as near: the earlier
    avis::tests::write_recording(
        written_.path(),
        "even",
        { "lidar" },
        { { pack::time_base_ns, sweep_of({ { 1.0F, 0.0F, 0.0F } }) },
          { pack::time_base_ns + 40'000'000, sweep_of({ { 2.0F, 0.0F, 0.0F } }) } });
    const auto even = sensors::open_recorded_lidar(std::vector{ written_.path() }, "even", {});
    REQUIRE(even.has_value());
    CHECK(even->period_ns == 40'000'000);
    CHECK(even->nearest(pack::time_base_ns + 20'000'000) == 0);
    CHECK(even->nearest(pack::time_base_ns + 20'000'001) == 1);
    CHECK(even->nearest(pack::time_base_ns - 40'000'000) == 0);
    CHECK_FALSE(even->nearest(pack::time_base_ns - 40'000'001).has_value());
    CHECK(even->nearest(pack::time_base_ns + 80'000'000) == 1);
    CHECK_FALSE(even->nearest(pack::time_base_ns + 80'000'001).has_value());
}

TEST_CASE_METHOD(recorded_fixture, "recorded_frames honours encodings and channels", "[world]")
{
    // 400 m away: coarser than 5 mm; no channels recorded
    const std::vector<Eigen::Vector3f> positions{ { 1.234567F, -2.0F, 3.0F }, { -400.0F, 0.1F, 0.0F } };
    avis::tests::write_recording(written_.path(), "far", { "lidar" }, { { pack::time_base_ns, sweep_of(positions) } });
    use_recording("far");

    wh::sensor_subscription request = lidar();
    wh::lidar_kind_parameters kind;
    kind.encoding = wh::lidar_encoding::float32;
    kind.channels = wh::lidar_channels::label;
    request.kind_parameters = kind;
    const subscription_outcome outcome = bench_.subscribe({ request });
    REQUIRE(outcome.reply.sensors.at(0).diagnostics.size() == 1);
    CHECK_THAT(outcome.reply.sensors[0].diagnostics[0].message, ContainsSubstring("no label channel"));
    CHECK_THAT(
        outcome.reply.sensors[0].effective_parameters,
        ContainsSubstring("encoding: float32") && ContainsSubstring("channels: []"));
    const auto exact = sample(*producer(), 0, at(0));
    CHECK(exact.positions == positions);
    CHECK(exact.quantized_positions.empty());
    CHECK(exact.channels == wh::lidar_channels::none);

    (void)bench_.subscribe({ lidar() });
    const auto coarse = sample(*producer(), 0, at(0));
    CHECK(coarse.channels == wh::lidar_channels::time_offset);
    CHECK(coarse.time_offsets == std::vector<std::int32_t>{ 0, 0 });
    CHECK(coarse.scale > wh::default_lidar_scale);
    for (std::size_t i = 0; i < positions.size(); ++i)
    {
        const Eigen::Vector3f position = coarse.quantized_positions.at(i).cast<float>() * coarse.scale;
        CHECK((position - positions[i]).cwiseAbs().maxCoeff() <= coarse.scale * 0.51F);
    }

    // An empty sweep is a sample
    avis::tests::write_recording(written_.path(), "empty", { "lidar" }, { { pack::time_base_ns, sweep_of({}) } });
    use_recording("empty");
    (void)bench_.subscribe({ lidar() });
    const auto empty = sample(*producer(), 0, at(0));
    CHECK(empty.header.status == wh::sample_status::ok);
    CHECK(empty.point_count == 0);
}

TEST_CASE_METHOD(recorded_fixture, "recorded_frames refuses what isn't recorded", "[world]")
{
    const auto refused = [&](wh::sensor_subscription request, const std::string& why)
    {
        CAPTURE(why);
        const wh::subscribe_reply reply = reply_to(std::move(request));
        REQUIRE(reply.status == wh::subscribe_status::refused);
        CHECK(reply.sensors.empty());
        REQUIRE(reply.diagnostics.size() == 1);
        CHECK(reply.diagnostics[0].severity == protocol::severity::error);
        CHECK(reply.diagnostics[0].path == "host-a.sensors[0]");
        CHECK_THAT(reply.diagnostics[0].message, ContainsSubstring(why));
    };
    const std::vector<tests::recorded_sweep> sweeps{ { pack::time_base_ns, sweep_of({ { 1.0F, 0.0F, 0.0F } }) } };

    refused(lidar("sensor: sick\n"), "has no lidar 'sick'; it has velodyne");
    CHECK(reply_to(lidar("sensor: velodyne\n")).status == wh::subscribe_status::ok);

    tests::write_recording(written_.path(), "two", { "left", "right" }, sweeps);
    use_recording("two");
    refused(lidar(), "several lidars: name one of left, right");
    CHECK(reply_to(lidar("sensor: right\n")).status == wh::subscribe_status::ok);

    tests::write_recording(written_.path(), "none", {}, {});
    use_recording("none");
    refused(lidar(), "has no lidar");

    use_recording("elsewhere");
    refused(lidar(), "under none of the World's dataset roots");
    for (const std::string id : { "../straight_drive", "..", ".", "a/b" })
    {
        use_recording(id);
        refused(lidar(), "isn't a directory's name");
    }

    tests::write_recording(written_.path(), "cut", { "lidar" }, sweeps);
    std::filesystem::resize_file(written_.path() / "cut" / "lidar.avd", 20);
    use_recording("cut");
    refused(lidar(), "lidar.avd");
}
