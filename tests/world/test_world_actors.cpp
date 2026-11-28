// The run's actors, routes, visibility groups and run length (docs/tasks/19-world.md §19.7, docs/design/05-world.md
// §6, 04a §7, 04 §2.3): an actor at a sample time is exactly at the sample, halfway between two it's interpolated
// (position lerp, orientation slerp), and it's absent before its first sample and after its last; stationary actors
// stay; `stationary: remove` removes them and `recorded: false` the recorded ones; the setup's added actors stand on
// the ground; the window shifts the tracks so t = 0 is its start; the route service answers with the run's routes and
// the recorded timing from the window's start; groups see themselves and every group, not each other; step_count for
// `duration: recorded` matches the window, whose last step ends with end_of_data.

#include "helpers/runtime_fixture.h"
#include "world/actors.h"
#include "world/geometry/ground_rule.h"
#include "world/routes.h"
#include "world/run_loader.h"
#include "world/visibility.h"
#include "world/world_store.h"

#include "avis/runtime.h"
#include "avis/world_asset/actors.h"
#include "avis/world_asset/routes.h"
#include "avis/world_asset/world_asset_pack.h"

#include <Eigen/Geometry>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;
using Catch::Matchers::ContainsSubstring;

namespace
{
    namespace protocol = network::protocol;
    namespace control = network::protocol::world;
    namespace wh = network::protocol::world_host;

    constexpr std::int64_t second = 1'000'000'000;
    constexpr std::int64_t step_20ms = 20'000'000;

    std::filesystem::path synthetic_directory()
    {
        return std::filesystem::path{ AVIS_TEST_WORLDS_DIRECTORY } / "synthetic";
    }

    world_asset::world_asset_pack synthetic_pack()
    {
        auto pack = world_asset::world_asset_pack::open(synthetic_directory());
        REQUIRE(pack.has_value());
        return std::move(*pack);
    }

    world_asset::actor_set synthetic_actors()
    {
        auto actors = synthetic_pack().read_actors();
        REQUIRE(actors.has_value());
        return std::move(*actors);
    }

    geo::run_frame synthetic_frame()
    {
        const world_asset::world_asset_pack pack = synthetic_pack();
        auto frame = geo::make_run_frame(pack.manifest().cell_versions.front().anchor, pack.manifest().datum);
        REQUIRE(frame.has_value());
        return *frame;
    }

    world_asset::class_id class_of(const std::string_view name)
    {
        const world_asset::class_info* info = world_asset::avis_class_table().find(name);
        REQUIRE(info != nullptr);
        return info->id;
    }

    Eigen::Quaterniond yaw(const double radians)
    {
        return Eigen::Quaterniond{ Eigen::AngleAxisd{ radians, Eigen::Vector3d::UnitZ() } };
    }

    // A world of two recorded actors and a stationary one, in the frame's anchor cell, on a recording clock starting
    // at 100 s: a car from 101 s to 103 s turning a quarter, a person at 102 s only
    world_asset::actor_set hand_made_actors(const geo::cell_id anchor)
    {
        world_asset::actor_set set;
        world_asset::recorded_actor car;
        car.track_id = 4;
        car.actor_class = class_of("car");
        car.extent = { 4.4F, 1.8F, 1.5F };
        car.anchor = anchor;
        car.height_offset_m = 0.02F;
        car.track = { { .time_ns = 101 * second, .pose = { .translation = { 0.0, 0.0, 1.0 }, .rotation = yaw(0.0) } },
                      { .time_ns = 102 * second, .pose = { .translation = { 10.0, 2.0, 1.0 }, .rotation = yaw(0.5) } },
                      { .time_ns = 103 * second,
                        .pose = { .translation = { 20.0, 4.0, 1.2 }, .rotation = yaw(1.5707963267948966) } } };
        world_asset::recorded_actor person;
        person.track_id = 9;
        person.actor_class = class_of("person");
        person.extent = { 0.6F, 0.6F, 1.8F };
        person.anchor = anchor;
        person.track = { { .time_ns = 102 * second, .pose = { .translation = { 5.0, 5.0, 0.9 } } } };
        world_asset::stationary_actor parked;
        parked.track_id = 2;
        parked.actor_class = class_of("car");
        parked.extent = { 4.0F, 1.7F, 1.4F };
        parked.anchor = anchor;
        parked.height_offset_m = 0.2F;
        parked.height_offset_large = true;
        parked.pose = { .translation = { -5.0, 3.0, 0.7 }, .rotation = yaw(3.0) };
        set.recorded = { car, person };
        set.stationary = { parked };
        return set;
    }

    void check_pose(const geo::rigid_transform& actual, const geo::rigid_transform& expected, const double tolerance)
    {
        CHECK((actual.translation - expected.translation).norm() <= tolerance);
        CHECK(actual.rotation.angularDistance(expected.rotation) <= tolerance);
    }

    const actor_state* state_of(const std::vector<actor_state>& states, const protocol::entity_id entity)
    {
        const auto found = std::ranges::find(states, entity, &actor_state::entity);
        return found != states.end() ? &*found : nullptr;
    }

    std::uint64_t local_of(const protocol::entity_id id)
    {
        return id & protocol::entity_local_mask;
    }

    // ---- Loads on the synthetic world, without the executor

    std::string setup_text(
        const std::string_view window = "{ start: 1s, end: 6s }",
        const std::string_view actors = "{ recorded: true, stationary: keep }")
    {
        return std::format(
            R"(avis_world_setup: 1
name: "Synthetic"
world: {{ id: synthetic }}
window: {}
actors: {}
routes:
  - {{ name: recorded_drive }}
  - {{ name: drawn, points: [[172, -176.8], [195, -176.8]], speed_hints: [5, 7] }}
spawns:
  - {{ name: start, on_route: recorded_drive, at: 0m }}
)",
            window,
            actors);
    }

    control::load_host host(std::string id, const std::uint8_t index, std::string group = "shared")
    {
        return { .host_id = std::move(id),
                 .host_index = index,
                 .spawn = "start",
                 .route = "recorded_drive",
                 .visibility_group = std::move(group) };
    }

    class actors_fixture
    {
    protected:
        actors_fixture() : runtime_{ configuration() }
        {
            auto store = world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
            REQUIRE(store.has_value());
            store_ = std::move(*store);
            worlds_ = { { .world_id = "synthetic", .directory = synthetic_directory() } };
        }

        ~actors_fixture()
        {
            store_.reset();
        }

        load_outcome load(
            std::string setup,
            std::vector<control::load_host> hosts = { host("ego", 0) },
            std::optional<std::int64_t> duration_ns = std::nullopt)
        {
            return load_run(
                { .scenario_name = "test",
                  .world_setup = std::move(setup),
                  .timestep_ns = step_20ms,
                  .random_seed = 7,
                  .duration_ns = duration_ns,
                  .hosts = std::move(hosts) },
                { .worlds = worlds_, .gpu_supported = true },
                *store_,
                *store_);
        }

        loaded_run load_ok(std::string setup, std::vector<control::load_host> hosts = { host("ego", 0) })
        {
            load_outcome outcome = load(std::move(setup), std::move(hosts));
            INFO(outcome.reply.message);
            REQUIRE(outcome.reply.status == control::load_status::ok);
            REQUIRE(outcome.run.has_value());
            return std::move(*outcome.run);
        }

        double ground_height_at(const Eigen::Vector3d& point)
        {
            auto sample = geometry::ground_rule{ *store_ }.answer(point);
            REQUIRE(sample.has_value());
            REQUIRE_FALSE(sample->no_ground);
            return sample->height;
        }

        static runtime_configuration configuration()
        {
            runtime_configuration configuration = avis::tests::small_runtime_configuration();
            configuration.application_threads = 3; // the store's two loaders and one to spare
            return configuration;
        }

        avis::runtime runtime_;
        std::vector<world_location> worlds_;
        std::unique_ptr<world_store> store_;
    };
} // namespace

TEST_CASE("Recorded actors follow their tracks from their first sample to their last", "[world][unit]")
{
    const geo::run_frame frame = synthetic_frame();
    const world_asset::actor_set world = hand_made_actors(frame.anchor);
    // The window starts at 100.5 s on the recording's clock
    const actor_track_player player{
        &world, {}, frame, { .window_start_ns = 100 * second + second / 2, .first_entity_local = 300 }
    };

    // Entities: the group, then the recorded actors by track id, then the stationary one
    CHECK(local_of(player.group_entity()) == 300);
    REQUIRE(player.actors().size() == 3);
    CHECK(local_of(player.actors()[0].entity) == 301);
    CHECK(player.actors()[0].track_id == 4);
    CHECK(player.actors()[0].name == "car 4");
    CHECK(player.actors()[0].class_name == "car");
    CHECK(player.actors()[1].track_id == 9);
    CHECK(player.actors()[1].class_name == "person");
    CHECK(player.actors()[2].origin == actor_origin::stationary);
    CHECK(player.actors()[2].height_offset_large);
    CHECK(player.next_entity_local() == 304);

    const world_asset::recorded_actor& car = world.recorded[0];
    const protocol::entity_id car_entity = player.actors()[0].entity;
    const protocol::entity_id person_entity = player.actors()[1].entity;
    const protocol::entity_id parked_entity = player.actors()[2].entity;

    // Before the car's first sample (101 s = 0.5 s into the run): only the stationary actor
    {
        const std::vector<actor_state> states = player.at(0);
        REQUIRE(states.size() == 1);
        CHECK(states[0].entity == parked_entity);
        check_pose(states[0].pose, world.stationary[0].pose, 1e-12);
    }

    // At a sample's time: exactly the sample
    {
        const std::vector<actor_state> states = player.at(second / 2);
        const actor_state* at_first = state_of(states, car_entity);
        REQUIRE(at_first != nullptr);
        check_pose(at_first->pose, car.track[0].pose, 1e-12);
        CHECK(state_of(states, person_entity) == nullptr);

        const std::vector<actor_state> later = player.at(second / 2 + second);
        const actor_state* at_second = state_of(later, car_entity);
        REQUIRE(at_second != nullptr);
        check_pose(at_second->pose, car.track[1].pose, 1e-12);
        // The person has one sample: present at that instant only
        const actor_state* person = state_of(later, person_entity);
        REQUIRE(person != nullptr);
        check_pose(person->pose, world.recorded[1].track[0].pose, 1e-12);
        CHECK_FALSE(player.present(1, second / 2 + second - 1));
        CHECK_FALSE(player.present(1, second / 2 + second + 1));
    }

    // Halfway between two samples: the position halfway, the orientation by slerp
    {
        const std::vector<actor_state> states = player.at(second / 2 + second + second / 2);
        const actor_state* halfway = state_of(states, car_entity);
        REQUIRE(halfway != nullptr);
        check_pose(
            halfway->pose,
            { .translation = { 15.0, 3.0, 1.1 },
              .rotation = car.track[1].pose.rotation.slerp(0.5, car.track[2].pose.rotation) },
            1e-9);
        CHECK(
            halfway->pose.rotation.angularDistance(yaw((0.5 + 1.5707963267948966) / 2.0)) ==
            Catch::Approx(0.0).margin(1e-9));
    }

    // At the last sample, then absent after it; never snapped to anything (the z stays the track's)
    {
        const std::vector<actor_state> at_last = player.at(second / 2 + 2 * second);
        const actor_state* last = state_of(at_last, car_entity);
        REQUIRE(last != nullptr);
        CHECK(last->pose.translation.z() == 1.2);
        CHECK(state_of(player.at(second / 2 + 2 * second + 1), car_entity) == nullptr);
        CHECK(player.at(1000 * second).size() == 1);
    }

    // The recorded span on the run's clock
    const auto span = player.recorded_span();
    REQUIRE(span.has_value());
    CHECK(span->first == second / 2);
    CHECK(span->second == second / 2 + 2 * second);

    // The scene-tree entries: the group at the root, a pickable box under it at the actor's pose
    const protocol::entity_operation group = actors_group_operation(player);
    CHECK(group.entity == player.group_entity());
    CHECK(group.parent == protocol::no_entity);
    CHECK(group.name == "actors");
    CHECK(group.category == protocol::entity_category::group);
    const protocol::entity_operation box = actor_operation(player, player.actors()[0], car.track[0].pose);
    CHECK(box.parent == player.group_entity());
    CHECK(box.category == protocol::entity_category::actor);
    CHECK(box.display.shape == protocol::display_shape::box);
    CHECK(box.display.extent == Eigen::Vector3f{ 4.4F, 1.8F, 1.5F });
    CHECK(box.local_pose.position == car.track[0].pose.translation);
}

TEST_CASE("The setup keeps or removes the world's actors and adds its own", "[world][unit]")
{
    const geo::run_frame frame = synthetic_frame();
    const world_asset::actor_set world = hand_made_actors(frame.anchor);
    const placed_actor cone{ .actor_class = class_of("car"),
                             .extent = { 1.0F, 1.0F, 1.0F },
                             .pose = { .translation = { 1.0, 2.0, 0.5 } } };

    SECTION("stationary: remove")
    {
        const actor_track_player player{ &world, {}, frame, { .stationary = false, .first_entity_local = 300 } };
        REQUIRE(player.actors().size() == 2);
        CHECK(
            std::ranges::none_of(
                player.actors(), [](const world_actor& a) { return a.origin == actor_origin::stationary; }));
        CHECK(player.at(0).empty());
    }
    SECTION("recorded: false")
    {
        const actor_track_player player{ &world, {}, frame, { .recorded = false, .first_entity_local = 300 } };
        REQUIRE(player.actors().size() == 1);
        CHECK(player.actors()[0].origin == actor_origin::stationary);
        CHECK_FALSE(player.recorded_span().has_value());
    }
    SECTION("replaced: removed, and the setup's own added after the world's")
    {
        const actor_track_player player{
            &world, std::span{ &cone, 1 }, frame, { .stationary = false, .first_entity_local = 300 }
        };
        REQUIRE(player.actors().size() == 3);
        const world_actor& added = player.actors()[2];
        CHECK(added.origin == actor_origin::added);
        CHECK(local_of(added.entity) == 303);
        CHECK(added.name == "car (added 0)");
        CHECK(added.track_id == 0);
        // Always present
        const std::vector<actor_state> states = player.at(-5 * second);
        REQUIRE(states.size() == 1);
        CHECK(states[0].pose.translation == Eigen::Vector3d{ 1.0, 2.0, 0.5 });
    }
    SECTION("a world without actors")
    {
        const actor_track_player player{ nullptr, std::span{ &cone, 1 }, frame, { .first_entity_local = 300 } };
        REQUIRE(player.actors().size() == 1);
        CHECK(player.next_entity_local() == 302);
    }
}

TEST_CASE("Groups see themselves and every group, not each other", "[world][unit]")
{
    visibility_groups groups;
    const visibility_group shared = groups.add("shared");
    const visibility_group ghosts = groups.add("ghosts");
    CHECK(groups.add("shared") == shared);
    CHECK(shared.index == 0);
    CHECK(ghosts.index == 1);
    CHECK(groups.find("nobody").is_every());
    CHECK(groups.name(ghosts) == "ghosts");

    CHECK(sees(shared, shared));
    CHECK_FALSE(sees(shared, ghosts));
    CHECK_FALSE(sees(ghosts, shared));
    CHECK(sees(shared, visibility_group::every()));
    CHECK(sees(visibility_group::every(), ghosts));
    CHECK(sees(visibility_group::every(), visibility_group::every()));
}

TEST_CASE("The last step of the run ends with end_of_data", "[world][unit]")
{
    CHECK(completed_step_status(0, 251) == control::step_status::ok);
    CHECK(completed_step_status(249, 251) == control::step_status::ok);
    CHECK(completed_step_status(250, 251) == control::step_status::end_of_data);
    CHECK(completed_step_status(0, 1) == control::step_status::end_of_data);
}

TEST_CASE_METHOD(actors_fixture, "A load places the world's actors on the run's clock", "[world][unit]")
{
    const world_asset::actor_set world = synthetic_actors();
    REQUIRE(world.recorded.size() == 2);
    REQUIRE(world.stationary.size() == 1);
    const std::int64_t recording_start = synthetic_pack().manifest().main_drive().window.start_ns;

    SECTION("the window shifts the tracks: t = 0 is its start")
    {
        const loaded_run run = load_ok(setup_text());
        CHECK(run.window_start_ns == recording_start + second);

        // The routes come first (257, 258), then the actors group and the actors
        REQUIRE(run.routes.size() == 2);
        CHECK(local_of(run.routes[0].entity) == first_world_entity_local);
        CHECK(local_of(run.routes[1].entity) == first_world_entity_local + 1);
        CHECK(local_of(run.actors.group_entity()) == first_world_entity_local + 2);
        REQUIRE(run.actors.actors().size() == 3);
        CHECK(run.next_entity_local == first_world_entity_local + 6);

        // The westbound car starts 0.5 s into the recording, so 0.5 s before the run: at t = 0 it's between samples
        const world_asset::recorded_actor& car = world.recorded[0];
        CHECK(car.track.front().time_ns == recording_start + second / 2);
        const world_actor& player_car = run.actors.actors()[0];
        CHECK(player_car.track.front().time_ns == -second / 2);
        CHECK(player_car.track.size() == car.track.size());
        const std::vector<actor_state> at_zero = run.actors.at(0);
        const actor_state* car_state = state_of(at_zero, player_car.entity);
        REQUIRE(car_state != nullptr);
        const std::optional<geo::rigid_transform> recorded = world_asset::pose_at(car, recording_start + second);
        REQUIRE(recorded.has_value());
        // The run frame is the actors' anchor frame, so the poses carry over unchanged
        check_pose(car_state->pose, *recorded, 1e-9);
        // The person crossing starts 1 s into the recording: at t = 0 exactly at its first sample
        const actor_state* person = state_of(at_zero, run.actors.actors()[1].entity);
        REQUIRE(person != nullptr);
        check_pose(person->pose, world.recorded[1].track.front().pose, 1e-9);
        // Never snapped: the box's height is the track's, its centre half its height above the road
        CHECK(
            car_state->pose.translation.z() ==
            Catch::Approx(ground_height_at(car_state->pose.translation) + 0.5 * car.extent.z()).margin(1e-3));

        // The car's track ends 5.3 s into the recording, 4.3 s into the run
        const std::int64_t car_end = car.track.back().time_ns - run.window_start_ns;
        CHECK(car_end == 4 * second + 3 * second / 10);
        CHECK(state_of(run.actors.at(car_end), player_car.entity) != nullptr);
        CHECK(state_of(run.actors.at(car_end + step_20ms), player_car.entity) == nullptr);
        // The parked car stays
        CHECK(state_of(run.actors.at(car_end + step_20ms), run.actors.actors()[2].entity) != nullptr);
    }
    SECTION("a window from the recording's start: the car appears 0.5 s in")
    {
        const loaded_run run = load_ok(setup_text("{ start: 0s, end: 6s }"));
        const world_actor& player_car = run.actors.actors()[0];
        CHECK(state_of(run.actors.at(0), player_car.entity) == nullptr);
        CHECK(state_of(run.actors.at(second / 2 - step_20ms), player_car.entity) == nullptr);
        const std::vector<actor_state> states = run.actors.at(second / 2);
        const actor_state* first = state_of(states, player_car.entity);
        REQUIRE(first != nullptr);
        check_pose(first->pose, world.recorded[0].track.front().pose, 1e-9);
    }
    SECTION("stationary: remove")
    {
        const loaded_run run = load_ok(setup_text("{ start: 1s, end: 6s }", "{ recorded: true, stationary: remove }"));
        REQUIRE(run.actors.actors().size() == 2);
        CHECK(
            std::ranges::none_of(
                run.actors.actors(), [](const world_actor& a) { return a.origin == actor_origin::stationary; }));
    }
    SECTION("the setup's added actors stand on the ground")
    {
        const loaded_run run = load_ok(setup_text(
            "{ start: 1s, end: 6s }",
            "{ recorded: false, stationary: remove, added: [ { class: car, pose: { position: [180, -172], yaw: 90deg "
            "}, "
            "extent: [4.4, 1.8, 1.5] }, { class: person, pose: { position: [182, -172, 162.4], yaw: 0deg }, extent: "
            "[0.6, 0.6, 1.8] } ] }"));
        REQUIRE(run.actors.actors().size() == 2);
        const world_actor& car = run.actors.actors()[0];
        CHECK(car.origin == actor_origin::added);
        CHECK(car.class_name == "car");
        const double road = ground_height_at({ 180.0, -172.0, 162.5 });
        CHECK(car.pose.translation.x() == 180.0);
        CHECK(car.pose.translation.y() == -172.0);
        CHECK(car.pose.translation.z() == Catch::Approx(road + 0.75).margin(1e-6));
        CHECK(car.pose.rotation.angularDistance(yaw(1.5707963267948966)) == Catch::Approx(0.0).margin(1e-12));
        CHECK(car.height_offset_m == 0.0F);
        // Given a height: there, with its height offset measured
        const world_actor& person = run.actors.actors()[1];
        CHECK(person.pose.translation.z() == Catch::Approx(163.3));
        CHECK(person.height_offset_m == Catch::Approx(162.4 - ground_height_at({ 182.0, -172.0, 162.4 })).margin(1e-4));
        CHECK(person.height_offset_large);
    }
    SECTION("an added actor of an unknown class, or without ground, is invalid_setup")
    {
        const load_outcome unknown = load(setup_text(
            "{ start: 1s, end: 6s }",
            "{ added: [ { class: dragon, pose: { position: [180, -172], yaw: 0deg }, extent: [4, 2, 2] } ] }"));
        CHECK(unknown.reply.status == control::load_status::invalid_setup);
        CHECK(unknown.reply.message == "world.actors.added[0].class: the class table has no class 'dragon'");

        const load_outcome no_ground = load(setup_text(
            "{ start: 1s, end: 6s }",
            "{ added: [ { class: car, pose: { position: [5000, 5000], yaw: 0deg }, extent: [4, 2, 2] } ] }"));
        CHECK(no_ground.reply.status == control::load_status::invalid_setup);
        CHECK_THAT(no_ground.reply.message, ContainsSubstring("world.actors.added[0].pose: there's no ground"));
    }
}

TEST_CASE_METHOD(actors_fixture, "step_count for duration: recorded matches the window", "[world][unit]")
{
    // 5 s at 20 ms: steps 0 … 250
    const loaded_run run = load_ok(setup_text());
    CHECK(run.step_count == 251);
    CHECK(run.window_end_ns - run.window_start_ns == 5 * second);
    CHECK(completed_step_status(run.step_count - 1, run.step_count) == control::step_status::end_of_data);

    // The whole recording, 6 s
    CHECK(load_ok(setup_text("{ start: 0s, end: 6s }")).step_count == 301);
    // A window of 1.01 s: rounded up to whole steps
    CHECK(load_ok(setup_text("{ start: 2s, end: 3010ms }")).step_count == 52);
    // A scenario's duration overrides the window
    load_outcome shorter = load(setup_text(), { host("ego", 0) }, 2 * second);
    REQUIRE(shorter.reply.status == control::load_status::ok);
    CHECK(shorter.reply.step_count == 101);
}

TEST_CASE_METHOD(actors_fixture, "Hosts get their visibility groups", "[world][unit]")
{
    const loaded_run run = load_ok(setup_text(), { host("ego", 0), host("ghost", 1, "ghosts"), host("other", 2, "") });
    REQUIRE(run.hosts.size() == 3);
    CHECK(run.hosts[0].group == run.groups.find("shared"));
    CHECK(run.hosts[1].group == run.groups.find("ghosts"));
    CHECK(run.hosts[2].group == run.hosts[0].group); // empty is shared
    CHECK_FALSE(sees(run.hosts[0].group, run.hosts[1].group));
    CHECK(sees(run.hosts[0].group, run.hosts[2].group));
    CHECK(run.groups.names().size() == 2);
}

TEST_CASE_METHOD(actors_fixture, "The route service answers with the run's routes", "[world][unit]")
{
    const loaded_run run = load_ok(setup_text());
    const run_route* drive = find_route(run.routes, "recorded_drive");
    REQUIRE(drive != nullptr);
    CHECK_FALSE(drive->drawn);
    auto pack_routes = synthetic_pack().read_routes();
    REQUIRE(pack_routes.has_value());
    const world_asset::route& recorded = *pack_routes->find_route("recorded_drive");
    CHECK(drive->length_m == Catch::Approx(world_asset::route_length(recorded)).epsilon(1e-12));
    CHECK(run.assigned_route(0) == drive);

    SECTION("the assigned route, untimed")
    {
        const wh::route_reply reply = answer_route(run.routes, "recorded_drive", {}, run.window_start_ns);
        CHECK(reply.status == wh::request_status::ok);
        CHECK(reply.name == "recorded_drive");
        CHECK(reply.points.size() == recorded.points.size());
        CHECK(reply.points == drive->route.points);
        CHECK(reply.speed_hints.size() == recorded.speed_hints_mps.size());
        CHECK(reply.length == drive->length_m);
        CHECK_FALSE(reply.poses.has_value());
    }
    SECTION("timed: the recorded poses with t = 0 at the window's start")
    {
        const wh::route_reply reply =
            answer_route(run.routes, std::nullopt, { .name = "recorded_drive", .timed = true }, run.window_start_ns);
        REQUIRE(reply.poses.has_value());
        REQUIRE(reply.poses->size() == recorded.timed.size());
        // The drive starts with the recording, 1 s before the window
        CHECK(reply.poses->front().time_ns == -second);
        for (std::size_t i = 0; i < recorded.timed.size(); ++i)
        {
            CHECK((*reply.poses)[i].time_ns == recorded.timed[i].time_ns - run.window_start_ns);
        }
        CHECK(((*reply.poses)[10].pose.position - drive->route.timed[10].pose.translation).norm() == 0.0);
    }
    SECTION("a drawn route: on the ground, with its speed hints, and timed gives no poses")
    {
        const wh::route_reply reply =
            answer_route(run.routes, std::nullopt, { .name = "drawn", .timed = true }, run.window_start_ns);
        CHECK(reply.status == wh::request_status::ok);
        REQUIRE(reply.points.size() == 2);
        CHECK(reply.points[0].z() == Catch::Approx(ground_height_at({ 172.0, -176.8, 162.5 })).margin(1e-9));
        CHECK(reply.speed_hints == std::vector<float>{ 5.0F, 7.0F });
        CHECK(reply.length == Catch::Approx(23.0).margin(1e-3));
        CHECK_FALSE(reply.poses.has_value());
        CHECK(find_route(run.routes, "drawn")->drawn);
    }
    SECTION("unknown routes, and no route assigned")
    {
        const wh::route_reply unknown =
            answer_route(run.routes, "recorded_drive", { .name = "elsewhere" }, run.window_start_ns);
        CHECK(unknown.status == wh::request_status::not_found);
        REQUIRE(unknown.diagnostics.size() == 1);
        CHECK(unknown.diagnostics[0].path == "name");
        CHECK(unknown.diagnostics[0].message == "the run has no route 'elsewhere'");

        const wh::route_reply unassigned = answer_route(run.routes, std::nullopt, {}, run.window_start_ns);
        CHECK(unassigned.status == wh::request_status::not_found);
    }
    SECTION("the scene-tree entry")
    {
        const protocol::entity_operation entry = route_operation(*drive);
        CHECK(entry.entity == drive->entity);
        CHECK(entry.category == protocol::entity_category::route);
        CHECK(entry.parent == protocol::no_entity);
        CHECK(entry.name == "recorded_drive");
    }
}
