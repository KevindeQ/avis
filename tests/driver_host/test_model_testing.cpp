// The model testing kit (docs/tasks/20-driver-host.md §20.10): the fake World answers as the World does, compared with
// the World's own request handlers on the synthetic test world; the recorders, the scripted samples and the bench.

#include "driver_host/model/registry.h"
#include "driver_host/model/request_error.h"
#include "driver_host/model_conversions.h"
#include "driver_host/model_testing/fake_world.h"
#include "driver_host/model_testing/model_bench.h"
#include "driver_host/model_testing/model_output.h"
#include "driver_host/model_testing/scripted_samples.h"
#include "world/requests_fixture.h"

#include "avis/world_asset/class_table.h"

#include <Eigen/Geometry>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using namespace avis::driver_host;
using namespace avis::driver_host::model_testing;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;
using model::request_error_kind;

namespace
{
    namespace wh = avis::network::protocol::world_host;

    constexpr double pi = std::numbers::pi;

    model::pose pose_at(const double x, const double y, const double heading = 0.0)
    {
        return { .position = { x, y, 0.0 },
                 .orientation = Eigen::Quaterniond{ Eigen::AngleAxisd{ heading, Eigen::Vector3d::UnitZ() } } };
    }

    template<typename Value>
    bool failed_as(const avis::result<Value>& answer, const request_error_kind kind)
    {
        return !answer && is_error(answer.error(), kind);
    }

    std::uint8_t class_of(const std::string_view name)
    {
        const auto* found = avis::world_asset::avis_class_table().find(name);
        REQUIRE(found != nullptr);
        return found->id;
    }

    model::ideal_object object_at(const std::uint64_t track, const double x, const double y)
    {
        return { .track_id = track, .class_id = class_of("car"), .centre = { x, y, 0.75 }, .extent = { 4, 2, 1.5 } };
    }
} // namespace

// ---- The plane

TEST_CASE("the flat world is a level plane", "[driver_host][unit]")
{
    fake_world world = make_flat_world({ .height = 12.5, .half_size = 100.0 });
    std::vector<Eigen::Vector3d> points;
    for (double x = -99.0; x < 100.0; x += 1.37)
    {
        for (double y = -99.0; y < 100.0; y += 7.31)
        {
            points.emplace_back(x, y, 12.6);
        }
    }
    const auto answers = world.ground(points);
    REQUIRE(answers);
    REQUIRE(answers->size() == points.size());
    CHECK(
        std::ranges::all_of(
            *answers,
            [](const std::optional<model::ground_sample>& sample)
            {
                return sample && sample->height == 12.5 && sample->normal == Eigen::Vector3f::UnitZ() &&
                       sample->drivable && sample->class_id == class_of("road");
            }));
    const std::vector<Eigen::Vector3d> outside{ { 0.0, 0.0, 10.4 }, { 0.0, 0.0, 17.6 }, { 2'000.0, 0.0, 12.5 } };
    const auto none = world.ground(outside);
    REQUIRE(none);
    CHECK(std::ranges::none_of(*none, [](const auto& sample) { return sample.has_value(); }));
    points.front().x() = std::numeric_limits<double>::quiet_NaN();
    CHECK(failed_as(world.ground(points), request_error_kind::invalid_request));

    const auto info = world.world_info();
    REQUIRE(info);
    CHECK(info->name == "flat");
    CHECK(info->extent.size() > 9);

    // Ground that isn't for driving
    fake_world meadow = make_flat_world({ .half_size = 20.0, .ground_class = "sidewalk" });
    const auto walk = meadow.ground(std::vector<Eigen::Vector3d>{ { 1.0, 1.0, 0.0 } });
    REQUIRE(walk);
    REQUIRE(walk->front());
    CHECK_FALSE(walk->front()->drivable);
}

TEST_CASE("the flat world hands out tiles", "[driver_host][unit]")
{
    fake_world world = make_flat_world({ .half_size = 100.0 });
    const std::vector<Eigen::Vector3d> line{ { 0.0, 0.0, 0.0 }, { 90.0, 0.0, 0.0 } };
    const auto corridor = world.ground_corridor(line, 6.0f);
    REQUIRE(corridor);
    REQUIRE(corridor->size() >= 2);
    CHECK(corridor->size() < world.description().extent.size());
    CHECK(std::ranges::is_sorted(*corridor, {}, [](const auto& placed) { return placed.handle.tile; }));
    // The corridor's own ground, as a model would hold it
    model_library::ground_cache cache{ world.description() };
    cache.add(*corridor);
    CHECK(cache.ground(Eigen::Vector3d{ 45.0, 2.0, 0.0 }));
    CHECK(failed_as(world.ground_corridor({}, 6.0f), request_error_kind::invalid_request));
    CHECK(failed_as(world.ground_corridor(line, -1.0f), request_error_kind::invalid_request));

    const model::region around = model::circle{ .radius = 10.0f };
    const auto everything = world.world_geometry(around, model::tile_filter::all, 0);
    REQUIRE(everything);
    REQUIRE_FALSE(everything->empty());
    const auto whole = world.tile(everything->front());
    REQUIRE(whole);
    CHECK((*whole)->face_class.size() == 2);
    const auto obstacles = world.world_geometry(around, model::tile_filter::obstacle, 20);
    REQUIRE(obstacles);
    REQUIRE(obstacles->size() == everything->size());
    const auto no_faces = world.tile(obstacles->front());
    REQUIRE(no_faces);
    CHECK((*no_faces)->indices.empty());
    const auto coarse = world.world_geometry(around, model::tile_filter::all, 18);
    REQUIRE(coarse);
    CHECK(coarse->empty());
    CHECK(failed_as(world.world_geometry(around, model::tile_filter::all, 12), request_error_kind::invalid_request));
    CHECK(failed_as(
        world.world_geometry(model::circle{ .radius = -1.0f }, model::tile_filter::all, 0),
        request_error_kind::invalid_request));

    // Only handed-out keys, in this run
    model::tile_handle forged = everything->front();
    forged.key += "x";
    CHECK(failed_as(world.tile(forged), request_error_kind::invalid_request));
    fake_world other = make_flat_world({ .half_size = 100.0 });
    CHECK(failed_as(other.tile(everything->front()), request_error_kind::invalid_request));
}

TEST_CASE("the fake World gives routes", "[driver_host][unit]")
{
    fake_world world = make_flat_world({ .half_size = 20.0 });
    const auto assigned = world.route(std::nullopt, true);
    REQUIRE(assigned);
    CHECK(assigned->name == "recorded_drive");
    CHECK(assigned->length == 150.0);
    CHECK(assigned->points.front() == Eigen::Vector3d::Zero());
    CHECK((assigned->points.back() - Eigen::Vector3d{ 150.0, 0.0, 0.0 }).norm() < 1e-9);
    CHECK(assigned->speed_hints.size() == assigned->points.size());
    REQUIRE(assigned->poses.size() > 1'000);
    CHECK_THAT(assigned->poses[100].pose.position.x(), WithinAbs(8.0, 1e-9)); // 1 s
    CHECK(assigned->poses[100].time_ns == 1'000'000'000);
    const auto plain = world.route("recorded_drive", false);
    REQUIRE(plain);
    CHECK(plain->poses.empty());
    CHECK(failed_as(world.route("nowhere", false), request_error_kind::not_found));

    world.add_route(straight_route("turned", pose_at(1.0, 2.0, 0.5 * pi), 10.0, 5.0));
    const auto turned = world.route("turned", true);
    REQUIRE(turned);
    CHECK((turned->points.back() - Eigen::Vector3d{ 1.0, 12.0, 0.0 }).norm() < 1e-9);
    world.assign_route(std::nullopt);
    CHECK(failed_as(world.route(std::nullopt, false), request_error_kind::not_found));

    const model::vehicle_state start = start_of(*world.find_route("recorded_drive"));
    CHECK(start.pose == pose_at(0.0, 0.0));
    CHECK_THAT(start.speed, WithinAbs(8.0, 1e-9));
}

// ---- Objects and refusals

TEST_CASE("the fake World's objects are scripted", "[driver_host][unit]")
{
    fake_world world = make_flat_world({ .half_size = 20.0 });
    scripted_object moving{ .object = object_at(7, 20.0, 0.0) };
    moving.object.velocity = { 2.0f, 0.0f, 0.0f };
    moving.object.acceleration = { 1.0f, 0.0f, 0.0f };
    moving.object.yaw = 0.25f;
    world.add_object(moving);
    scripted_object later{ .object = object_at(3, 0.0, 100.0), .from_ns = 1'000'000'000, .until_ns = 3'000'000'000 };
    later.object.class_id = class_of("person");
    world.add_object(later);

    CHECK(failed_as(world.ideal_objects({}), request_error_kind::failed)); // no state yet
    world.begin_phase(1);
    world.set_state(0, 0, pose_at(10.0, 0.0, 0.5 * pi));
    auto answer = world.ideal_objects({});
    REQUIRE(answer);
    CHECK(answer->step_index == 0);
    CHECK_FALSE(answer->effective_range);
    REQUIRE(answer->objects.size() == 1);
    // In the vehicle frame: 10 m east of a vehicle that looks north is on its right
    CHECK((answer->objects[0].centre - Eigen::Vector3d{ 0.0, -10.0, 0.75 }).norm() < 1e-9);
    CHECK((answer->objects[0].velocity - Eigen::Vector3f{ 0.0f, -2.0f, 0.0f }).norm() < 1e-6f);
    CHECK_THAT(answer->objects[0].yaw, WithinAbs(0.25 - 0.5 * pi, 1e-6));
    CHECK(answer->objects[0].confidence == 1.0f);

    world.set_state(100, 2'000'000'000, pose_at(10.0, 0.0, 0.5 * pi));
    answer = world.ideal_objects({ .frame = model::object_frame::run });
    REQUIRE(answer);
    CHECK(answer->time_ns == 2'000'000'000);
    REQUIRE(answer->objects.size() == 2); // by track
    CHECK(answer->objects[0].track_id == 3);
    CHECK((answer->objects[1].centre - Eigen::Vector3d{ 26.0, 0.0, 0.75 }).norm() < 1e-9);
    CHECK((answer->objects[1].velocity - Eigen::Vector3f{ 4.0f, 0.0f, 0.0f }).norm() < 1e-6f);

    answer = world.ideal_objects({ .classes = { class_of("person") } });
    REQUIRE(answer);
    REQUIRE(answer->objects.size() == 1);
    CHECK(answer->objects[0].track_id == 3);
    answer = world.ideal_objects({ .range = 50.0f, .noise = model::object_noise{ .dropout_probability = 0.25f } });
    REQUIRE(answer);
    CHECK(answer->effective_range == 50.0f);
    REQUIRE(answer->objects.size() == 1);
    CHECK(answer->objects[0].track_id == 7);
    CHECK(answer->objects[0].confidence == 0.75f);
    answer = world.ideal_objects({ .origin = pose_at(0.0, 100.0), .range = 5.0f });
    REQUIRE(answer);
    REQUIRE(answer->objects.size() == 1);
    CHECK(answer->objects[0].track_id == 3);

    for (const model::ideal_objects_request& wrong :
         { model::ideal_objects_request{ .range = -1.0f },
           model::ideal_objects_request{ .min_visible = 1.5f },
           model::ideal_objects_request{ .noise = model::object_noise{ .dropout_probability = 2.0f } } })
    {
        CHECK(failed_as(world.ideal_objects(wrong), request_error_kind::invalid_request));
    }
    world.set_state(200, 4'000'000'000, pose_at(0.0, 0.0));
    answer = world.ideal_objects({});
    REQUIRE(answer);
    CHECK(answer->objects.size() == 1);
}

TEST_CASE("the fake World refuses what's switched off, and counts the requests", "[driver_host][unit]")
{
    fake_world world = make_flat_world({ .half_size = 20.0 });
    const model::region around = model::circle{ .radius = 10.0f };
    world.set_state(0, 0, {});
    world.set_privileged({ .world_geometry = false });
    CHECK(failed_as(world.world_geometry(around, model::tile_filter::all, 0), request_error_kind::refused));
    CHECK(world.ideal_objects({}));
    world.set_privileged({ .ideal_objects = false });
    CHECK(world.world_geometry(around, model::tile_filter::all, 0));
    CHECK(failed_as(world.ideal_objects({}), request_error_kind::refused));

    // Before the registration nothing is known of the switches
    world.set_registered(false);
    CHECK(failed_as(world.world_geometry(around, model::tile_filter::all, 0), request_error_kind::invalid_request));
    CHECK(failed_as(world.ideal_objects({}), request_error_kind::invalid_request));
    CHECK(world.ground(std::vector<Eigen::Vector3d>{ {} }));

    world.begin_phase(1);
    (void)world.world_info();
    world.begin_phase(1); // observe goes on
    (void)world.route("nowhere", false);
    const std::vector<request_record>& requests = world.requests();
    REQUIRE(requests.size() == 9);
    CHECK(requests[0] == request_record{ .step = 0, .index = 0, .name = "world_geometry", .answered = false });
    CHECK(requests[6] == request_record{ .step = 0, .index = 6, .name = "ground" });
    CHECK(requests[7] == request_record{ .step = 1, .index = 0, .name = "world_info" });
    CHECK(requests[8] == request_record{ .step = 1, .index = 1, .name = "route", .answered = false });
}

// ---- Against the World

TEST_CASE_METHOD(
    avis::tests::requests_fixture,
    "the fake synthetic World answers like the World's request handlers",
    "[driver_host][world][unit]")
{
    start();
    fake_world fake = make_synthetic_world();
    const Eigen::Vector3d spawn = executor_->summary()->hosts[0].initial_state.pose.position;
    const wh::request_prefix prefix{ .host_id = "host-a" };

    // world_info, but for the provenance
    const auto real_info = from_protocol(ask<wh::world_info_reply>("world_info", wh::world_info_request{ prefix }));
    REQUIRE(real_info);
    const auto info = fake.world_info();
    REQUIRE(info);
    CHECK(info->name == real_info->name);
    CHECK(info->run_frame == real_info->run_frame);
    CHECK(info->anchor_level == real_info->anchor_level);
    CHECK(info->tile_level == real_info->tile_level);
    CHECK(info->coarsest_lod_level == real_info->coarsest_lod_level);
    CHECK(info->extent == real_info->extent);
    CHECK(info->h_up == real_info->h_up);
    CHECK(info->h_down == real_info->h_down);
    CHECK(
        std::ranges::equal(
            info->classes,
            real_info->classes,
            [](const model::world_class& a, const model::world_class& b)
            {
                return a.id == b.id && a.name == b.name && a.ground == b.ground && a.drivable == b.drivable &&
                       a.slope_limit == b.slope_limit;
            }));
    CHECK(
        std::ranges::equal(
            info->materials,
            real_info->materials,
            [](const model::world_material& a, const model::world_material& b)
            {
                return a.class_id == b.class_id && a.friction == b.friction &&
                       a.rolling_resistance == b.rolling_resistance;
            }));
    CHECK(
        std::ranges::equal(
            info->accuracies,
            real_info->accuracies,
            [](const model::tile_accuracy& a, const model::tile_accuracy& b)
            { return a.tile == b.tile && a.horizontal == b.horizontal && a.vertical == b.vertical; }));

    // ground, along the spawn's surroundings
    std::vector<Eigen::Vector3d> points;
    for (double x = -30.013; x < 30.0; x += 0.83)
    {
        for (double y = -30.017; y < 30.0; y += 0.97)
        {
            points.emplace_back(spawn + Eigen::Vector3d{ x, y, 0.3 });
        }
    }
    const auto real_ground =
        ask<wh::ground_reply>("ground", wh::ground_request{ .prefix = prefix, .query = wh::ground_points{ points } });
    const auto ground = fake.ground(points);
    REQUIRE(ground);
    REQUIRE(real_ground.samples.size() == points.size());
    std::size_t grounded = 0;
    std::size_t different = 0;
    for (std::size_t i = 0; i < points.size(); ++i)
    {
        const auto expected = from_protocol(real_ground.samples[i]);
        const auto& found = (*ground)[i];
        grounded += expected ? 1 : 0;
        different +=
            found.has_value() == expected.has_value() &&
                    (!found || (std::abs(found->height - expected->height) < 2e-3 &&
                                found->class_id == expected->class_id && found->drivable == expected->drivable)) ?
                0 :
                1;
    }
    CHECK(grounded > 1'000);
    CHECK(different == 0);

    // The tiles of corridors and regions
    const auto same_handles =
        [](const std::vector<model::tile_handle>& handles, const std::vector<model::tile_handle>& expected)
    {
        return std::ranges::equal(
            handles,
            expected,
            [](const model::tile_handle& a, const model::tile_handle& b)
            {
                return a.tile == b.tile && a.anchor == b.anchor && a.hash == b.hash && a.origin == b.origin &&
                       a.bounds_min == b.bounds_min && a.bounds_max == b.bounds_max &&
                       a.anchor_to_run.translation == b.anchor_to_run.translation &&
                       a.anchor_to_run.rotation.angularDistance(b.anchor_to_run.rotation) < 1e-12;
            });
    };
    const std::vector<Eigen::Vector3d> line{ spawn, spawn + Eigen::Vector3d{ 15.0, 10.0, 0.0 } };
    const auto real_corridor = ask<wh::ground_reply>(
        "ground",
        wh::ground_request{ .prefix = prefix,
                            .query = wh::ground_corridor{ .corridor = { .polyline = line, .width = 4.0f } } });
    const auto expected_corridor = from_protocol(real_corridor.tiles, real_corridor.anchors);
    REQUIRE(expected_corridor);
    const auto corridor = fake.ground_corridor(line, 4.0f);
    REQUIRE(corridor);
    std::vector<model::tile_handle> corridor_handles;
    for (const model::placed_tile& placed : *corridor)
    {
        corridor_handles.push_back(placed.handle);
    }
    CHECK_FALSE(corridor_handles.empty());
    CHECK(same_handles(corridor_handles, *expected_corridor));

    std::size_t handed_out = 0;
    for (const float radius : { 0.0f, 5.0f, 12.0f, 25.0f, 300.0f })
    {
        for (const std::uint8_t lod : { std::uint8_t{ 0 }, std::uint8_t{ 18 }, std::uint8_t{ 20 } })
        {
            for (const model::tile_filter filter : { model::tile_filter::all, model::tile_filter::obstacle })
            {
                CAPTURE(radius, lod);
                const model::region region =
                    model::circle{ .centre = spawn + Eigen::Vector3d{ 8.0, 3.0, 0.0 }, .radius = radius };
                const auto real = ask<wh::world_geometry_reply>(
                    "world_geometry",
                    wh::world_geometry_request{
                        .prefix = prefix, .region = to_protocol(region), .filter = to_protocol(filter), .lod = lod });
                const auto expected = from_protocol(real.tiles, real.anchors);
                REQUIRE(expected);
                const auto handles = fake.world_geometry(region, filter, lod);
                REQUIRE(handles);
                CHECK(same_handles(*handles, *expected));
                handed_out += handles->size();
                for (std::size_t i = 0; i < handles->size(); ++i)
                {
                    const auto mesh = fake.tile((*handles)[i]);
                    REQUIRE(mesh);
                    const auto frame = ask("tile", (*expected)[i].key);
                    REQUIRE(frame);
                    auto payload = avis::network::decode_message<wh::tile_payload>(frame->span());
                    REQUIRE(payload);
                    const auto real_mesh = from_protocol(std::move(payload->second));
                    REQUIRE(real_mesh);
                    CHECK((*mesh)->positions == real_mesh->positions);
                    CHECK((*mesh)->indices == real_mesh->indices);
                    CHECK((*mesh)->face_class == real_mesh->face_class);
                }
            }
        }
    }
    CHECK(handed_out > 10);

    // The recorded drive
    const auto real_route = from_protocol(
        ask<wh::route_reply>("route", wh::route_request{ .prefix = prefix, .name = "recorded_drive", .timed = true }));
    REQUIRE(real_route);
    const auto route = fake.route("recorded_drive", true);
    REQUIRE(route);
    CHECK(route->points == real_route->points);
    CHECK(route->speed_hints == real_route->speed_hints);
    CHECK(route->length == real_route->length);
    CHECK(
        std::ranges::equal(
            route->poses,
            real_route->poses,
            [](const model::timed_pose& a, const model::timed_pose& b)
            { return a.time_ns == b.time_ns && a.pose == b.pose; }));
}

// ---- Output

TEST_CASE("the recorders keep what a model writes", "[driver_host][unit]")
{
    model_output output{ std::vector<std::string>{ "on" } };
    model::belief_writer& belief = output.belief;
    const model::entity_id car = belief.create({ .name = "car", .display = { .shape = model::display_shape::box } });
    const model::entity_id wheel = belief.create({ .name = "wheel", .parent = car });
    const model::entity_id mesh = belief.create({ .name = "mesh", .category = model::entity_category::geometry });
    output.start_step(0); // the load's belongs to it
    belief.set_pose(car, pose_at(1.0, 2.0));
    belief.set_extent(car, { 4.0f, 2.0f, 1.5f });
    belief.set_property(car, "kind", std::string{ "van" });
    belief.set_property(belief.vehicle(), "mode", std::int64_t{ 3 }, "1");
    belief.set_geometry(
        mesh, 4, { .topology = model::geometry_topology::points, .positions = { Eigen::Vector3f::Zero() } });
    model::debug_draw& debug = output.belief;
    CHECK(debug.enabled("on"));
    CHECK_FALSE(debug.enabled("off"));
    debug.line("on", Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitX());
    debug.text("on", Eigen::Vector3d::UnitY(), "here");
    debug.line("off", Eigen::Vector3d::Zero(), Eigen::Vector3d::UnitX());
    output.signals.signal("a.b", 1.0, "m");
    output.signals.signal("a.b", 2.0, "m");
    output.events.event("braked", "for a car");
    const auto frames = output.finish_step(0);
    REQUIRE(frames);
    CHECK(frames->size() >= 4);

    const recorded_entity* found = output.belief.find("car");
    REQUIRE(found != nullptr);
    CHECK(found->description.local_pose == pose_at(1.0, 2.0));
    CHECK(found->description.display.extent == Eigen::Vector3f{ 4.0f, 2.0f, 1.5f });
    CHECK(found->properties.at("kind").value == model::property_value{ std::string{ "van" } });
    CHECK(output.belief.vehicle_properties().at("mode").value == model::property_value{ std::int64_t{ 3 } });
    CHECK(output.belief.entities().at(mesh).chunks.at(4).positions.size() == 1);
    REQUIRE(output.belief.drawings().size() == 2);
    CHECK(output.belief.drawings("on")[1].text == "here");
    REQUIRE(output.signals.last("a.b") != nullptr);
    CHECK(output.signals.last("a.b")->value == 2.0);
    CHECK(output.signals.signals().size() == 2);
    CHECK(output.signals.last("a") == nullptr);
    CHECK(output.events.events() == std::vector{ recorded_event{ .name = "braked", .message = "for a car" } });

    // The subtree goes, and the drawing is the step's
    output.start_step(1);
    belief.remove(car);
    belief.clear_geometry(mesh);
    CHECK(output.belief.entities().size() == 1);
    CHECK_FALSE(output.belief.entities().contains(wheel));
    CHECK(output.belief.entities().at(mesh).chunks.empty());
    CHECK(output.belief.drawings().empty());
    output.events.event("stopped", "");
    CHECK(output.events.events().back().step == 1);
    REQUIRE(output.finish_step(1));

    // Mistakes are the host's
    output.start_step(2);
    belief.set_pose(car, {});
    const auto mistaken = output.finish_step(2);
    REQUIRE_FALSE(mistaken);
    CHECK_THAT(mistaken.error().message, ContainsSubstring("set_pose"));
}

// ---- Samples

TEST_CASE("scripted samples come when they're due", "[driver_host][unit]")
{
    scripted_samples samples;
    samples.add(plane_lidar("roof", 2.0f, 5, 2, 8));
    samples.add(exact_gnss_imu("imu"));
    scripted_sensor fixed = plane_lidar("mast");
    fixed.info.binding = model::pose_binding::world;
    fixed.info.mount = pose_at(50.0, 0.0);
    fixed.capture = [](std::uint64_t, const model::vehicle_state&)
    { return scripted_sample{ .status = model::sample_status::no_data, .status_message = "dark" }; };
    samples.add(std::move(fixed));
    REQUIRE(samples.infos().size() == 3);

    model::vehicle_state vehicle{ .time_ns = 100, .pose = pose_at(10.0, 0.0, 0.5 * pi) };
    vehicle.linear_velocity = { 3.0, 0.0, 0.0 };
    auto views = samples.capture(0, vehicle);
    REQUIRE(views.size() == 3);
    CHECK(views[0].name == "roof");
    CHECK(views[0].capture_time_ns == 100);
    CHECK((views[0].sensor_pose.position - Eigen::Vector3d{ 10.0, 1.0, 2.0 }).norm() < 1e-9);
    REQUIRE(views[0].lidar() != nullptr);
    CHECK(views[0].lidar()->size() == 16);
    CHECK(views[0].lidar()->ring[15] == 1);
    CHECK(
        std::ranges::all_of(
            views[0].lidar()->positions,
            [&](const Eigen::Vector3f& point)
            {
                return std::abs(
                           (views[0].sensor_pose.position + views[0].sensor_pose.orientation * point.cast<double>())
                               .z()) < 1e-6; // on the plane
            }));
    REQUIRE(views[1].gnss_imu() != nullptr);
    CHECK_THAT(views[1].gnss_imu()->heading, WithinAbs(0.0, 1e-9)); // north
    CHECK((views[1].gnss_imu()->velocity - Eigen::Vector3d{ 0.0, 3.0, 0.0 }).norm() < 1e-9);
    CHECK((views[1].gnss_imu()->specific_force - Eigen::Vector3d{ 0.0, 0.0, 9.80665 }).norm() < 1e-9);
    CHECK(views[2].status == model::sample_status::no_data);
    CHECK(views[2].status_message == "dark");
    CHECK(views[2].sensor_pose == pose_at(50.0, 0.0));
    CHECK(views[2].lidar() == nullptr);

    views = samples.capture(1, vehicle);
    REQUIRE(views.size() == 2);
    CHECK(views[0].name == "imu");
}

// ---- The bench

namespace
{
    // Writes down what it's called with, and stands still
    class listening_model final : public model::driving_model
    {
    public:
        explicit listening_model(model::context& context) : context_{ context }
        {
            CHECK(context.sensors().empty());
            CHECK(failed_as(context.privileged().ideal_objects({}), request_error_kind::invalid_request));
        }

        avis::result<void> reset(const model::vehicle_state& initial) override
        {
            state_ = initial;
            return {};
        }

        avis::result<model::vehicle_state> advance(const model::advance_input& input) override
        {
            advanced.push_back(input);
            const auto objects = context_.privileged().ideal_objects({});
            seen_in_advance.push_back(objects ? static_cast<int>(objects->step_index) : -1);
            state_.time_ns = input.time_ns;
            return state_;
        }

        avis::result<void> observe(const model::observation& input) override
        {
            CHECK(context_.privileged().ideal_objects({})->step_index == input.step_index);
            CHECK(input.samples.size() == context_.sensors().size());
            contacts += input.contacts.size();
            off_road += input.on_drivable ? 0 : 1;
            return {};
        }

        std::vector<model::advance_input> advanced;
        std::vector<int> seen_in_advance;
        std::size_t contacts = 0;
        int off_road = 0;

    private:
        model::context& context_;
        model::vehicle_state state_;
    };

    constexpr model::model_info listening{
        .name = "test_listening",
        .version = "1",
        .description = "Listens",
        .parameters_schema = "avis_parameters: 1\nfields:\n  gain: { type: number, default: 1.0, maximum: 2.0 }\n",
        .create = [](model::context& context,
                     const model::parameter_node& parameters) -> std::unique_ptr<model::driving_model>
        {
            CHECK(parameters.number("gain") == 1.5);
            return std::make_unique<listening_model>(context);
        },
    };
} // namespace

TEST_CASE("the bench runs a model as the host does", "[driver_host][unit]")
{
    fake_world world = make_flat_world({ .half_size = 20.0 });
    scripted_samples samples;
    samples.add(exact_gnss_imu("imu"));
    bench_options options{ .timestep_ns = 50'000'000, .parameters = "gain: 1.5" };
    options.initial.pose = pose_at(3.0, 4.0);
    options.contacts = [](const std::uint64_t step) { return std::vector<model::contact>(step); };
    options.on_drivable = [](const std::uint64_t step) { return step != 1; };
    model_bench bench{ listening, world, options, samples };
    REQUIRE(bench.load());
    for (int k = 0; k < 3; ++k)
    {
        const auto step = bench.step();
        REQUIRE(step);
        CHECK(step->state.pose == pose_at(3.0, 4.0));
    }
    auto& model = dynamic_cast<listening_model&>(bench.instance());
    REQUIRE(model.advanced.size() == 3);
    CHECK(model.advanced[0].delta_time_ns == 0);
    CHECK(model.advanced[2].step_index == 2);
    CHECK(model.advanced[2].time_ns == 100'000'000);
    CHECK(model.advanced[2].delta_time_ns == 50'000'000);
    CHECK(model.seen_in_advance == std::vector{ -1, 0, 1 }); // the state before
    CHECK(model.contacts == 3);
    CHECK(model.off_road == 1);

    model_bench invalid{ listening, world, { .parameters = "gain: 3" } };
    const auto refused = invalid.load();
    REQUIRE_FALSE(refused);
    CHECK_THAT(refused.error().message, ContainsSubstring("host.model.parameters.gain"));
}
