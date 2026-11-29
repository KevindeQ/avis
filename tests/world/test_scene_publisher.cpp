// The World's scene stream (docs/tasks/19-world.md §19.15, docs/design/05-world.md §9, 02 §6) on the synthetic world:
// step 0 creates the vehicles with their sensors, the actors present, the routes and the world bounds, and lists the
// tiles with the run's sun; a step with no change publishes only vehicle_state; an actor appears with a discontinuity,
// moves, and is removed after its track ends; the message order and the id order hold; identical runs give identical
// bytes; large geometry is split over messages.

#include "helpers/runtime_fixture.h"
#include "world/run_loader.h"
#include "world/scene_publisher.h"
#include "world/sensors/capture_schedule.h"
#include "world/step_wiring.h"
#include "world/synthetic_world.h"
#include "world/world_state.h"
#include "world/world_store.h"

#include "avis/geo/frames.h"
#include "avis/network/framing.h"
#include "avis/runtime.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace avis;
using namespace avis::world;
using Catch::Matchers::WithinAbs;

namespace
{
    namespace protocol = network::protocol;
    namespace control = network::protocol::world;
    namespace wh = network::protocol::world_host;

    constexpr std::int64_t step_ns = avis::tests::synthetic_step_ns;

    runtime_configuration publisher_runtime_configuration()
    {
        runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 4;
        return configuration;
    }

    run_sensor sensor(
        std::string name,
        const wh::sensor_kind kind,
        std::string model,
        const wh::pose_binding binding = wh::pose_binding::vehicle)
    {
        run_sensor sensor{ .name = std::move(name), .kind = kind, .model = std::move(model), .pose_binding = binding };
        sensor.mount.position = { 1.0, 0.0, 1.5 };
        sensor.schedule = sensors::capture_schedule{ 10.0, 0, step_ns };
        return sensor;
    }

    // Two hosts on the synthetic world: host-a with a lidar, a camera and a world-bound gnss_imu, host-b with none
    class publisher_fixture
    {
    protected:
        publisher_fixture() : runtime_{ publisher_runtime_configuration() }
        {
            auto store = world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
            REQUIRE(store.has_value());
            store_ = std::move(*store);
        }

        void load(const std::optional<control::sun_override> sun = std::nullopt)
        {
            control::load_request request = avis::tests::synthetic_load_request(
                { avis::tests::synthetic_host("host-a", 0), avis::tests::synthetic_host("host-b", 1, "on_drawn") });
            request.sun_override = sun;
            const std::vector<world_location> worlds{ { .world_id = "synthetic",
                                                        .directory = avis::tests::synthetic_directory() } };
            load_outcome outcome = load_run(request, { .worlds = worlds, .gpu_supported = true }, *store_, *store_);
            REQUIRE(outcome.run.has_value());
            run_ = std::make_unique<loaded_run>(std::move(*outcome.run));

            vehicle_.contact_mesh.bounds.extend(Eigen::Vector3f{ -0.8F, -1.0F, 0.05F });
            vehicle_.contact_mesh.bounds.extend(Eigen::Vector3f{ 3.2F, 1.0F, 1.45F });
            vehicle_.display_hash = 0x1234;

            run_sensor lidar = sensor("roof", wh::sensor_kind::lidar, "raycast_mesh");
            lidar.radius_m = 120.0;
            run_sensor camera = sensor("front", wh::sensor_kind::camera, "rasterized_camera");
            camera.radius_m = 500.0;
            camera.calibration = wh::camera_calibration{
                .width = 1408, .height = 376, .fx = 704.0, .fy = 704.0, .cx = 704.0, .cy = 188.0
            };
            sensors_ = { std::move(lidar),
                         std::move(camera),
                         sensor("mast", wh::sensor_kind::gnss_imu, "ideal_gnss_imu", wh::pose_binding::world) };
            hosts_ = { { .host = &run_->hosts[0], .vehicle = &vehicle_, .sensors = sensors_ },
                       { .host = &run_->hosts[1], .vehicle = &vehicle_ } };
        }

        wired_run wired() const
        {
            return { .session_id = "0123456789abcdef", .world_id = "world-0", .run = run_.get(), .hosts = hosts_ };
        }

        scene_publisher publisher(const std::size_t geometry_bytes = default_geometry_bytes) const
        {
            return scene_publisher{ world_state{ wired() }, geometry_bytes };
        }

        // State k: the vehicles where they spawned, the actors at t_k
        std::shared_ptr<const composed_state> state(const std::uint64_t k) const
        {
            composed_state state{ .step_index = k, .simulation_time_ns = static_cast<std::int64_t>(k) * step_ns };
            state.actors = run_->actors.at(state.simulation_time_ns);
            for (const run_host& host : run_->hosts)
            {
                composed_vehicle vehicle{ .host_id = host.request.host_id,
                                          .entity = host.vehicle,
                                          .group = host.group,
                                          .state = host.initial_state };
                vehicle.state.simulation_time_ns = state.simulation_time_ns;
                state.vehicles.push_back(std::move(vehicle));
            }
            return std::make_shared<const composed_state>(std::move(state));
        }

        std::size_t actor_named(const std::string_view name) const
        {
            const auto actors = run_->actors.actors();
            const auto found = std::ranges::find(actors, name, &world_actor::name);
            REQUIRE(found != actors.end());
            return static_cast<std::size_t>(found - actors.begin());
        }

        avis::runtime runtime_;
        std::unique_ptr<world_store> store_;
        std::unique_ptr<loaded_run> run_;
        registered_vehicle vehicle_;
        std::vector<run_sensor> sensors_;
        std::vector<wired_host> hosts_;
    };

    std::vector<scene_frame> messages(scene_publisher& publisher, std::shared_ptr<const composed_state> state)
    {
        auto frames = publisher.step_messages(std::move(state));
        REQUIRE(frames.has_value());
        return std::move(*frames);
    }

    protocol::message_type type_of(const scene_frame& frame)
    {
        const auto header = network::decode_header(frame.frame.span());
        REQUIRE(header.has_value());
        return header->message_type;
    }

    std::vector<protocol::message_type> types(const std::vector<scene_frame>& frames)
    {
        std::vector<protocol::message_type> result;
        for (const scene_frame& frame : frames)
        {
            result.push_back(type_of(frame));
        }
        return result;
    }

    template<typename T>
    std::vector<T> all(const std::vector<scene_frame>& frames)
    {
        std::vector<T> decoded;
        for (const scene_frame& frame : frames)
        {
            if (type_of(frame) == T::type)
            {
                auto message = network::decode_message<T>(frame.frame.span());
                REQUIRE(message.has_value());
                decoded.push_back(std::move(message->second));
            }
        }
        return decoded;
    }

    template<typename T>
    T one(const std::vector<scene_frame>& frames)
    {
        std::vector<T> decoded = all<T>(frames);
        REQUIRE(decoded.size() == 1);
        return std::move(decoded.front());
    }

    const protocol::entity_operation& created(const protocol::entity_update& update, const std::string_view name)
    {
        const auto found = std::ranges::find(update.operations, name, &protocol::entity_operation::name);
        REQUIRE(found != update.operations.end());
        return *found;
    }

    std::map<std::string, protocol::property_entry>
        properties_of(const protocol::entity_properties& properties, const protocol::entity_id entity)
    {
        std::map<std::string, protocol::property_entry> entries;
        for (const protocol::property_update& update : properties.updates)
        {
            if (update.entity == entity)
            {
                for (const protocol::property_entry& entry : update.set)
                {
                    entries.emplace(entry.key, entry);
                }
            }
        }
        return entries;
    }

    double number_of(const protocol::property_entry& entry)
    {
        return std::get<double>(entry.value.value);
    }
} // namespace

TEST_CASE_METHOD(publisher_fixture, "Step 0 creates the expected entities", "[world][unit]")
{
    load();
    scene_publisher publisher = this->publisher();
    const std::vector<scene_frame> frames = messages(publisher, state(0));
    const auto update = one<protocol::entity_update>(frames);
    CHECK(protocol::validate(update).has_value());

    const protocol::entity_id host_a = vehicle_entity(0);
    SECTION("the hosted vehicles")
    {
        const auto& vehicle = created(update, "host-a vehicle");
        CHECK(vehicle.entity == host_a);
        CHECK(vehicle.parent == protocol::no_entity);
        CHECK(vehicle.category == protocol::entity_category::vehicle);
        CHECK(protocol::has_flag(vehicle.flags, protocol::entity_flags::primary));
        CHECK(vehicle.display.shape == protocol::display_shape::mesh_asset);
        CHECK(vehicle.display.mesh_hash == 0x1234);
        CHECK(vehicle.display.extent.isApprox(Eigen::Vector3f{ 4.0F, 2.0F, 1.4F }));
        CHECK(vehicle.local_pose.position == run_->hosts[0].initial_state.pose.position);
        CHECK(created(update, "host-b vehicle").entity == vehicle_entity(1));
    }
    SECTION("a sensor per subscription, with its properties")
    {
        const auto properties = one<protocol::entity_properties>(frames);
        const auto& lidar = created(update, "roof");
        CHECK(lidar.parent == host_a);
        CHECK(lidar.category == protocol::entity_category::sensor);
        CHECK(lidar.display.shape == protocol::display_shape::axes);
        CHECK(lidar.local_pose.position == Eigen::Vector3d{ 1.0, 0.0, 1.5 });
        const auto lidar_entries = properties_of(properties, lidar.entity);
        CHECK(std::get<std::string>(lidar_entries.at("sensor.kind").value.value) == "lidar");
        CHECK(std::get<std::string>(lidar_entries.at("sensor.model").value.value) == "raycast_mesh");
        CHECK(number_of(lidar_entries.at("sensor.rate")) == 10.0);
        CHECK(lidar_entries.at("sensor.rate").unit == "Hz");
        CHECK(number_of(lidar_entries.at("sensor.range")) == 120.0);

        const auto& camera = created(update, "front");
        CHECK(camera.parent == host_a);
        CHECK(camera.display.shape == protocol::display_shape::frustum);
        CHECK_THAT(camera.display.horizontal_fov, WithinAbs(0.5 * std::numbers::pi, 1e-6));
        CHECK_THAT(camera.display.vertical_fov, WithinAbs(2.0 * std::atan(188.0 / 704.0), 1e-6));
        const auto camera_entries = properties_of(properties, camera.entity);
        CHECK(std::get<std::int64_t>(camera_entries.at("sensor.resolution.width").value.value) == 1408);
        CHECK(std::get<std::string>(camera_entries.at("sensor.intrinsics.model").value.value) == "pinhole");
        CHECK(number_of(camera_entries.at("sensor.intrinsics.fx")) == 704.0);
        CHECK(camera_entries.contains("sensor.distortion.k3"));
        CHECK_FALSE(camera_entries.contains("sensor.intrinsics.xi"));

        const auto& mast = created(update, "host-a mast");
        CHECK(mast.parent == protocol::no_entity);
        CHECK(mast.local_pose.position == Eigen::Vector3d{ 1.0, 0.0, 1.5 });
    }
    SECTION("the actors present, under their group")
    {
        const auto& group = created(update, "actors");
        CHECK(group.category == protocol::entity_category::group);
        const auto& parked = created(update, "car 3");
        CHECK(parked.parent == group.entity);
        CHECK(parked.category == protocol::entity_category::actor);
        const auto entries = properties_of(one<protocol::entity_properties>(frames), parked.entity);
        CHECK(std::get<std::string>(entries.at("actor.class").value.value) == "car");
        CHECK(std::get<std::string>(entries.at("actor.origin").value.value) == "stationary");
        CHECK(entries.at("actor.height_offset").unit == "m");
        // The westbound car appears after 0.5 s
        CHECK(
            std::ranges::find(update.operations, "car 1", &protocol::entity_operation::name) ==
            update.operations.end());
    }
    SECTION("the routes and the world bounds, with their geometry")
    {
        const auto geometry = all<protocol::geometry_update>(frames);
        REQUIRE(geometry.size() == 3);
        for (std::size_t i = 0; i < 2; ++i)
        {
            const auto& route = created(update, run_->routes[i].route.name);
            CHECK(route.category == protocol::entity_category::route);
            CHECK(geometry[i].entity == route.entity);
            REQUIRE(geometry[i].chunks.size() == 1);
            const protocol::geometry_chunk& line = geometry[i].chunks[0];
            CHECK(line.topology == protocol::geometry_topology::line_strip);
            const std::vector<Eigen::Vector3d>& points = run_->routes[i].route.points;
            REQUIRE(line.positions.size() == points.size());
            CHECK((line.origin + line.positions.back().cast<double>() - points.back()).norm() < 1e-4);
        }
        const auto& bounds = created(update, "world bounds");
        CHECK(bounds.category == protocol::entity_category::geometry);
        CHECK(geometry[2].entity == bounds.entity);
        REQUIRE(geometry[2].chunks.size() == 1);
        const protocol::geometry_chunk& box = geometry[2].chunks[0];
        CHECK(box.topology == protocol::geometry_topology::lines);
        CHECK(box.positions.size() == 8);
        REQUIRE(box.indices.has_value());
        CHECK(box.indices->size() == 24);
        const scene::aabb expected = world_asset::world_bounds(*run_->pack, run_->frame);
        CHECK(box.origin == expected.minimum.cast<double>());
        CHECK(box.positions[7] == expected.maximum - expected.minimum);
    }
    SECTION("the world's tiles and its sun")
    {
        const auto tiles = one<protocol::world_tiles>(frames);
        CHECK(tiles.step_index == 0);
        // Four leaves, and one coarser mesh per level
        REQUIRE(tiles.tiles.size() == 7);
        CHECK(std::ranges::is_sorted(tiles.tiles, {}, &protocol::tile_entry::tile_id));
        for (const protocol::tile_entry& tile : tiles.tiles)
        {
            REQUIRE(tile.lods.size() == 1);
            const auto cell = geo::cell_id::from_value(tile.tile_id);
            REQUIRE(cell.has_value());
            CHECK(tile.lods[0].lod == cell->level());
            const auto stored = run_->pack->index().find(*cell, tile.lods[0].lod);
            REQUIRE(stored.has_value());
            CHECK(tile.lods[0].hash == stored->gltf_hash);
            CHECK(tile.origin == stored->origin);
            CHECK((tile.bounds_min.cast<double>() - stored->origin - stored->aabb_min.cast<double>()).norm() < 1e-3);
            CHECK(tile.bounds_max.x() > tile.bounds_min.x());
        }
        REQUIRE(tiles.anchors.size() == 1);
        const geo::rigid_transform to_run =
            geo::anchor_to_run(run_->manifest.cell_versions.front().anchor, run_->frame.anchor);
        CHECK(tiles.anchors[0].anchor_cell == run_->manifest.cell_versions.front().anchor.value());
        CHECK(tiles.anchors[0].translation == to_run.translation);

        const world_asset::sun_position sun = run_->manifest.main_drive().sun;
        CHECK_THAT(tiles.sun.direction.norm(), WithinAbs(1.0, 1e-6));
        CHECK_THAT(tiles.sun.direction.z(), WithinAbs(std::sin(sun.elevation_deg * std::numbers::pi / 180.0), 1e-6));
    }
    SECTION("nothing else: no transform, no event")
    {
        CHECK(all<protocol::transform_update>(frames).empty());
        CHECK(all<protocol::timeline_event>(frames).empty());
        CHECK(all<protocol::vehicle_state_update>(frames).size() == 2);
    }
}

TEST_CASE_METHOD(publisher_fixture, "A scenario's sun replaces the main drive's", "[world][unit]")
{
    // In the east, 30° up
    load(
        control::sun_override{ .azimuth = static_cast<float>(0.5 * std::numbers::pi),
                               .elevation = static_cast<float>(std::numbers::pi / 6.0),
                               .illuminance = 1000.0F });
    scene_publisher publisher = this->publisher();
    const auto tiles = one<protocol::world_tiles>(messages(publisher, state(0)));
    CHECK_THAT(tiles.sun.direction.x(), WithinAbs(std::cos(std::numbers::pi / 6.0), 1e-6));
    CHECK_THAT(tiles.sun.direction.y(), WithinAbs(0.0, 1e-6));
    CHECK_THAT(tiles.sun.direction.z(), WithinAbs(0.5, 1e-6));
}

TEST_CASE_METHOD(publisher_fixture, "A step with no change publishes only vehicle_state", "[world][unit]")
{
    load();
    scene_publisher publisher = this->publisher();
    const std::size_t first = messages(publisher, state(0)).size();
    const std::vector<scene_frame> frames = messages(publisher, state(1));
    CHECK(types(frames) == std::vector{ protocol::message_type::vehicle_state, protocol::message_type::vehicle_state });
    const auto states = all<protocol::vehicle_state_update>(frames);
    CHECK(states[0].entity == vehicle_entity(0));
    CHECK(states[1].entity == vehicle_entity(1));
    CHECK(states[0].step_index == 1);
    CHECK(publisher.next_sequence() == first + 2);

    // A vehicle that jumps says so in its vehicle_state, not in a transform_update
    auto jumped = std::make_shared<composed_state>(*state(2));
    jumped->vehicles[0].state.pose.position.x() += 10.0;
    jumped->vehicles[0].state.discontinuity = true;
    const std::vector<scene_frame> jump = messages(publisher, jumped);
    REQUIRE(jump.size() == 2);
    CHECK(all<protocol::vehicle_state_update>(jump)[0].state.discontinuity);
}

TEST_CASE_METHOD(
    publisher_fixture, "An actor appears with a discontinuity, moves, and is removed after its track", "[world][unit]")
{
    load();
    const std::size_t index = actor_named("car 1");
    const world_actor& car = run_->actors.actors()[index];
    const auto first = static_cast<std::uint64_t>((car.track.front().time_ns + step_ns - 1) / step_ns);
    const auto last = static_cast<std::uint64_t>(car.track.back().time_ns / step_ns);
    REQUIRE(first > 1);
    REQUIRE(last > first + 1);

    scene_publisher publisher = this->publisher();
    std::vector<std::uint64_t> created_at;
    std::vector<std::uint64_t> removed_at;
    for (std::uint64_t k = 0; k <= last + 2; ++k)
    {
        const std::vector<scene_frame> frames = messages(publisher, state(k));
        for (const auto& update : all<protocol::entity_update>(frames))
        {
            for (const protocol::entity_operation& operation : update.operations)
            {
                if (operation.entity == car.entity)
                {
                    const bool created_now = operation.kind == protocol::entity_operation_kind::create;
                    (created_now ? created_at : removed_at).push_back(k);
                }
            }
        }
        const auto transforms = all<protocol::transform_update>(frames);
        if (k < first || k > last)
        {
            for (const auto& update : transforms)
            {
                CHECK(
                    std::ranges::find(update.transforms, car.entity, &protocol::transform_entry::entity) ==
                    update.transforms.end());
            }
            continue;
        }
        CAPTURE(k);
        REQUIRE(transforms.size() == 1);
        CHECK(protocol::validate(transforms[0]).has_value());
        const auto moved = std::ranges::find(transforms[0].transforms, car.entity, &protocol::transform_entry::entity);
        REQUIRE(moved != transforms[0].transforms.end());
        const auto pose = world_asset::pose_at(car.track, static_cast<std::int64_t>(k) * step_ns);
        REQUIRE(pose.has_value());
        CHECK(moved->local_pose.position == pose->translation);
        CHECK_FALSE(moved->extent.has_value());
        CHECK(
            (std::ranges::find(transforms[0].discontinuous, car.entity) != transforms[0].discontinuous.end()) ==
            (k == first));
        if (k == first)
        {
            const auto entries = properties_of(one<protocol::entity_properties>(frames), car.entity);
            CHECK(std::get<std::string>(entries.at("actor.origin").value.value) == "recorded");
        }
    }
    CHECK(created_at == std::vector<std::uint64_t>{ first });
    CHECK(removed_at == std::vector<std::uint64_t>{ last + 1 });
}

TEST_CASE_METHOD(publisher_fixture, "The message order and the id order hold", "[world][unit]")
{
    load();
    scene_publisher publisher = this->publisher();
    std::uint64_t sequence = 0;
    for (std::uint64_t k = 0; k < 300; ++k)
    {
        CAPTURE(k);
        // With an event, so a step has every kind there is
        const std::vector<protocol::timeline_event_entry> events{ { .name = "test" } };
        auto frames = publisher.step_messages(state(k), events);
        REQUIRE(frames.has_value());
        const std::vector<protocol::message_type> order = types(*frames);
        CHECK(std::ranges::is_sorted(order, {}, &protocol::scene_stream_rank));
        for (const scene_frame& frame : *frames)
        {
            const auto header = network::decode_header(frame.frame.span());
            REQUIRE(header.has_value());
            CHECK(header->sequence == sequence++);
        }
        for (const auto& update : all<protocol::entity_update>(*frames))
        {
            CHECK(std::ranges::is_sorted(update.operations, {}, &protocol::entity_operation::entity));
            CHECK(protocol::validate(update).has_value());
        }
        for (const auto& update : all<protocol::transform_update>(*frames))
        {
            CHECK(std::ranges::is_sorted(update.transforms, {}, &protocol::transform_entry::entity));
        }
        for (const auto& update : all<protocol::entity_properties>(*frames))
        {
            CHECK(std::ranges::is_sorted(update.updates, {}, &protocol::property_update::entity));
        }
        const auto geometry = all<protocol::geometry_update>(*frames);
        CHECK(std::ranges::is_sorted(geometry, {}, &protocol::geometry_update::entity));
    }
    CHECK(publisher.next_sequence() == sequence);
}

TEST_CASE_METHOD(publisher_fixture, "Identical runs give identical bytes", "[world][unit]")
{
    std::vector<std::vector<std::byte>> streams;
    for (int round = 0; round < 2; ++round)
    {
        load();
        scene_publisher publisher = this->publisher();
        std::vector<std::byte> bytes;
        for (std::uint64_t k = 0; k < 300; ++k)
        {
            for (const scene_frame& frame : messages(publisher, state(k)))
            {
                bytes.push_back(static_cast<std::byte>(frame.channel));
                bytes.insert(bytes.end(), frame.frame.span().begin(), frame.frame.span().end());
            }
        }
        streams.push_back(std::move(bytes));
    }
    CHECK(streams[0] == streams[1]);
}

TEST_CASE("A line is cut into chunks that join", "[world][unit]")
{
    std::vector<Eigen::Vector3d> points;
    for (int i = 0; i < 10; ++i)
    {
        points.emplace_back(5000.0 + 0.1 * i, i, 100.0);
    }
    CHECK(line_chunks({}, {}).empty());
    CHECK(line_chunks(std::span{ points }.first(1), {}).empty());
    CHECK(line_chunks(points, {}).size() == 1);

    const auto chunks = line_chunks(points, { .line_width = 3.0F }, 4);
    REQUIRE(chunks.size() == 3); // points 0–3, 3–6, 6–9
    for (std::size_t i = 0; i < chunks.size(); ++i)
    {
        CHECK(chunks[i].chunk == i);
        CHECK(chunks[i].topology == protocol::geometry_topology::line_strip);
        CHECK(chunks[i].style.line_width == 3.0F);
        REQUIRE(chunks[i].positions.size() == 4);
        CHECK(chunks[i].origin == points[3 * i]);
        CHECK(chunks[i].positions.front().isZero());
        CHECK((chunks[i].origin + chunks[i].positions.back().cast<double>() - points[3 * i + 3]).norm() < 1e-6);
    }
    // An exact fit leaves no chunk of one point
    CHECK(line_chunks(std::span{ points }.first(7), {}, 4).size() == 2);
}

TEST_CASE_METHOD(publisher_fixture, "Large geometry is split over messages", "[world][unit]")
{
    load();
    // A long route: 10,000 points are three chunks of 4096, 4096 and 1810 vertices
    run_->routes[1].route.points.clear();
    for (int i = 0; i < 10'000; ++i)
    {
        run_->routes[1].route.points.emplace_back(0.5 * i, 0.0, 0.0);
    }
    const protocol::entity_id route = run_->routes[1].entity;
    const auto of_route = [&](scene_publisher publisher)
    {
        std::vector<std::size_t> sizes;
        std::uint32_t next_chunk = 0;
        for (const auto& update : all<protocol::geometry_update>(messages(publisher, state(0))))
        {
            if (update.entity == route)
            {
                CHECK_FALSE(update.clear);
                sizes.push_back(update.chunks.size());
                for (const protocol::geometry_chunk& chunk : update.chunks)
                {
                    CHECK(chunk.chunk == next_chunk++);
                }
            }
        }
        return sizes;
    };
    CHECK(of_route(publisher()) == std::vector<std::size_t>{ 3 });
    CHECK(of_route(publisher(100'000)) == std::vector<std::size_t>{ 2, 1 });
    CHECK(of_route(publisher(1)) == std::vector<std::size_t>{ 1, 1, 1 }); // a chunk larger than that goes alone
}

TEST_CASE("A camera's angles of view", "[world][unit]")
{
    // An off-centre pinhole: both sides of its principal point
    const view_angles pinhole =
        angles_of({ .width = 1000, .height = 500, .fx = 500.0, .fy = 500.0, .cx = 250.0, .cy = 250.0 });
    CHECK_THAT(pinhole.horizontal, WithinAbs(std::atan(0.5) + std::atan(1.5), 1e-6));
    CHECK_THAT(pinhole.vertical, WithinAbs(2.0 * std::atan(0.5), 1e-6));

    // mei with ξ = 0 is a pinhole; with ξ = 1, m = tan(θ / 2)
    const wh::camera_calibration mei{ .model = wh::camera_model::mei,
                                      .width = 1000,
                                      .height = 500,
                                      .fx = 1000.0,
                                      .fy = 1000.0,
                                      .cx = 500.0,
                                      .cy = 250.0 };
    CHECK_THAT(angles_of(mei).horizontal, WithinAbs(2.0 * std::atan(0.5), 1e-6));
    wh::camera_calibration stereographic = mei;
    stereographic.xi = 1.0;
    CHECK_THAT(angles_of(stereographic).horizontal, WithinAbs(4.0 * std::atan(0.5), 1e-6));

    // A fisheye's 180° and more are shown as 170°, and one without a focal length as nothing
    wh::camera_calibration fisheye = stereographic;
    fisheye.fx = 400.0;
    CHECK_THAT(angles_of(fisheye).horizontal, WithinAbs(170.0 / 180.0 * std::numbers::pi, 1e-6));
    CHECK(angles_of({ .width = 10, .height = 10 }).horizontal == 0.0F);
}
