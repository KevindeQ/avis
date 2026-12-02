// The sensor observer (docs/tasks/12-workbench.md §12.20): shown lidars hold the commit and become sweeps of their
// sensor entities, and the ideal_objects answers become boxes with the per-host toggle. Scripted samples, without a
// session.

#include "representation/lidar_representation.h"
#include "representation/presentation_state.h"
#include "simulation/scene_stream.h"
#include "simulation/sensor_observer.h"

#include "avis/network/framing.h"
#include "avis/network/protocol/host/control.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/sensor.h"
#include "avis/scene/scene.h"
#include "avis/simulation/run_files.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace network = avis::network;
namespace protocol = avis::network::protocol;
namespace representation = avis::workbench::representation;
namespace scene = avis::scene;
namespace simulation = avis::workbench::simulation;
namespace wh = avis::network::protocol::world_host;
namespace world = avis::network::protocol::world;
using namespace avis::scene::components;
using namespace std::chrono_literals;
using Catch::Approx;

namespace
{
    constexpr std::size_t host_a = 0;
    constexpr std::uint32_t velodyne_id = 3;
    constexpr std::uint32_t rear_id = 4;

    std::vector<protocol::host::loaded_sensor> host_a_sensors()
    {
        return {
            { .name = "front_camera", .sensor_id = 1, .key = "camera", .kind = wh::sensor_kind::camera },
            { .name = "velodyne", .sensor_id = velodyne_id, .key = "velodyne", .kind = wh::sensor_kind::lidar },
            { .name = "rear", .sensor_id = rear_id, .key = "rear", .kind = wh::sensor_kind::lidar },
        };
    }

    // The World's entities for host-a: its vehicle, with the two lidars under it
    struct fixture
    {
        scene::asset_cache assets;
        scene::scene world{ assets };
        scene::entity vehicle = entt::null;
        scene::entity velodyne = entt::null;
        scene::entity rear = entt::null;

        fixture()
        {
            vehicle = *world.create_entity(
                { .id = 0x0000'0000'0000'0001, .name = "host-a vehicle", .category = scene::entity_category::vehicle });
            velodyne = sensor_entity(0x0000'0000'0000'0002, "velodyne");
            rear = sensor_entity(0x0000'0000'0000'0003, "rear");
        }

        scene::entity sensor_entity(const scene::object_id id, std::string name)
        {
            const scene::entity created = *world.create_entity(
                { .id = id, .name = std::move(name), .category = scene::entity_category::sensor, .parent = vehicle });
            world.registry().emplace<sensor>(created, sensor{ .kind = sensor_kind::lidar });
            return created;
        }
    };

    network::message_buffer sample(
        const std::uint64_t sequence,
        const std::uint64_t step,
        const std::uint32_t sensor_id = velodyne_id,
        const Eigen::Vector3d& position = { 10.0, 20.0, 1.5 })
    {
        wh::lidar_points points;
        points.header.sensor_id = sensor_id;
        points.header.step_index = step;
        points.header.capture_time_ns = static_cast<std::int64_t>(step) * 100'000'000;
        points.header.sensor_pose.position = position;
        points.header.sensor_pose.orientation =
            Eigen::Quaternionf{ Eigen::AngleAxisf{ std::numbers::pi_v<float> / 2, Eigen::Vector3f::UnitZ() } };
        points.encoding = wh::lidar_encoding::float32;
        points.point_count = 2;
        points.channels = wh::lidar_channels::intensity | wh::lidar_channels::label;
        points.positions = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 2.0f, -1.0f } };
        points.intensity = { 10, 200 };
        points.labels = { 1, 2 };
        return *network::encode_message(sequence, points);
    }

    world::step_result step_result(
        const std::uint64_t step, std::vector<world::sensor_range> ranges, const std::uint64_t world_end = 0)
    {
        world::step_result result{ .step_index = step };
        result.sources.push_back({ .source = "", .stream_first = 0, .stream_end = world_end });
        result.sensor_ranges = std::move(ranges);
        return result;
    }

    world::sensor_range range(const std::uint32_t sensor_id, const std::uint64_t first, const std::uint64_t end)
    {
        return { .host_id = "host-a", .sensor_id = sensor_id, .first = first, .end = end };
    }

    void receive(
        simulation::sensor_observer& observer, const network::message_buffer& frame, std::uint32_t id = velodyne_id)
    {
        observer.receive(host_a, id, frame.span());
    }

    const lidar_points* points_of(const fixture& f, const scene::entity entity)
    {
        return f.world.registry().try_get<lidar_points>(entity);
    }
} // namespace

TEST_CASE("sensor observer: a shown lidar holds the commit, a hidden one doesn't", "[workbench][unit]")
{
    fixture f;
    simulation::sensor_observer observer{ nullptr, { "host-a" } };
    REQUIRE(observer.set_sensors(host_a, host_a_sensors()));
    REQUIRE(observer.lidars().size() == 2); // the camera isn't one
    CHECK_FALSE(observer.shown(host_a, "velodyne"));

    const auto result = step_result(0, { range(velodyne_id, 0, 1), range(rear_id, 0, 1) });
    CHECK(observer.complete(result)); // nothing shown: nothing held

    REQUIRE(observer.show(f.world, host_a, "velodyne", true, 0));
    CHECK(observer.shown(host_a, "velodyne"));
    CHECK_FALSE(observer.complete(result));
    CHECK(observer.describe_missing(result) == "sample 0 of host-a's lidar 'velodyne'");

    receive(observer, sample(0, 0, rear_id), rear_id); // hidden: dropped, and not waited for
    CHECK_FALSE(observer.complete(result));
    receive(observer, sample(0, 0));
    CHECK(observer.complete(result));
    CHECK(observer.describe_missing(result).empty());

    SECTION("a step without a sample of it (first == end) doesn't wait")
    {
        CHECK(observer.complete(step_result(1, { range(velodyne_id, 1, 1) })));
    }

    SECTION("a sample of another step in the range is a leftover: it's dropped and still waited for")
    {
        receive(observer, sample(1, 7));
        const auto next = step_result(1, { range(velodyne_id, 1, 2) });
        CHECK_FALSE(observer.complete(next));
        receive(observer, sample(1, 1));
        CHECK(observer.complete(next));
    }

    SECTION("a sample that can't be read is waited for, and named")
    {
        const std::byte junk[4]{};
        observer.receive(host_a, velodyne_id, junk); // no header: not even staged
        receive(observer, sample(1, 1, 99)); // another sensor's
        const auto next = step_result(1, { range(velodyne_id, 1, 2) });
        CHECK_FALSE(observer.complete(next));
        CHECK(
            observer.describe_missing(next) ==
            "sample 1 of host-a's lidar 'velodyne', which can't be read: it's of sensor 99");
        const auto problems = observer.apply(f.world, next);
        REQUIRE(problems.size() == 1);
        CHECK(problems[0].message.contains("can't be read"));
    }

    SECTION("hidden, it holds nothing and its sweeps go")
    {
        REQUIRE(observer.apply(f.world, result).empty());
        REQUIRE(points_of(f, f.velodyne)->sweeps.size() == 1);
        REQUIRE(observer.show(f.world, host_a, "velodyne", false, 1));
        CHECK(points_of(f, f.velodyne)->sweeps.empty());
        CHECK(observer.complete(step_result(1, { range(velodyne_id, 1, 2) })));
    }
}

TEST_CASE("sensor observer: through the scene stream, a shown lidar's sample decides the commit", "[workbench][unit]")
{
    fixture f;
    simulation::sensor_observer observer{ nullptr, { "host-a" } };
    REQUIRE(observer.set_sensors(host_a, host_a_sensors()));
    REQUIRE(observer.show(f.world, host_a, "velodyne", true, 0));
    simulation::scene_stream stream{ {}, { .communication_timeout = 5s, .condition = &observer } };

    auto result = step_result(0, { range(velodyne_id, 0, 1) });
    result.sources.clear();
    result.sources.push_back({ .source = "", .stream_first = 0, .stream_end = 0 });
    const auto t0 = simulation::scene_stream::clock::now();
    CHECK(*stream.check(result, t0, t0) == simulation::commit_state::waiting);
    CHECK(stream.describe_missing(result) == "sample 0 of host-a's lidar 'velodyne'");
    CHECK_FALSE(stream.take(result));

    SECTION("a sample arriving restarts the wait")
    {
        receive(observer, sample(0, 7)); // a leftover, but it's activity
        const auto arrived = observer.last_arrival();
        CHECK(arrived >= t0);
        CHECK(*stream.check(result, t0, arrived + 4s) == simulation::commit_state::waiting);
        CHECK(*stream.check(result, t0, arrived + 5s) == simulation::commit_state::incomplete);
    }

    SECTION("in, the step commits")
    {
        receive(observer, sample(0, 0));
        CHECK(*stream.check(result, t0, t0) == simulation::commit_state::complete);
        CHECK(stream.take(result));
    }
}

TEST_CASE("sensor observer: samples become sweeps of the sensor entity, at the sample's pose", "[workbench][unit]")
{
    fixture f;
    simulation::sensor_observer observer{ nullptr, { "host-a" }, { .retention = 2 } };
    REQUIRE(observer.set_sensors(host_a, host_a_sensors()));
    REQUIRE(observer.show(f.world, host_a, "velodyne", true, 0));

    for (std::uint64_t step = 0; step < 3; ++step)
    {
        receive(observer, sample(step, step, velodyne_id, { 10.0 + static_cast<double>(step), 20.0, 1.5 }));
        const auto result = step_result(step, { range(velodyne_id, step, step + 1) });
        REQUIRE(observer.complete(result));
        REQUIRE(observer.apply(f.world, result).empty());
    }

    const lidar_points* points = points_of(f, f.velodyne);
    REQUIRE(points != nullptr);
    CHECK(points->retention == 2);
    REQUIRE(points->sweeps.size() == 2); // the oldest went
    const lidar_sweep& newest = points->sweeps.back();
    CHECK(newest.capture_time == 200ms);
    CHECK(newest.sensor_position.x() == Approx(12.0));
    CHECK(newest.sensor_position.y() == Approx(20.0));
    CHECK(newest.sensor_orientation.isApprox(
        Eigen::Quaternionf{ Eigen::AngleAxisf{ std::numbers::pi_v<float> / 2, Eigen::Vector3f::UnitZ() } }));
    REQUIRE(newest.positions.size() == 2);
    CHECK(newest.positions[1].isApprox(Eigen::Vector3f{ 0.0f, 2.0f, -1.0f })); // the sensor frame, as sent
    CHECK(newest.intensity == std::vector<std::uint8_t>{ 10, 200 });
    CHECK(newest.labels == std::vector<std::uint16_t>{ 1, 2 });
    CHECK(newest.ring.empty());
    CHECK(points_of(f, f.rear) == nullptr); // not shown

    SECTION("a duplicate of a sample taken already is dropped")
    {
        receive(observer, sample(2, 2));
        const auto next = step_result(3, { range(velodyne_id, 3, 3) });
        CHECK(observer.complete(next));
        CHECK(observer.apply(f.world, next).empty());
        CHECK(points_of(f, f.velodyne)->sweeps.size() == 2);
    }

    SECTION("a lidar without its sensor entity is a problem, not a failure")
    {
        f.world.destroy_entity(f.velodyne);
        receive(observer, sample(3, 3));
        const auto problems = observer.apply(f.world, step_result(3, { range(velodyne_id, 3, 4) }));
        REQUIRE(problems.size() == 1);
        CHECK(problems[0].message.contains("has no sensor entity"));
    }
}

TEST_CASE("sensor observer: showing a lidar mid-run, and across loads", "[workbench][unit]")
{
    fixture f;
    simulation::sensor_observer observer{ nullptr, { "host-a" } };

    // Chosen before the host's load: kept, and subscribed with it
    CHECK_FALSE(observer.show(f.world, host_a, "velodyne", true, 0));
    CHECK(observer.shown(host_a, "velodyne"));
    REQUIRE(observer.set_sensors(host_a, host_a_sensors()));
    CHECK_FALSE(observer.complete(step_result(0, { range(velodyne_id, 0, 1) })));

    receive(observer, sample(0, 0));
    CHECK(observer.complete(step_result(0, { range(velodyne_id, 0, 1) })));

    // Shown during the run from step 5: step 4 doesn't wait for it, but takes what's in
    REQUIRE(observer.show(f.world, host_a, "rear", true, 5));
    const auto step4 = step_result(4, { range(rear_id, 4, 5) });
    CHECK(observer.complete(step4));
    receive(observer, sample(4, 4, rear_id), rear_id);
    REQUIRE(observer.apply(f.world, step4).empty());
    CHECK(points_of(f, f.rear)->sweeps.size() == 1);
    CHECK_FALSE(observer.complete(step_result(5, { range(rear_id, 5, 6) })));

    // A World's load forgets the lidars but not the choices
    observer.begin_run(f.world);
    CHECK(observer.lidars().empty());
    CHECK(observer.shown(host_a, "rear"));
    REQUIRE(observer.set_sensors(host_a, host_a_sensors()));
    CHECK(observer.shown(host_a, "velodyne"));
    CHECK_FALSE(observer.complete(step_result(0, { range(velodyne_id, 0, 1) })));
}

TEST_CASE("sensor observer: ideal_objects answers become boxes only with the toggle on", "[workbench][unit]")
{
    fixture f;
    simulation::sensor_observer observer{ nullptr, { "host-a" } };

    wh::ideal_objects_record in_vehicle_frame;
    in_vehicle_frame.reply.objects.push_back(
        { .track_id = 7, .class_id = 20, .centre = { 5.0, 0.0, 0.8 }, .extent = { 4.0f, 2.0f, 1.6f } });
    in_vehicle_frame.reply.objects.push_back(
        { .track_id = 8, .centre = { 9.0, 3.0, 0.8 }, .extent = { 1.0f, 1.0f, 1.0f }, .yaw = 0.5f });
    wh::ideal_objects_record in_run_frame;
    in_run_frame.request.frame = wh::object_frame::run;
    in_run_frame.reply.objects.push_back(
        { .track_id = 7, .centre = { 105.0, 50.0, 0.8 }, .extent = { 4.0f, 2.0f, 1.6f } });
    const std::vector<simulation::committed_objects> records{ { .host = host_a, .record = in_vehicle_frame },
                                                              { .host = host_a, .record = in_run_frame } };

    const auto helpers = [&]
    {
        std::vector<scene::entity> found;
        for (const auto [entity, id] : f.world.registry().view<const identity>().each())
        {
            if (id.name == "host-a objects")
            {
                found.push_back(entity);
            }
        }
        return found;
    };

    observer.apply_objects(f.world, records);
    CHECK(helpers().empty()); // toggle off: nothing

    observer.show_objects(f.world, host_a, true);
    CHECK(observer.objects_shown(host_a));
    REQUIRE(helpers().size() == 2);
    for (const scene::entity helper : helpers())
    {
        CHECK(f.world.selection_target(helper) == f.vehicle);
        const belief_geometry& geometry = f.world.registry().get<belief_geometry>(helper);
        REQUIRE(geometry.chunks().size() == 1);
        const geometry_chunk& chunk = geometry.chunks().front();
        CHECK(chunk.topology == geometry_topology::lines);
        const bool under_vehicle = f.world.parent_id(helper) == 1;
        CHECK(chunk.positions.size() == (under_vehicle ? 16u : 8u));
        CHECK(chunk.indices.size() == (under_vehicle ? 48u : 24u));
        if (under_vehicle)
        {
            CHECK(chunk.origin.isApprox(Eigen::Vector3d{ 5.0, 0.0, 0.8 }));
            CHECK(chunk.positions[7].isApprox(Eigen::Vector3f{ 2.0f, 1.0f, 0.8f })); // the +x +y +z corner
        }
        else
        {
            CHECK(chunk.origin.isApprox(Eigen::Vector3d{ 105.0, 50.0, 0.8 }));
        }
    }

    // The next step without answers empties them
    observer.apply_objects(f.world, {});
    for (const scene::entity helper : helpers())
    {
        CHECK(f.world.registry().get<belief_geometry>(helper).chunks().front().positions.empty());
    }

    observer.apply_objects(f.world, records);
    observer.show_objects(f.world, host_a, false);
    CHECK(helpers().empty());
    observer.show_objects(f.world, host_a, true); // the last step's, at once
    CHECK(helpers().size() == 2);
}

TEST_CASE("sensor observer: the label colour mode", "[workbench][unit]")
{
    lidar_sweep sweep;
    sweep.positions = { { 1.0f, 0.0f, 0.0f }, { 2.0f, 0.0f, 0.0f } };
    sweep.labels = { 1, 300 };
    CHECK(representation::lidar_label_color(1) != representation::lidar_label_color(0));
    CHECK(representation::lidar_label_color(300) == std::array<std::uint8_t, 4>{ 110, 110, 110, 255 });
    const auto mesh = representation::build_sweep_mesh(sweep, representation::lidar_color_mode::label, 10);
    REQUIRE(mesh);
    REQUIRE(mesh->color0.size() == 2);
    std::vector<std::array<std::uint8_t, 4>> colors = mesh->color0;
    std::ranges::sort(colors);
    std::vector<std::array<std::uint8_t, 4>> expected{ representation::lidar_label_color(1),
                                                       representation::lidar_label_color(300) };
    std::ranges::sort(expected);
    CHECK(colors == expected);

    CHECK(
        representation::make_lidar_view(
            { .color_mode = avis::simulation::lidar_color_mode::label, .point_size = 0.1 }) ==
        representation::lidar_view{ .color_mode = representation::lidar_color_mode::label, .point_size = 0.1f });
}
