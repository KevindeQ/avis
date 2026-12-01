// The scene stream per source (docs/tasks/12-workbench.md §12.17): staging and committing the messages of two sources,
// and what scene_applier makes of them in the scene. Scripted messages, without a session, except in the last case.

#include "helpers/log_capture.h"
#include "helpers/network_sessions.h"
#include "helpers/recorded_assertions.h"
#include "simulation/scene_applier.h"
#include "simulation/scene_stream.h"

#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/sensor.h"
#include "avis/scene/components/spatial.h"
#include "avis/scene/components/vehicle.h"
#include "avis/scene/components/viewing.h"
#include "avis/scene/scene.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using avis::result;
namespace keys = avis::network::keys;
namespace network = avis::network;
namespace protocol = avis::network::protocol;
namespace scene = avis::scene;
namespace simulation = avis::workbench::simulation;
namespace tests = avis::tests;
namespace wh = avis::network::protocol::world_host;
namespace world = avis::network::protocol::world;
using namespace avis::scene::components;
using namespace std::chrono_literals;
using simulation::commit_state;
using simulation::stream_channel;
using clock_type = simulation::scene_stream::clock;

namespace
{
    constexpr std::size_t from_world = 0;
    constexpr std::size_t from_host = 1;

    constexpr std::uint64_t mesh_hash = 0x1234'5678'9abc'def0;

    constexpr protocol::entity_id world_id(const std::uint64_t local)
    {
        return protocol::make_entity_id(protocol::entity_source::world, 0, local);
    }

    constexpr protocol::entity_id host_id(const std::uint64_t local)
    {
        return protocol::make_entity_id(protocol::entity_source::host, 0, local);
    }

    constexpr protocol::entity_id vehicle_id = world_id(1);

    protocol::entity_operation create(
        const protocol::entity_id id,
        const protocol::entity_category category,
        const protocol::entity_id parent = protocol::no_entity,
        std::string name = "entity")
    {
        return { .entity = id, .parent = parent, .name = std::move(name), .category = category };
    }

    protocol::entity_operation remove(const protocol::entity_id id)
    {
        return { .kind = protocol::entity_operation_kind::remove, .entity = id };
    }

    template<typename... Operations>
    protocol::entity_update entities(const std::uint64_t step, Operations... operations)
    {
        protocol::entity_update update{ .step_index = step };
        (update.operations.push_back(std::move(operations)), ...);
        return update;
    }

    protocol::pose at(const double x, const double y = 0.0, const double z = 0.0)
    {
        return { .position = { x, y, z } };
    }

    protocol::vehicle_state_update state_of(const std::uint64_t step, const double x, const bool discontinuity = false)
    {
        protocol::vehicle_state_update update{ .step_index = step, .entity = vehicle_id };
        update.state.simulation_time_ns = static_cast<std::int64_t>(step) * 20'000'000;
        update.state.pose = at(x);
        update.state.speed = 7.5;
        update.state.linear_velocity = { 7.5, 0.0, 0.0 };
        update.state.steering_angle = 0.1f;
        update.state.discontinuity = discontinuity;
        return update;
    }

    protocol::property_entry
        property(std::string key, protocol::property_value::value_type value, std::string unit = {})
    {
        return { .key = std::move(key), .value = { .value = std::move(value) }, .unit = std::move(unit) };
    }

    protocol::entity_properties
        properties_of(const std::uint64_t step, const protocol::entity_id id, std::vector<protocol::property_entry> set)
    {
        protocol::entity_properties update{ .step_index = step };
        update.updates.push_back({ .entity = id, .set = std::move(set) });
        return update;
    }

    protocol::timeline_event event_of(const std::uint64_t step, std::string name)
    {
        protocol::timeline_event event{ .step_index = step };
        event.events.push_back({ .kind = protocol::timeline_event_kind::model_event, .name = std::move(name) });
        return event;
    }

    world::step_result result_of(
        const std::uint64_t step,
        const std::pair<std::uint64_t, std::uint64_t> of_world,
        const std::pair<std::uint64_t, std::uint64_t> of_host)
    {
        world::step_result result{ .step_index = step };
        result.sources.push_back({ .source = "", .stream_first = of_world.first, .stream_end = of_world.second });
        result.sources.push_back({ .source = "host-a", .stream_first = of_host.first, .stream_end = of_host.second });
        return result;
    }

    template<typename Message>
    std::vector<std::byte> frame_of(const std::uint64_t sequence, const Message& message)
    {
        const auto frame = network::encode_message(sequence, message);
        REQUIRE(frame);
        return { frame->span().begin(), frame->span().end() };
    }

    // The shown lidar's range, as 12.20's observer will check it
    class fake_lidar final : public simulation::commit_condition
    {
    public:
        bool complete(const world::step_result& result) override
        {
            return std::ranges::all_of(
                result.sensor_ranges, [&](const world::sensor_range& range) { return arrived >= range.end; });
        }

        std::uint64_t arrived = 0;
    };

    // A stream and an applier of a World and host-a, and the scene they write
    struct stream_fixture
    {
        stream_fixture()
        {
            begin();
        }

        void begin()
        {
            stream.begin_run();
            applier.begin_run(
                world,
                { .hosts = { { .id = "host-a", .index = 0, .vehicle = vehicle_id } },
                  .mesh_files = { { mesh_hash, "vehicles/compact_car.glb" } } });
        }

        template<typename Message>
        void send(
            const std::size_t source,
            const std::uint64_t sequence,
            const stream_channel channel,
            const Message& message)
        {
            stream.receive(source, channel, frame_of(sequence, message));
        }

        void send(const std::size_t source, const std::uint64_t sequence, const protocol::entity_update& message)
        {
            send(source, sequence, stream_channel::entity, message);
        }

        void send(const std::size_t source, const std::uint64_t sequence, const protocol::transform_update& message)
        {
            send(source, sequence, stream_channel::transform, message);
        }

        void send(const std::size_t source, const std::uint64_t sequence, const protocol::vehicle_state_update& message)
        {
            send(source, sequence, stream_channel::vehicle, message);
        }

        void send(const std::size_t source, const std::uint64_t sequence, const protocol::entity_properties& message)
        {
            send(source, sequence, stream_channel::properties, message);
        }

        void send(const std::size_t source, const std::uint64_t sequence, const protocol::geometry_update& message)
        {
            send(source, sequence, stream_channel::geometry, message);
        }

        void send(const std::size_t source, const std::uint64_t sequence, const protocol::world_tiles& message)
        {
            send(source, sequence, stream_channel::tiles, message);
        }

        void send(const std::size_t source, const std::uint64_t sequence, const protocol::timeline_event& message)
        {
            send(source, sequence, stream_channel::event, message);
        }

        commit_state check(const world::step_result& result, const std::chrono::milliseconds after = 0ms)
        {
            const auto now = clock_type::now();
            const auto state = stream.check(result, now, now + after);
            REQUIRE(state);
            return *state;
        }

        simulation::applied_step commit(const world::step_result& result)
        {
            auto messages = stream.take(result);
            if (!messages)
            {
                FAIL(messages.error().message);
            }
            auto applied = applier.apply(
                world, std::move(*messages), result.step_index, static_cast<std::int64_t>(result.step_index) * 20ms);
            world.update_world_transforms();
            world.end_tick();
            return applied;
        }

        // The scene with the hosted vehicle, its lidar, and a host's trajectory under it and group with an object
        void commit_first_step()
        {
            send(
                from_world,
                0,
                entities(
                    0,
                    create(vehicle_id, protocol::entity_category::vehicle, protocol::no_entity, "host-a vehicle"),
                    create(world_id(2), protocol::entity_category::sensor, vehicle_id, "roof_lidar")));
            send(from_world, 1, state_of(0, 0.0));
            send(
                from_host,
                0,
                entities(
                    0,
                    create(host_id(1), protocol::entity_category::geometry, vehicle_id, "trajectory"),
                    create(host_id(2), protocol::entity_category::group, protocol::no_entity, "belief"),
                    create(host_id(3), protocol::entity_category::object, host_id(2), "car 9")));
            const auto applied = commit(result_of(0, { 0, 2 }, { 0, 1 }));
            REQUIRE(applied.problems.empty());
        }

        scene::entity entity(const protocol::entity_id id) const
        {
            const auto found = applier.index().find(world, id);
            REQUIRE(found);
            REQUIRE(world.find(id) == found);
            return *found;
        }

        bool exists(const protocol::entity_id id) const
        {
            const bool indexed = applier.index().contains(id);
            CHECK(indexed == world.find(id).has_value());
            return indexed;
        }

        const entt::registry& registry() const
        {
            return world.registry();
        }

        fake_lidar lidar;
        scene::asset_cache assets;
        scene::scene world{ assets };
        simulation::scene_stream stream{ { "host-a" }, { .condition = &lidar } };
        simulation::scene_applier applier;
    };

    const update_time first{ .step = 0, .time = 0ms };
    const update_time second{ .step = 1, .time = 20ms };
} // namespace

TEST_CASE("scene stream: entity_update creates the entities with their components", "[workbench][unit]")
{
    stream_fixture fixture;

    auto vehicle_operation =
        create(vehicle_id, protocol::entity_category::vehicle, protocol::no_entity, "host-a vehicle");
    vehicle_operation.flags = protocol::entity_flags::primary | protocol::entity_flags::pickable;
    vehicle_operation.display = { .shape = protocol::display_shape::mesh_asset,
                                  .extent = { 4.2f, 1.8f, 1.5f },
                                  .mesh_hash = mesh_hash };
    vehicle_operation.local_pose = at(10.0, 20.0, 0.5);
    auto camera_operation = create(world_id(2), protocol::entity_category::sensor, vehicle_id, "front_camera");
    camera_operation.display = { .shape = protocol::display_shape::frustum,
                                 .opacity = 0.5f,
                                 .horizontal_fov = 1.5f,
                                 .vertical_fov = 0.8f,
                                 .range = 12.0f };
    auto actor_operation = create(world_id(3), protocol::entity_category::actor, protocol::no_entity, "car 1042");
    actor_operation.display = { .shape = protocol::display_shape::box,
                                .extent = { 4.0f, 2.0f, 1.5f },
                                .color = { 255, 0, 0, 128 } };
    auto unknown_mesh = create(world_id(4), protocol::entity_category::vehicle, protocol::no_entity, "other");
    unknown_mesh.display = { .shape = protocol::display_shape::mesh_asset, .mesh_hash = 1 };
    fixture.send(
        from_world,
        0,
        entities(
            0,
            vehicle_operation,
            camera_operation,
            actor_operation,
            unknown_mesh,
            create(world_id(5), protocol::entity_category::route)));
    auto layered = create(host_id(1), protocol::entity_category::geometry, vehicle_id, "candidates");
    layered.layer = "planner/candidates";
    layered.flags = protocol::entity_flags::hidden_by_default;
    fixture.send(from_host, 0, entities(0, layered));

    const auto applied = fixture.commit(result_of(0, { 0, 1 }, { 0, 1 }));
    CHECK(applied.problems.empty());
    CHECK(fixture.applier.index().size() == 6);

    const auto vehicle_entity = fixture.entity(vehicle_id);
    const identity& who = fixture.registry().get<identity>(vehicle_entity);
    CHECK(who.id == vehicle_id);
    CHECK(who.name == "host-a vehicle");
    CHECK(who.category == scene::entity_category::vehicle);
    const streamed_entity& marker = fixture.registry().get<streamed_entity>(vehicle_entity);
    CHECK(marker.category == scene::entity_category::vehicle);
    CHECK(static_cast<bool>(marker.flags & scene::streamed_entity_flags::primary));
    CHECK(static_cast<bool>(marker.flags & scene::streamed_entity_flags::pickable));
    CHECK(fixture.registry().get<vehicle>(vehicle_entity).primary);
    CHECK(fixture.world.local(vehicle_entity).position == Eigen::Vector3f{ 10.0f, 20.0f, 0.5f });
    const display_shape& model = fixture.registry().get<display_shape>(vehicle_entity);
    CHECK(model.shape == shape_kind::mesh_asset);
    CHECK(model.mesh_hash == mesh_hash);
    CHECK(model.mesh_file == "vehicles/compact_car.glb");
    CHECK(model.extent == Eigen::Vector3f{ 4.2f, 1.8f, 1.5f });
    const update_stamp& stamps = fixture.registry().get<update_stamp>(vehicle_entity);
    CHECK(stamps.created == first);
    CHECK(stamps.pose == first);
    CHECK(stamps.properties == first);
    CHECK(stamps.geometry == first);

    const auto camera = fixture.entity(world_id(2));
    CHECK(fixture.registry().all_of<sensor>(camera));
    const display_shape& frustum = fixture.registry().get<display_shape>(camera);
    CHECK(frustum.shape == shape_kind::frustum);
    CHECK(frustum.horizontal_fov == 1.5f);
    CHECK(frustum.range == 12.0f);
    CHECK(frustum.opacity == 0.5f);
    CHECK(fixture.world.world(camera).translation().isApprox(Eigen::Vector3f{ 10.0f, 20.0f, 0.5f }));

    const auto actor = fixture.entity(world_id(3));
    CHECK(fixture.registry().get<identity>(actor).category == scene::entity_category::actor);
    CHECK(fixture.registry().get<display_shape>(actor).shape_color == scene::color::from_srgb8({ 255, 0, 0, 128 }));

    // A mesh no host setup has: no file, so the proxy is drawn
    CHECK(fixture.registry().get<display_shape>(fixture.entity(world_id(4))).mesh_file.empty());
    CHECK_FALSE(fixture.registry().get<vehicle>(fixture.entity(world_id(4))).primary);

    const auto route = fixture.entity(world_id(5));
    CHECK(fixture.registry().get<identity>(route).category == scene::entity_category::route);
    CHECK_FALSE(fixture.registry().all_of<display_shape>(route)); // shape none

    const streamed_entity& layer = fixture.registry().get<streamed_entity>(fixture.entity(host_id(1)));
    CHECK(layer.layer == "planner/candidates");
    CHECK(static_cast<bool>(layer.flags & scene::streamed_entity_flags::hidden_by_default));
}

TEST_CASE("scene stream: transforms, vehicle states and properties reach their components", "[workbench][unit]")
{
    stream_fixture fixture;
    fixture.commit_first_step();

    fixture.send(from_world, 2, state_of(1, 5.0));
    fixture.send(
        from_world,
        3,
        properties_of(
            1, world_id(2), { property("sensor.kind", std::string{ "lidar" }), property("sensor.rate", 10.0, "Hz") }));
    protocol::transform_update moved{ .step_index = 1 };
    moved.transforms.push_back(
        { .entity = host_id(3), .local_pose = at(3.0, 1.0), .extent = Eigen::Vector3f{ 1.0f, 2.0f, 3.0f } });
    fixture.send(from_host, 1, moved);
    fixture.send(
        from_host,
        2,
        properties_of(
            1,
            vehicle_id,
            { property("control.steering", 0.25, "rad"),
              property("planner.candidates", std::int64_t{ 12 }),
              property("planner.state", std::string{ "follow" }),
              property("planner.stopping", false),
              property("planner.goal", Eigen::Vector3d{ 1.0, 2.0, 3.0 }) }));

    auto applied = fixture.commit(result_of(1, { 2, 4 }, { 1, 3 }));
    CHECK(applied.problems.empty());

    const auto vehicle_entity = fixture.entity(vehicle_id);
    const vehicle& component = fixture.registry().get<vehicle>(vehicle_entity);
    CHECK(component.state.time == 20ms);
    CHECK(component.state.speed == 7.5f);
    CHECK(component.state.steering_angle == 0.1f);
    CHECK(component.state.linear_velocity == Eigen::Vector3f{ 7.5f, 0.0f, 0.0f });
    CHECK(fixture.world.local(vehicle_entity).position == Eigen::Vector3f{ 5.0f, 0.0f, 0.0f });
    const update_stamp& vehicle_stamps = fixture.registry().get<update_stamp>(vehicle_entity);
    CHECK(vehicle_stamps.created == first);
    CHECK(vehicle_stamps.pose == second);
    CHECK(vehicle_stamps.properties == second); // the host's
    CHECK(vehicle_stamps.geometry == first);

    const auto lidar = fixture.entity(world_id(2));
    CHECK(fixture.registry().get<sensor>(lidar).kind == sensor_kind::lidar);
    CHECK(fixture.registry().get<update_stamp>(lidar).pose == first);

    const auto object = fixture.entity(host_id(3));
    CHECK(fixture.world.local(object).position == Eigen::Vector3f{ 3.0f, 1.0f, 0.0f });
    CHECK_FALSE(fixture.registry().all_of<display_shape>(object)); // an extent needs a shape

    const properties& values = fixture.registry().get<properties>(vehicle_entity);
    REQUIRE(values.find("control.steering") != nullptr);
    CHECK(values.find("control.steering")->value == property_value{ 0.25 });
    CHECK(values.find("control.steering")->unit == "rad");
    CHECK(values.find("planner.goal")->value == property_value{ Eigen::Vector3d{ 1.0, 2.0, 3.0 } });

    // Numbers only, in the messages' order
    REQUIRE(applied.signals.size() == 3);
    CHECK(applied.signals[0].source == from_world);
    CHECK(applied.signals[0].entity == world_id(2));
    CHECK(applied.signals[0].key == "sensor.rate");
    CHECK(applied.signals[0].unit == "Hz");
    CHECK(applied.signals[1].source == from_host);
    CHECK(applied.signals[1].entity == vehicle_id);
    CHECK(applied.signals[1].key == "control.steering");
    CHECK(applied.signals[1].value == 0.25);
    CHECK(applied.signals[2].key == "planner.candidates");
    CHECK(applied.signals[2].value == 12.0);

    // A removed key
    protocol::entity_properties removal{ .step_index = 2 };
    removal.updates.push_back({ .entity = vehicle_id, .removed = { "planner.state" } });
    fixture.send(from_host, 3, removal);
    fixture.commit(result_of(2, { 4, 4 }, { 3, 4 }));
    CHECK(fixture.registry().get<properties>(vehicle_entity).find("planner.state") == nullptr);
    CHECK(fixture.registry().get<properties>(vehicle_entity).find("planner.goal") != nullptr);
}

TEST_CASE("scene stream: an extent changes the display shape", "[workbench][unit]")
{
    stream_fixture fixture;
    auto box = create(host_id(1), protocol::entity_category::object);
    box.display = { .shape = protocol::display_shape::box, .extent = { 1.0f, 1.0f, 1.0f } };
    fixture.send(from_host, 0, entities(0, box));
    protocol::transform_update moved{ .step_index = 0 };
    moved.transforms.push_back(
        { .entity = host_id(1), .local_pose = at(3.0), .extent = Eigen::Vector3f{ 1.0f, 2.0f, 3.0f } });
    fixture.send(from_host, 1, moved);
    fixture.commit(result_of(0, { 0, 0 }, { 0, 2 }));
    CHECK(
        fixture.registry().get<display_shape>(fixture.entity(host_id(1))).extent ==
        Eigen::Vector3f{ 1.0f, 2.0f, 3.0f });
    CHECK(fixture.world.local(fixture.entity(host_id(1))).scale == Eigen::Vector3f::Ones());
}

TEST_CASE("scene stream: geometry chunks are replaced, removed and cleared", "[workbench][unit]")
{
    stream_fixture fixture;
    fixture.commit_first_step();
    const auto chunk_of = [](const std::uint32_t id, const float x)
    {
        protocol::geometry_chunk chunk{ .chunk = id, .topology = protocol::geometry_topology::line_strip };
        chunk.origin = { 1.0, 2.0, 3.0 };
        chunk.positions = { { 0.0f, 0.0f, 0.0f }, { x, 0.0f, 0.0f } };
        chunk.colors = std::vector<protocol::color>{ { 1, 2, 3, 4 }, { 5, 6, 7, 8 } };
        chunk.style = { .color = { 0, 255, 0, 255 },
                        .opacity = 0.5f,
                        .lit = true,
                        .line_width = 3.0f,
                        .point_size = 0.2f,
                        .draw_layer = protocol::draw_layer::overlay };
        chunk.labels = std::vector<protocol::geometry_label>{ { .position = { x, 0.0f, 1.0f }, .text = "cost 3" } };
        return chunk;
    };

    protocol::geometry_update update{ .step_index = 1, .entity = host_id(1) };
    update.chunks = { chunk_of(1, 1.0f), chunk_of(2, 2.0f) };
    fixture.send(from_host, 1, update);
    CHECK(fixture.commit(result_of(1, { 2, 2 }, { 1, 2 })).problems.empty());

    const auto trajectory = fixture.entity(host_id(1));
    const auto geometry = [&]() -> const belief_geometry&
    { return fixture.registry().get<belief_geometry>(trajectory); };
    REQUIRE(geometry().chunks().size() == 2);
    const geometry_chunk& chunk = *geometry().find(2);
    CHECK(chunk.topology == geometry_topology::line_strip);
    CHECK(chunk.origin == Eigen::Vector3d{ 1.0, 2.0, 3.0 });
    CHECK(chunk.positions[1] == Eigen::Vector3f{ 2.0f, 0.0f, 0.0f });
    CHECK(chunk.colors == std::vector<std::array<std::uint8_t, 4>>{ { 1, 2, 3, 4 }, { 5, 6, 7, 8 } });
    CHECK(chunk.style.style_color == scene::color::from_srgb8({ 0, 255, 0, 255 }));
    CHECK(chunk.style.opacity == 0.5f);
    CHECK(chunk.style.lit);
    CHECK(chunk.style.line_width == 3.0f);
    CHECK(chunk.style.point_size == 0.2f);
    CHECK(chunk.style.layer == scene::draw_layer::overlay);
    REQUIRE(chunk.labels.size() == 1);
    CHECK(chunk.labels[0].text == "cost 3");
    CHECK(chunk.labels[0].position == Eigen::Vector3f{ 2.0f, 0.0f, 1.0f });
    CHECK(fixture.registry().get<update_stamp>(trajectory).geometry == second);
    CHECK(fixture.registry().get<update_stamp>(trajectory).pose == first);

    // Chunk 1 goes and chunk 2 is replaced
    update = { .step_index = 2, .entity = host_id(1) };
    update.chunks = { { .chunk = 1, .operation = protocol::chunk_operation::remove }, chunk_of(2, 9.0f) };
    fixture.send(from_host, 2, update);
    fixture.commit(result_of(2, { 2, 2 }, { 2, 3 }));
    REQUIRE(geometry().chunks().size() == 1);
    CHECK(geometry().find(2)->positions[1].x() == 9.0f);

    // Everything goes before the new chunk
    update = { .step_index = 3, .entity = host_id(1), .clear = true };
    update.chunks = { chunk_of(7, 1.0f) };
    fixture.send(from_host, 3, update);
    fixture.commit(result_of(3, { 2, 2 }, { 3, 4 }));
    REQUIRE(geometry().chunks().size() == 1);
    CHECK(geometry().find(7) != nullptr);
}

TEST_CASE("scene stream: world tiles become entities under the world group", "[workbench][unit]")
{
    stream_fixture fixture;
    protocol::world_tiles tiles{ .step_index = 0 };
    tiles.anchors.push_back(
        { .anchor_cell = 16,
          .translation = { 1000.0, 0.0, 2.0 },
          .rotation = Eigen::Quaterniond{ Eigen::AngleAxisd{ std::numbers::pi / 2.0, Eigen::Vector3d::UnitZ() } } });
    tiles.tiles.push_back(
        { .tile_id = 0xabc,
          .anchor_cell = 16,
          .lods = { { .lod = 20, .hash = 77 } },
          .origin = { 10.0, 20.0, 1.0 },
          .bounds_min = { 5.0f, 15.0f, 0.0f },
          .bounds_max = { 15.0f, 25.0f, 4.0f } });
    tiles.tiles.push_back({ .tile_id = 0xabd, .anchor_cell = 17 });
    tiles.sun.direction = { 0.0f, 0.6f, 0.8f };
    fixture.send(from_world, 0, tiles);

    const auto applied = fixture.commit(result_of(0, { 0, 1 }, { 0, 0 }));
    REQUIRE(applied.sun);
    CHECK(applied.sun->direction == Eigen::Vector3f{ 0.0f, 0.6f, 0.8f });
    REQUIRE(applied.problems.size() == 1); // the tile without its anchor
    CHECK(applied.problems[0].message.contains("0xabd"));

    const auto view = fixture.registry().view<world_tile>();
    REQUIRE(view.size() == 1);
    const scene::entity tile = *view.begin();
    const world_tile& component = fixture.registry().get<world_tile>(tile);
    CHECK(component.tile_id == 0xabc);
    CHECK(component.anchor_cell == 16);
    CHECK(component.lods == std::vector<tile_lod>{ { .lod = 20, .hash = 77 } });
    CHECK(component.bounds.minimum == Eigen::Vector3f{ -5.0f, -5.0f, -1.0f });
    CHECK(component.bounds.maximum == Eigen::Vector3f{ 5.0f, 5.0f, 3.0f });
    CHECK(fixture.registry().get<identity>(tile).category == scene::entity_category::world_tile);
    CHECK(fixture.world.world(tile).translation().isApprox(Eigen::Vector3f{ 980.0f, 10.0f, 3.0f }));
    CHECK((fixture.world.world(tile).linear() * Eigen::Vector3f::UnitX()).isApprox(Eigen::Vector3f::UnitY()));
    CHECK(fixture.applier.index().size() == 0); // the stream gives them no id

    // Reset keeps them, as a spawn can be picked on them while stopped; a new run replaces them
    simulation::destroy_streamed_entities(fixture.world);
    CHECK(fixture.registry().view<world_tile>().size() == 1);
    fixture.begin();
    CHECK(fixture.registry().view<world_tile>().size() == 0);
    fixture.send(from_world, 0, tiles);
    fixture.commit(result_of(0, { 0, 1 }, { 0, 0 }));
    CHECK(fixture.registry().view<world_tile>().size() == 1);
}

TEST_CASE("scene stream: events and ideal objects come back with the step", "[workbench][unit]")
{
    stream_fixture fixture;
    fixture.send(from_world, 0, event_of(0, "from the world"));
    wh::ideal_objects_record record;
    record.request.prefix.step_index = 0;
    fixture.stream.receive(from_world, stream_channel::objects, frame_of(1, record), 0);
    fixture.send(from_host, 0, event_of(0, "overtake"));

    CHECK(fixture.check(result_of(0, { 0, 2 }, { 0, 1 })) == commit_state::complete);
    const auto applied = fixture.commit(result_of(0, { 0, 2 }, { 0, 1 }));
    REQUIRE(applied.events.size() == 2);
    CHECK(applied.events[0].source == from_world);
    CHECK(applied.events[0].event.name == "from the world");
    CHECK(applied.events[1].source == from_host);
    CHECK(applied.events[1].event.kind == protocol::timeline_event_kind::model_event);
    REQUIRE(applied.objects.size() == 1);
    CHECK(applied.objects[0].host == 0);
}

TEST_CASE("scene stream: a step commits only when every range is in", "[workbench][unit]")
{
    const auto vehicle_message = entities(0, create(vehicle_id, protocol::entity_category::vehicle));
    const auto state_message = state_of(0, 1.0);
    const auto child_message = entities(0, create(host_id(1), protocol::entity_category::geometry, vehicle_id));

    auto result = result_of(0, { 0, 2 }, { 0, 1 });
    result.sensor_ranges.push_back({ .host_id = "host-a", .sensor_id = 0, .first = 0, .end = 3 });

    // Every arrival order of the World's two messages, the host's and the lidar's range
    std::vector<int> order{ 0, 1, 2, 3 };
    do
    {
        stream_fixture fixture;
        for (std::size_t i = 0; i < order.size(); ++i)
        {
            CHECK(fixture.check(result) == commit_state::waiting);
            CHECK_FALSE(fixture.stream.describe_missing(result).empty());
            CHECK_FALSE(fixture.stream.take(result));
            switch (order[i])
            {
            case 0:
                fixture.send(from_world, 0, vehicle_message);
                break;
            case 1:
                fixture.send(from_world, 1, state_message);
                break;
            case 2:
                fixture.send(from_host, 0, child_message);
                break;
            default:
                fixture.lidar.arrived = 3;
                break;
            }
        }
        CHECK(fixture.check(result) == commit_state::complete);
        CHECK(fixture.stream.describe_missing(result).empty());

        // The World first: the host's child has its parent
        const auto applied = fixture.commit(result);
        CHECK(applied.problems.empty());
        CHECK(fixture.exists(host_id(1)));
    }
    while (std::ranges::next_permutation(order).found);
}

TEST_CASE("scene stream: sequences decide the order, duplicates go and the next step waits", "[workbench][unit]")
{
    stream_fixture fixture;
    fixture.commit_first_step();

    // Step 2's messages are in before step 1's, which come in reverse
    protocol::transform_update late{ .step_index = 2 };
    late.transforms.push_back({ .entity = host_id(3), .local_pose = at(30.0) });
    fixture.send(from_host, 3, late);
    protocol::transform_update moved{ .step_index = 1 };
    moved.transforms.push_back({ .entity = host_id(4), .local_pose = at(4.0) });
    fixture.send(from_host, 2, moved);
    fixture.send(from_world, 2, state_of(1, 5.0));
    const auto result = result_of(1, { 2, 3 }, { 1, 3 });
    CHECK(fixture.check(result) == commit_state::waiting);
    CHECK(fixture.stream.describe_missing(result) == "message 1 of host-a");
    fixture.send(from_host, 1, entities(1, create(host_id(4), protocol::entity_category::object, host_id(2))));
    CHECK(fixture.check(result) == commit_state::complete);

    // A retry publishes everything again, before and after the commit
    fixture.send(from_host, 2, moved);
    CHECK(fixture.commit(result).problems.empty());
    CHECK(fixture.world.local(fixture.entity(host_id(4))).position.x() == 4.0f);
    CHECK(fixture.world.local(fixture.entity(host_id(3))).position.x() == 0.0f);
    fixture.send(from_host, 1, entities(1, create(host_id(4), protocol::entity_category::object, host_id(2))));
    fixture.send(from_world, 2, state_of(1, 5.0));

    const auto next = result_of(2, { 3, 3 }, { 3, 4 });
    CHECK(fixture.check(next) == commit_state::complete);
    CHECK(fixture.commit(next).problems.empty());
    CHECK(fixture.world.local(fixture.entity(host_id(3))).position.x() == 30.0f);

    // A step that published nothing
    CHECK(fixture.check(result_of(3, { 3, 3 }, { 4, 4 })) == commit_state::complete);
}

TEST_CASE("scene stream: silence with messages missing is incomplete", "[workbench][unit]")
{
    stream_fixture fixture;
    const auto result = result_of(0, { 0, 2 }, { 0, 0 });
    fixture.send(from_world, 0, event_of(0, "a"));
    const auto arrived = fixture.stream.last_arrival();
    CHECK(arrived > clock_type::time_point{});

    // 5 s after the later of the reply and the last arrival
    const auto state_at = [&](const clock_type::time_point reply_at, const clock_type::time_point now)
    {
        const auto state = fixture.stream.check(result, reply_at, now);
        REQUIRE(state);
        return *state;
    };
    CHECK(state_at(arrived - 1s, arrived + 4999ms) == commit_state::waiting);
    CHECK(state_at(arrived - 1s, arrived + 5000ms) == commit_state::incomplete);
    CHECK(state_at(arrived + 2s, arrived + 6999ms) == commit_state::waiting);
    CHECK(state_at(arrived + 2s, arrived + 7000ms) == commit_state::incomplete);

    // A retry's message completes it
    fixture.send(from_world, 1, event_of(0, "b"));
    CHECK(state_at(arrived - 1s, arrived + 60s) == commit_state::complete);
}

TEST_CASE("scene stream: each message is reported to the coordinator's activity", "[workbench][unit]")
{
    int arrived = 0;
    simulation::scene_stream stream{ { "host-a" }, { .arrived = [&] { ++arrived; } } };
    const auto frame = frame_of(0, event_of(0, "a"));
    stream.receive(from_world, stream_channel::event, frame);
    stream.receive(from_host, stream_channel::event, frame);
    CHECK(arrived == 2);
}

TEST_CASE("scene stream: a damaged message is an error once and a retry heals it", "[workbench][unit]")
{
    const tests::log_capture log{ "workbench" };
    stream_fixture fixture;
    const auto result = result_of(0, { 0, 2 }, { 0, 0 });
    fixture.send(from_world, 0, event_of(0, "a"));
    const auto frame = frame_of(1, event_of(0, "b"));
    const auto now = clock_type::now();

    SECTION("a payload that ends early")
    {
        auto damaged = frame;
        damaged[network::frame_header_size + 8] = std::byte{ 0xff }; // the events' count
        fixture.stream.receive(from_world, stream_channel::event, damaged);
    }
    SECTION("no header")
    {
        fixture.stream.receive(from_world, stream_channel::event, std::vector<std::byte>(10));
    }
    SECTION("another channel's type")
    {
        fixture.stream.receive(from_world, stream_channel::transform, frame);
    }
    SECTION("a vehicle that isn't a root")
    {
        fixture.send(from_world, 1, entities(0, create(vehicle_id, protocol::entity_category::vehicle, world_id(5))));
    }

    const auto failed = fixture.stream.check(result, now, now);
    REQUIRE_FALSE(failed);
    CHECK(network::is_error(failed.error(), network::protocol_error_kind::invalid_value));
    CHECK(failed.error().message.contains("world"));
    CHECK(fixture.check(result) == commit_state::waiting); // once

    fixture.stream.receive(from_world, stream_channel::event, frame);
    CHECK(fixture.check(result) == commit_state::complete);
    CHECK(fixture.commit(result).events.size() == 2);
}

TEST_CASE("scene stream: a damaged message of a later step doesn't fail this one", "[workbench][unit]")
{
    const tests::log_capture log{ "workbench" };
    stream_fixture fixture;
    fixture.send(from_world, 1, entities(1, create(vehicle_id, protocol::entity_category::vehicle, world_id(5))));
    CHECK(fixture.check(result_of(0, { 0, 1 }, { 0, 0 })) == commit_state::waiting);
    fixture.send(from_world, 0, event_of(0, "a"));
    fixture.commit(result_of(0, { 0, 1 }, { 0, 0 }));

    const auto now = clock_type::now();
    CHECK_FALSE(fixture.stream.check(result_of(1, { 1, 2 }, { 0, 0 }), now, now));
}

TEST_CASE("scene stream: ranges that can't be are protocol errors", "[workbench][unit]")
{
    stream_fixture fixture;
    const auto now = clock_type::now();
    const auto refused = [&](const world::step_result& result)
    {
        const auto state = fixture.stream.check(result, now, now);
        const auto taken = fixture.stream.take(result);
        return !state && network::is_error(state.error(), network::protocol_error_kind::invalid_value) && !taken;
    };

    CHECK(refused({ .step_index = 0 }));
    auto result = result_of(0, { 0, 0 }, { 0, 0 });
    std::ranges::reverse(result.sources);
    CHECK(refused(result));
    result = result_of(0, { 0, 0 }, { 0, 0 });
    result.sources[1].source = "host-b";
    CHECK(refused(result));
    result = result_of(0, { 0, 0 }, { 0, 0 });
    result.sources.push_back(result.sources.back());
    CHECK(refused(result));
    CHECK(refused(result_of(0, { 1, 2 }, { 0, 0 })));
    CHECK(refused(result_of(0, { 0, 0 }, { 1, 0 })));
    CHECK_FALSE(refused(result_of(0, { 0, 0 }, { 0, 0 })));
}

TEST_CASE("scene stream: deleting a vehicle takes its sensors and the host's children", "[workbench][unit]")
{
    stream_fixture fixture;
    fixture.commit_first_step();
    REQUIRE(fixture.exists(host_id(1)));

    // The host's own messages of the same step still name its child
    fixture.send(from_world, 2, entities(1, remove(vehicle_id), remove(world_id(2))));
    protocol::geometry_update drawn{ .step_index = 1, .entity = host_id(1) };
    drawn.chunks.push_back({ .chunk = 1, .topology = protocol::geometry_topology::points });
    fixture.send(
        from_host,
        1,
        entities(1, create(host_id(5), protocol::entity_category::geometry, host_id(1)), remove(host_id(1))));
    fixture.send(from_host, 2, drawn);
    fixture.send(from_host, 3, properties_of(1, host_id(5), { property("a.b", 1.0) }));
    const auto applied = fixture.commit(result_of(1, { 2, 3 }, { 1, 4 }));

    CHECK(applied.problems.empty());
    CHECK_FALSE(fixture.exists(vehicle_id));
    CHECK_FALSE(fixture.exists(world_id(2)));
    CHECK_FALSE(fixture.exists(host_id(1)));
    CHECK_FALSE(fixture.exists(host_id(5)));
    CHECK(fixture.exists(host_id(2)));
    CHECK(fixture.exists(host_id(3)));
    CHECK(fixture.applier.index().size() == 2);

    // An id may come back: a recorded actor that appears again
    fixture.send(from_world, 3, entities(2, create(vehicle_id, protocol::entity_category::vehicle)));
    CHECK(fixture.commit(result_of(2, { 3, 4 }, { 4, 4 })).problems.empty());
    CHECK(fixture.exists(vehicle_id));
}

TEST_CASE("scene stream: a discontinuity jumps instead of moving", "[workbench][unit]")
{
    stream_fixture fixture;
    fixture.commit_first_step();
    const auto previous_x = [&](const protocol::entity_id id)
    { return fixture.registry().get<previous_world>(fixture.entity(id)).world.translation().x(); };

    // Applies without end_tick, as the snapshot sees it
    const auto apply = [&](const world::step_result& result)
    {
        auto messages = fixture.stream.take(result);
        REQUIRE(messages);
        fixture.applier.apply(fixture.world, std::move(*messages), result.step_index, 0ms);
        fixture.world.update_world_transforms();
    };

    fixture.send(from_world, 2, state_of(1, 5.0));
    protocol::transform_update moved{ .step_index = 1 };
    moved.transforms.push_back({ .entity = host_id(3), .local_pose = at(3.0) });
    moved.transforms.push_back({ .entity = host_id(2), .local_pose = at(0.0) });
    fixture.send(from_host, 1, moved);
    apply(result_of(1, { 2, 3 }, { 1, 2 }));
    CHECK(previous_x(vehicle_id) == 0.0f);
    CHECK(previous_x(world_id(2)) == 0.0f);
    CHECK(previous_x(host_id(3)) == 0.0f);
    fixture.world.end_tick();

    fixture.send(from_world, 3, state_of(2, 50.0, true));
    moved.step_index = 2;
    moved.transforms[0].local_pose = at(30.0);
    moved.discontinuous = { host_id(3) };
    fixture.send(from_host, 2, moved);
    apply(result_of(2, { 3, 4 }, { 2, 3 }));
    CHECK(previous_x(vehicle_id) == 50.0f);
    CHECK(previous_x(world_id(2)) == 50.0f); // the subtree too
    CHECK(previous_x(host_id(3)) == 30.0f);
    fixture.world.end_tick();
}

TEST_CASE("scene stream: what a source may not do is a problem, and the rest is applied", "[workbench][unit]")
{
    const tests::log_capture log{ "workbench" };
    stream_fixture fixture;
    fixture.commit_first_step();

    fixture.send(
        from_host,
        1,
        entities(
            1,
            create(world_id(9), protocol::entity_category::object), // the World's id
            create(protocol::make_entity_id(protocol::entity_source::host, 1, 9), protocol::entity_category::object),
            create(protocol::make_entity_id(protocol::entity_source::host, 0, 0), protocol::entity_category::object),
            create(host_id(3), protocol::entity_category::object), // exists
            create(host_id(10), protocol::entity_category::object, world_id(2)), // not its vehicle
            create(host_id(11), protocol::entity_category::object, host_id(99)), // no such parent
            remove(vehicle_id),
            remove(host_id(98)),
            create(host_id(12), protocol::entity_category::object, host_id(2))));
    protocol::transform_update moved{ .step_index = 1 };
    moved.transforms.push_back({ .entity = vehicle_id, .local_pose = at(9.0) });
    moved.transforms.push_back({ .entity = host_id(12), .local_pose = at(12.0) });
    fixture.send(from_host, 2, moved);
    fixture.send(from_host, 3, properties_of(1, world_id(2), { property("a", 1.0) }));
    fixture.send(from_host, 4, protocol::geometry_update{ .step_index = 1, .entity = vehicle_id });
    auto not_a_vehicle = state_of(1, 1.0);
    not_a_vehicle.entity = world_id(2);
    fixture.send(from_world, 2, not_a_vehicle);

    const auto applied = fixture.commit(result_of(1, { 2, 3 }, { 1, 5 }));
    REQUIRE(applied.problems.size() == 12);
    CHECK(applied.problems[0].message == "world, message 2: gives the state of entity 0x2, which isn't a vehicle");
    CHECK(
        std::ranges::all_of(
            applied.problems,
            [](const avis::error& found)
            { return network::is_error(found, network::protocol_error_kind::invalid_value); }));
    CHECK(applied.problems[1].message.starts_with("host-a, message 1: "));
    CHECK(fixture.world.local(fixture.entity(host_id(12))).position.x() == 12.0f);
    CHECK(fixture.world.local(fixture.entity(vehicle_id)).position.x() == 0.0f);
    CHECK_FALSE(fixture.exists(host_id(10)));
    CHECK(applied.signals.empty());

    // The step counts as committed
    CHECK(fixture.check(result_of(2, { 3, 3 }, { 5, 5 })) == commit_state::complete);
}

TEST_CASE("scene stream: a host's load clears its entities, and a run starts empty", "[workbench][unit]")
{
    stream_fixture fixture;
    fixture.commit_first_step();

    fixture.send(from_host, 1, event_of(1, "of the old load"));
    fixture.stream.restart_host(0);
    fixture.applier.clear_host(fixture.world, 0);
    CHECK_FALSE(fixture.exists(host_id(1)));
    CHECK_FALSE(fixture.exists(host_id(2)));
    CHECK_FALSE(fixture.exists(host_id(3)));
    CHECK(fixture.exists(vehicle_id));
    CHECK(fixture.exists(world_id(2)));

    // Its sequence starts at 0 again, the World's goes on
    fixture.send(from_host, 0, entities(1, create(host_id(1), protocol::entity_category::geometry, vehicle_id)));
    fixture.send(from_world, 2, state_of(1, 5.0));
    const auto result = result_of(1, { 2, 3 }, { 0, 1 });
    CHECK(fixture.check(result) == commit_state::complete);
    CHECK(fixture.commit(result).problems.empty());

    // A new run, with leftovers of the old one staged and arriving late
    fixture.send(from_world, 3, state_of(2, 6.0));
    fixture.begin();
    CHECK(fixture.applier.index().size() == 0);
    CHECK(fixture.registry().view<streamed_entity>().size() == 0);
    CHECK_FALSE(fixture.world.find(vehicle_id));
    fixture.send(from_world, 1, state_of(2, 6.0));
    fixture.commit_first_step();
    CHECK(fixture.world.local(fixture.entity(vehicle_id)).position.x() == 0.0f);
}

TEST_CASE("scene stream: a leftover of another step doesn't complete a range", "[workbench][unit]")
{
    const tests::log_capture log{ "workbench" };
    stream_fixture fixture;
    fixture.send(from_world, 0, event_of(40, "of the run before"));
    const auto result = result_of(0, { 0, 1 }, { 0, 0 });
    CHECK(fixture.check(result) == commit_state::waiting);
    fixture.send(from_world, 0, event_of(0, "of this run"));
    CHECK(fixture.check(result) == commit_state::complete);
    const auto applied = fixture.commit(result);
    REQUIRE(applied.events.size() == 1);
    CHECK(applied.events[0].event.name == "of this run");
}

TEST_CASE("scene stream: Reset leaves the index without entities", "[workbench][unit]")
{
    stream_fixture fixture;
    fixture.commit_first_step();
    simulation::destroy_streamed_entities(fixture.world);
    CHECK_FALSE(fixture.applier.index().find(fixture.world, vehicle_id));
    fixture.send(from_world, 2, state_of(1, 5.0));
    CHECK(fixture.commit(result_of(1, { 2, 3 }, { 1, 1 })).problems.empty());
}

TEST_CASE("scene stream: a source that isn't one is refused", "[workbench][unit]")
{
    const tests::log_capture log{ "workbench" };
    const tests::recorded_assertions assertions;
    stream_fixture fixture;
    const auto frame = frame_of(0, event_of(0, "a"));
    fixture.stream.receive(2, stream_channel::event, frame);
    fixture.stream.receive(from_world, stream_channel::objects, frame, 1);
    fixture.stream.restart_host(1);
    CHECK(fixture.check(result_of(0, { 0, 1 }, { 0, 0 })) == commit_state::waiting);
#ifndef NDEBUG
    CHECK(assertions.count() == 3);
#endif
}

TEST_CASE("scene stream: subscribes to the World's and the hosts' keys", "[workbench][network]")
{
    const std::string endpoint = tests::free_loopback_endpoint();
    network::session workbench = tests::open_session(tests::loopback_configuration({ endpoint }));
    network::session sender = tests::open_session(tests::loopback_configuration({}, { endpoint }));

    const std::string session_id = "0123456789abcdef";
    const std::vector<std::string> hosts{ "host-a" };
    auto subscribed = simulation::scene_stream::subscribe(workbench, session_id, "world-0", hosts);
    if (!subscribed)
    {
        FAIL(subscribed.error().message);
    }
    simulation::scene_stream& stream = **subscribed;

    const auto put = [&](const result<std::string>& key, const std::vector<std::byte>& frame)
    {
        REQUIRE(key);
        auto publisher = sender.declare_publisher(*key);
        REQUIRE(publisher);
        REQUIRE(publisher->put(network::message_buffer::copy_of(frame)));
    };
    const auto send_all = [&]
    {
        using enum keys::world_scene_channel;
        const auto of_world = [&](const keys::world_scene_channel channel)
        { return keys::world_scene(session_id, "world-0", channel); };
        put(of_world(entity), frame_of(0, entities(0, create(vehicle_id, protocol::entity_category::vehicle))));
        put(of_world(tiles), frame_of(1, protocol::world_tiles{}));
        put(of_world(transform), frame_of(2, protocol::transform_update{}));
        put(of_world(vehicle), frame_of(3, state_of(0, 1.0)));
        put(of_world(properties), frame_of(4, protocol::entity_properties{}));
        put(of_world(geometry), frame_of(5, protocol::geometry_update{ .entity = vehicle_id }));
        put(of_world(event), frame_of(6, event_of(0, "w")));
        put(keys::objects(session_id, "world-0", "host-a"), frame_of(7, wh::ideal_objects_record{}));
        using host = keys::host_scene_channel;
        const auto of_host = [&](const host channel) { return keys::host_scene(session_id, "host-a", channel); };
        put(of_host(host::entity), frame_of(0, entities(0, create(host_id(1), protocol::entity_category::object))));
        put(of_host(host::transform), frame_of(1, protocol::transform_update{}));
        put(of_host(host::properties), frame_of(2, protocol::entity_properties{}));
        put(of_host(host::geometry), frame_of(3, protocol::geometry_update{ .entity = host_id(1) }));
        put(of_host(host::event), frame_of(4, event_of(0, "h")));
    };

    // Until the subscriptions have reached the sender, what it sends is lost; as with a retry, it sends again
    const auto result = result_of(0, { 0, 8 }, { 0, 5 });
    CHECK(
        tests::wait_for(
            [&]
            {
                send_all();
                const auto now = clock_type::now();
                const auto state = stream.check(result, now, now);
                return state && *state == commit_state::complete;
            }));
    const auto messages = stream.take(result);
    REQUIRE(messages);
    REQUIRE(messages->size() == 13);
    CHECK(messages->front().source == from_world);
    CHECK(messages->back().source == from_host);

    const std::vector<std::string> invalid_host{ "host*" };
    CHECK_FALSE(simulation::scene_stream::subscribe(workbench, session_id, "world-0", invalid_host));
}
