// The example models (docs/tasks/20-driver-host.md §20.11, docs/design/05a-driver-host.md §7). That they honour the
// models' contract is test_model_conformance.cpp's.

#include "driver_host/model/registry.h"
#include "driver_host/model/request_error.h"
#include "driver_host/model_library/route_follower.h"
#include "driver_host/model_testing/fake_world.h"
#include "driver_host/model_testing/model_bench.h"
#include "helpers/runtime_fixture.h"

#include "avis/world_asset/class_table.h"

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace avis::driver_host;
using namespace avis::driver_host::model_testing;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace
{
    constexpr double front = 3.5; // the lane follower's car

    const model::model_info& info_of(const std::string_view name)
    {
        const model::model_info* const info = model::built_in_models().find(name);
        REQUIRE(info != nullptr);
        return *info;
    }

    std::uint8_t class_id(const std::string_view name)
    {
        const auto* found = avis::world_asset::avis_class_table().find(name);
        REQUIRE(found != nullptr);
        return found->id;
    }

    double heading_of(const model::pose& pose)
    {
        const Eigen::Vector3d forward = pose.orientation * Eigen::Vector3d::UnitX();
        return std::atan2(forward.y(), forward.x());
    }

    // A car on the flat world, its centre at (x, y)
    scripted_object car_at(const double x, const double y, const float speed = 0.0f)
    {
        return { .object = { .track_id = 100,
                             .class_id = class_id("car"),
                             .centre = { x, y, 0.75 },
                             .extent = { 4.0f, 1.8f, 1.5f },
                             .velocity = { speed, 0.0f, 0.0f } } };
    }

    bench_options at_start(const fake_world& world, std::string parameters = "")
    {
        return { .parameters = std::move(parameters), .initial = start_of(*world.find_route("recorded_drive")) };
    }

    // Steps until the vehicle stands, or the time is over
    struct drive
    {
        double farthest = 0.0; // m from the route
        double fastest = 0.0;
        double hardest_braking = 0.0; // m/s²
        double seconds = 0.0;
    };

    drive run(model_bench& bench, const model::route& route, const double seconds)
    {
        REQUIRE(bench.load().has_value());
        auto follower = model_library::route_follower::create(route.points);
        REQUIRE(follower.has_value());
        drive done;
        while (done.seconds < seconds)
        {
            const auto step = bench.step();
            INFO((step ? std::string{} : step.error().message));
            REQUIRE(step.has_value());
            done.seconds = static_cast<double>(step->state.time_ns) * 1e-9;
            done.farthest = std::max(done.farthest, follower->project(step->state.pose).distance);
            done.fastest = std::max(done.fastest, step->state.speed);
            done.hardest_braking = std::max(done.hardest_braking, -step->state.acceleration.x());
            if (step->step > 50 && step->state.speed < 1e-3)
            {
                break;
            }
        }
        return done;
    }

    // A straight line, then bends of `radius` to the left and to the right by 90° each, then straight on; timed at
    // 8 m/s, its points a metre apart
    model::route s_bend(const double radius)
    {
        constexpr double speed = 8.0;
        model::route route{ .name = "recorded_drive" };
        double heading = 0.0;
        Eigen::Vector3d position = Eigen::Vector3d::Zero();
        double length = 0.0;
        const double quarter = 0.5 * std::numbers::pi * radius;
        while (length < 60.0 + 2.0 * quarter)
        {
            route.points.push_back(position);
            route.poses.push_back(
                { .time_ns = static_cast<std::int64_t>(length / speed * 1e9),
                  .pose = { .position = position,
                            .orientation =
                                Eigen::Quaterniond{ Eigen::AngleAxisd{ heading, Eigen::Vector3d::UnitZ() } } } });
            const double along = length - 30.0;
            const double curvature = along < 0.0 || along > 2.0 * quarter ? 0.0 :
                                     along < quarter                      ? 1.0 / radius :
                                                                            -1.0 / radius;
            position +=
                Eigen::Vector3d{ std::cos(heading + 0.5 * curvature), std::sin(heading + 0.5 * curvature), 0.0 };
            heading += curvature;
            length += 1.0;
        }
        route.speed_hints.assign(route.points.size(), static_cast<float>(speed));
        route.length = length - 1.0;
        return route;
    }

    class synthetic_fixture : public avis::tests::runtime_fixture
    {};
} // namespace

// ---- example_lane_follower

TEST_CASE_METHOD(synthetic_fixture, "The lane follower stays on the synthetic world's route", "[driver_host][unit]")
{
    fake_world world = make_synthetic_world();
    const model::route& route = *world.find_route("recorded_drive");
    model_bench bench{ info_of("example_lane_follower"), world, at_start(world) };
    const drive done = run(bench, route, 30.0);
    CHECK(done.farthest < 0.3);
    CHECK(done.fastest == Approx(8.0).margin(0.1));
    // To the route's end, where it stands
    CHECK(bench.state().speed < 1e-3);
    CHECK((bench.state().pose.position - route.points.back()).head<2>().norm() < 1.0);
    // On the road
    const auto ground = world.ground(std::vector{ bench.state().pose.position });
    REQUIRE(ground.has_value());
    if (ground->front())
    {
        CHECK(std::abs(ground->front()->height - bench.state().pose.position.z()) < 0.05);
    }
    CHECK(bench.output().events.events().empty());
}

TEST_CASE("The lane follower stays on a route with bends", "[driver_host][unit]")
{
    const auto [timestep_ns, delay] =
        GENERATE(std::pair{ 20'000'000, 0u }, std::pair{ 20'000'000, 5u }, std::pair{ 50'000'000, 1u });
    CAPTURE(timestep_ns, delay);
    fake_world world = make_flat_world();
    world.add_route(s_bend(30.0));
    bench_options options = at_start(world);
    options.timestep_ns = timestep_ns;
    options.actuation_delay_steps = delay;
    model_bench bench{ info_of("example_lane_follower"), world, options };
    const model::route& route = *world.find_route("recorded_drive");
    const drive done = run(bench, route, 60.0);
    CHECK(done.farthest < 0.3);
    CHECK((bench.state().pose.position - route.points.back()).head<2>().norm() < 1.0);
}

TEST_CASE("The lane follower gets back onto its route", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    bench_options options = at_start(world);
    options.initial.pose.position.y() = 2.0;
    options.initial.linear_velocity.setZero();
    options.initial.speed = 0.0;
    model_bench bench{ info_of("example_lane_follower"), world, options };
    REQUIRE(bench.load().has_value());
    for (int step = 0; step < 500; ++step)
    {
        REQUIRE(bench.step().has_value());
    }
    CHECK(std::abs(bench.state().pose.position.y()) < 0.05);
    CHECK(bench.state().speed == Approx(8.0).margin(1.0)); // with the PID's integral still on its way back
}

TEST_CASE("The lane follower stops behind an object in its corridor", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    world.add_object(car_at(62.0, 0.8)); // its rear end at 60 m
    const model::route& route = *world.find_route("recorded_drive");
    const auto drive_with = [&](std::string parameters)
    {
        model_bench bench{ info_of("example_lane_follower"), world, at_start(world, std::move(parameters)) };
        const drive done = run(bench, route, 40.0);
        return std::tuple{ done, bench.state().pose.position.x() + front, bench.output().events.events() };
    };

    const auto [stopped, bumper, events] = drive_with("");
    CHECK(stopped.seconds < 40.0);
    CHECK(bumper < 57.1);
    CHECK(bumper > 55.0);
    CHECK(stopped.hardest_braking < 3.0);
    CHECK(stopped.farthest < 0.3);
    REQUIRE(events.size() == 1);
    CHECK(events[0].name == "brakes_for_object");
    CHECK_THAT(events[0].message, ContainsSubstring("object 100"));

    // It drives on without objects, or with this one's class ignored
    const auto [blind, blind_bumper, blind_events] = drive_with("objects: none\n");
    CHECK(blind_bumper > 150.0);
    CHECK(blind_events.empty());
    const auto [ignoring, ignoring_bumper, ignoring_events] = drive_with("ignored_classes: [truck, car]\n");
    CHECK(ignoring_bumper > 150.0);
    CHECK(ignoring_events.empty());
}

TEST_CASE("The lane follower asks for noisy objects with object_noise", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    const auto noise_with = [&](std::string parameters)
    {
        model_bench bench{ info_of("example_lane_follower"), world, at_start(world, std::move(parameters)) };
        REQUIRE(bench.load().has_value());
        REQUIRE(bench.step().has_value());
        REQUIRE(world.last_ideal_objects_request().has_value());
        return world.last_ideal_objects_request()->noise;
    };

    CHECK_FALSE(noise_with("").has_value()); // every value 0 by default: no noise
    const auto noise = noise_with("object_noise: { position: 0.1, yaw: 0.02, size_bias: 0.05, dropout: 0.25 }\n");
    REQUIRE(noise.has_value());
    CHECK(noise->position_stddev == Approx(0.1));
    CHECK(noise->yaw_stddev == Approx(0.02));
    CHECK(noise->size_bias_stddev == Approx(0.05));
    CHECK(noise->dropout_probability == Approx(0.25));
}

TEST_CASE("The lane follower brakes harder for an object that appears", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    scripted_object sudden = car_at(62.0, 0.0);
    sudden.from_ns = 5'000'000'000; // at 40 m, so 60 − 3.5 − 40 = 16.5 m ahead of the bumper
    world.add_object(sudden);
    model_bench bench{ info_of("example_lane_follower"), world, at_start(world) };
    const drive done = run(bench, *world.find_route("recorded_drive"), 40.0);
    CHECK(done.seconds < 40.0);
    CHECK(bench.state().pose.position.x() + front < 57.1);
    CHECK(done.hardest_braking > 2.0);
    CHECK(bench.output().events.events().size() == 1);
}

TEST_CASE("The lane follower drives past what isn't in its way", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    scripted_object object = car_at(60.0, 2.5); // beside
    SECTION("beside") {}
    SECTION("behind")
    {
        object = car_at(-6.0, 0.0);
    }
    SECTION("above, as on a bridge")
    {
        object = car_at(60.0, 0.0);
        object.object.centre.z() = 6.0;
    }
    SECTION("away before it's there")
    {
        object = car_at(120.0, 0.0);
        object.until_ns = 4'000'000'000;
    }
    world.add_object(object);
    model_bench bench{ info_of("example_lane_follower"), world, at_start(world) };
    const drive done = run(bench, *world.find_route("recorded_drive"), 40.0);
    CHECK(bench.state().pose.position.x() > 149.0);
    CHECK(done.seconds < 25.0);
    CHECK(bench.output().events.events().empty());
}

TEST_CASE("The lane follower passes an object in its corridor's margin slowly", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    world.add_object(car_at(60.0, -1.9)); // parked, its near edge 1.0 m right of the route, 0.12 m from the car's side
    // The slowest while beside it, and where it gets to
    const auto pass_with = [&](std::string parameters)
    {
        model_bench bench{ info_of("example_lane_follower"), world, at_start(world, std::move(parameters)) };
        REQUIRE(bench.load().has_value());
        double slowest = std::numeric_limits<double>::infinity();
        for (int step = 0; step < 2000 && bench.state().pose.position.x() < 140.0; ++step)
        {
            REQUIRE(bench.step().has_value());
            const double x = bench.state().pose.position.x();
            if (x + front > 58.0 && x - 0.7 < 62.0)
            {
                slowest = std::min(slowest, bench.state().speed);
            }
        }
        return std::pair{ slowest, bench.state().pose.position.x() };
    };

    const auto [slow, past] = pass_with(""); // 0.88 + 0.2 = 1.08 m: within the margin
    CHECK(slow < 2.2);
    CHECK(slow > 1.0);
    CHECK(past >= 140.0);
    const auto [fast, past_too] = pass_with("corridor_margin: 0.1\n"); // 0.98 m: outside
    CHECK(fast > 7.0);
    CHECK(past_too >= 140.0);
    CHECK(pass_with("corridor_margin: 0.4\n").first < 2.2); // within it as well, not in the way
}

TEST_CASE("The lane follower reverses along a leg of its route between two cusps", "[driver_host][unit]")
{
    // 30 m east, 10 m back west on the same line, then forwards to the north, on a quarter circle of 3 m radius at
    // first: tighter than the car can turn (3.8 m), so it steers standing to its full lock at the second cusp
    fake_world world = make_flat_world();
    model::route route{ .name = "recorded_drive" };
    for (int x = 0; x <= 30; x += 2)
    {
        route.points.emplace_back(x, 0.0, 0.0);
    }
    for (int x = 28; x >= 20; x -= 2)
    {
        route.points.emplace_back(x, 0.0, 0.0);
    }
    for (int i = 1; i <= 6; ++i)
    {
        const double angle = std::numbers::pi / 12.0 * i;
        route.points.emplace_back(20.0 + 3.0 * std::sin(angle), 3.0 - 3.0 * std::cos(angle), 0.0);
    }
    for (int y = 5; y <= 21; y += 2)
    {
        route.points.emplace_back(23.0, y, 0.0);
    }
    const Eigen::Vector3d end = route.points.back();
    route.length = 60.0;
    route.poses = { { .time_ns = 0, .pose = { .position = route.points[0] } }, // at 8 m/s
                    { .time_ns = 250'000'000, .pose = { .position = route.points[1] } } };
    world.add_route(route);
    model_bench bench{ info_of("example_lane_follower"), world, at_start(world) };
    REQUIRE(bench.load().has_value());

    double farthest_east = 0.0; // before it reverses
    double farthest_west = 1e9; // while it does
    double fastest_back = 0.0;
    double farthest_aside = 0.0; // until it drives off north
    bool reversed = false;
    bool north = false;
    for (int step = 0; step < 3000; ++step) // 60 s
    {
        REQUIRE(bench.step().has_value());
        const model::vehicle_state& state = bench.state();
        if (state.speed < -0.01)
        {
            reversed = true;
            fastest_back = std::min(fastest_back, state.speed);
        }
        north = north || (reversed && state.speed > 0.01);
        if (!north)
        {
            farthest_aside = std::max(farthest_aside, std::abs(state.pose.position.y()));
            farthest_aside = std::max(farthest_aside, std::abs(heading_of(state.pose))); // it never turns round
        }
        if (!reversed)
        {
            farthest_east = std::max(farthest_east, state.pose.position.x());
        }
        else if (!north)
        {
            farthest_west = std::min(farthest_west, state.pose.position.x());
        }
        else
        {
            CHECK(std::abs(state.steering_angle) > 0.55); // off at full lock, from standstill
            break;
        }
    }
    REQUIRE(north);
    for (int step = 0; step < 2000 && std::abs(bench.state().speed) >= 1e-3; ++step)
    {
        REQUIRE(bench.step().has_value());
    }
    CHECK(reversed);
    CHECK_THAT(farthest_east, WithinAbs(30.0, 1.0)); // it stops at the first cusp
    CHECK_THAT(farthest_west, WithinAbs(20.0, 1.0)); // and at the second
    CHECK(fastest_back > -2.3); // the PID overshoots a little
    CHECK(farthest_aside < 0.05);
    CHECK((bench.state().pose.position - end).head<2>().norm() < 1.0); // the route's end
    CHECK(std::abs(bench.state().speed) < 1e-3);
    CHECK(bench.output().events.events().empty());
}

TEST_CASE("The lane follower follows a slower car, and goes on once it's gone", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    scripted_object car = car_at(30.0, 0.0, 3.0f);
    car.until_ns = 14'000'000'000;
    world.add_object(car);
    model_bench bench{ info_of("example_lane_follower"), world, at_start(world) };
    REQUIRE(bench.load().has_value());
    double least_gap = 100.0;
    for (int k = 0; k <= 690; ++k)
    {
        const auto step = bench.step();
        REQUIRE(step.has_value());
        const double t = static_cast<double>(step->state.time_ns) * 1e-9;
        least_gap = std::min(least_gap, 28.0 + 3.0 * t - step->state.pose.position.x() - front);
    }
    CHECK(least_gap > 2.5);
    CHECK(bench.state().speed == Approx(3.0).margin(0.6));
    CHECK(bench.output().events.events().size() == 1);
    for (int k = 0; k < 300; ++k)
    {
        REQUIRE(bench.step().has_value());
    }
    CHECK(bench.state().speed > 7.0);
}

TEST_CASE("The lane follower's decisions take effect after the actuation delay", "[driver_host][unit]")
{
    const std::uint32_t delay = GENERATE(0u, 1u, 4u);
    fake_world world = make_flat_world();
    bench_options options = at_start(world);
    options.initial.linear_velocity.setZero();
    options.initial.speed = 0.0;
    options.actuation_delay_steps = delay;
    model_bench bench{ info_of("example_lane_follower"), world, options };
    REQUIRE(bench.load().has_value());
    for (std::uint64_t k = 0; k <= delay; ++k)
    {
        REQUIRE(bench.step().has_value());
        CHECK(bench.state().speed == 0.0);
    }
    // Decided in observe 0
    REQUIRE(bench.step().has_value());
    CHECK(bench.state().speed == Approx(0.02 * 3.0));
}

TEST_CASE("The lane follower shows what it does", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    world.add_object(car_at(40.0, 0.0));
    bench_options options = at_start(world);
    options.enabled_layers = { "planner/corridor", "planner/lookahead", "planner/candidates" };
    model_bench bench{ info_of("example_lane_follower"), world, options };
    REQUIRE(bench.load().has_value());
    for (int k = 0; k < 120; ++k)
    {
        REQUIRE(bench.step().has_value());
    }
    const recording_belief_writer& belief = bench.output().belief;
    CHECK(belief.drawings("planner/corridor").size() == 2);
    const auto lookahead = belief.drawings("planner/lookahead");
    REQUIRE(lookahead.size() == 2);
    const double expected = std::clamp(0.75 * bench.state().speed, 2.5, 6.0); // braking for the car, it looks less far
    CHECK((lookahead[0].points[1] - bench.state().pose.position).head<2>().norm() == Approx(expected).margin(0.1));
    const auto candidates = belief.drawings("planner/candidates");
    REQUIRE(candidates.size() == 17);
    CHECK(std::ranges::count(candidates, 4.0f, [](const recorded_drawing& one) { return one.style.size; }) == 1);

    const signal_recorder& signals = bench.output().signals;
    for (const std::string_view name : { "control.steering", "control.speed_error", "planner.cost" })
    {
        CHECK(std::ranges::count(signals.signals(), name, &recorded_signal::name) == 120);
    }
    CHECK(signals.last("planner.cost")->value > 0.0); // it's slower than it would like to be
    CHECK(signals.last("control.speed_error")->value < 0.0);
    CHECK(signals.last("control.speed_error")->unit == "m/s");

    // One batched request per phase, after the route's
    const auto& requests = world.requests();
    REQUIRE(requests.size() == 1 + 1 + 2 * 119);
    CHECK(requests[0].name == "route");
    CHECK(requests[1].name == "ideal_objects");
    CHECK(requests[2].name == "ground");
    CHECK(requests[3].name == "ideal_objects");
    CHECK(requests[3].step == requests[2].step);
}

TEST_CASE("The lane follower says why it can't drive", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    SECTION("a refused request")
    {
        world.set_privileged({ .ideal_objects = false });
        model_bench bench{ info_of("example_lane_follower"), world, at_start(world) };
        REQUIRE(bench.load().has_value());
        const auto step = bench.step();
        REQUIRE_FALSE(step.has_value());
        CHECK(model::is_error(step.error(), model::request_error_kind::refused));

        model_bench blind{ info_of("example_lane_follower"), world, at_start(world, "objects: none\n") };
        REQUIRE(blind.load().has_value());
        CHECK(blind.step().has_value());
    }
    SECTION("no route")
    {
        world.assign_route(std::nullopt);
        model_bench bench{ info_of("example_lane_follower"), world, at_start(world) };
        const auto loaded = bench.load();
        REQUIRE_FALSE(loaded.has_value());
        CHECK(model::is_error(loaded.error(), model::request_error_kind::not_found));
    }
    SECTION("an unknown class")
    {
        model_bench bench{ info_of("example_lane_follower"), world, at_start(world, "ignored_classes: [unicorn]\n") };
        const auto loaded = bench.load();
        REQUIRE_FALSE(loaded.has_value());
        CHECK_THAT(loaded.error().message, ContainsSubstring("the world has no class 'unicorn'"));
    }
}

// ---- example_constant_speed

TEST_CASE("The constant-speed model holds its heading and its speed", "[driver_host][unit]")
{
    fake_world world = make_flat_world({ .height = 2.0 });
    bench_options options = at_start(world, "speed: 5.0\n");
    const double heading = 0.7;
    options.initial = { .pose = { .position = { -60.0, -60.0, 2.0 },
                                  .orientation =
                                      Eigen::Quaterniond{ Eigen::AngleAxisd{ heading, Eigen::Vector3d::UnitZ() } } },
                        .steering_angle = 0.3 }; // it starts with its wheels turned, and straight all the same
    model_bench bench{ info_of("example_constant_speed"), world, options };
    REQUIRE(bench.load().has_value());
    for (int k = 0; k <= 1500; ++k)
    {
        REQUIRE(bench.step().has_value());
        CHECK(std::abs(heading_of(bench.state().pose) - heading) < 1e-9);
    }
    const model::vehicle_state& state = bench.state();
    CHECK(state.speed == Approx(5.0));
    const Eigen::Vector3d moved = state.pose.position - options.initial.pose.position;
    CHECK(std::abs(moved.y() * std::cos(heading) - moved.x() * std::sin(heading)) < 1e-6);
    CHECK(moved.head<2>().norm() == Approx(30.0 * 5.0 - 0.5 * 25.0 / 3.0).margin(0.1)); // at 3 m/s² from standstill
    CHECK(std::abs(moved.z()) < 1e-6);
    // Nothing but the ground, once a step
    CHECK(world.requests().size() == 1500);
    CHECK(std::ranges::all_of(world.requests(), [](const request_record& one) { return one.name == "ground"; }));
}

TEST_CASE_METHOD(
    synthetic_fixture, "The constant-speed model holds its heading on the synthetic world", "[driver_host][unit]")
{
    fake_world world = make_synthetic_world();
    const bench_options options = at_start(world);
    const double heading = heading_of(options.initial.pose);
    model_bench bench{ info_of("example_constant_speed"), world, options };
    REQUIRE(bench.load().has_value());
    for (int k = 0; k <= 200; ++k)
    {
        REQUIRE(bench.step().has_value());
        CHECK(std::abs(heading_of(bench.state().pose) - heading) < 1e-9);
    }
    CHECK(bench.state().speed == Approx(8.0));
    CHECK((bench.state().pose.position - options.initial.pose.position).norm() == Approx(32.0).margin(0.01));
}

// ---- recorded_trajectory

TEST_CASE_METHOD(
    synthetic_fixture, "The recorded trajectory reports the synthetic world's poses", "[driver_host][unit]")
{
    fake_world world = make_synthetic_world();
    const model::route& route = *world.find_route("recorded_drive");
    bench_options options = at_start(world);
    options.timestep_ns = 30'000'000; // between the recorded poses
    model_bench bench{ info_of("recorded_trajectory"), world, options };
    REQUIRE(bench.load().has_value());
    std::size_t compared = 0;
    for (std::int64_t time_ns = 0; time_ns <= route.poses.back().time_ns; time_ns += options.timestep_ns)
    {
        const auto step = bench.step();
        REQUIRE(step.has_value());
        CHECK_FALSE(step->state.discontinuity);
        CHECK(step->state.speed == Approx(8.0).margin(1e-3));
        CHECK(step->state.acceleration.norm() < 0.05);
        // The recording drives straight on at 8 m/s
        const Eigen::Vector3d expected =
            route.poses.front().pose.position +
            8.0e-9 * static_cast<double>(time_ns - route.poses.front().time_ns) *
                (route.poses.back().pose.position - route.poses.front().pose.position).normalized();
        CHECK((step->state.pose.position - expected).norm() < 1e-3);
        for (const model::timed_pose& recorded : route.poses)
        {
            if (recorded.time_ns == time_ns)
            {
                ++compared;
                CHECK((step->state.pose.position - recorded.pose.position).norm() < 1e-9);
                CHECK(step->state.pose.orientation.angularDistance(recorded.pose.orientation) < 1e-6);
            }
        }
    }
    CHECK(compared > 10);
}

TEST_CASE("The recorded trajectory interpolates a drive with bends", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    world.add_route(s_bend(30.0));
    const model::route& route = *world.find_route("recorded_drive");
    model_bench bench{ info_of("recorded_trajectory"), world, at_start(world) };
    REQUIRE(bench.load().has_value());
    std::size_t in_bend = 0;
    while (bench.next_step() * 20'000'000 < static_cast<std::uint64_t>(route.poses.back().time_ns))
    {
        const auto step = bench.step();
        REQUIRE(step.has_value());
        CHECK_FALSE(step->state.discontinuity);
        const auto after = std::ranges::upper_bound(route.poses, step->state.time_ns, {}, &model::timed_pose::time_ns);
        const auto before = std::prev(after);
        const double share = static_cast<double>(step->state.time_ns - before->time_ns) /
                             static_cast<double>(after->time_ns - before->time_ns);
        const Eigen::Vector3d expected = before->pose.position + share * (after->pose.position - before->pose.position);
        CHECK((step->state.pose.position - expected).norm() < 1e-3);
        const double turn = heading_of(after->pose) - heading_of(before->pose);
        CHECK(std::abs(heading_of(step->state.pose) - heading_of(before->pose) - share * turn) < 1e-3);
        // In the bend its velocities are the recording's: 8 m/s, ±8/30 rad/s
        if (step->step > 0 && std::abs(turn) > 0.03 && std::abs(step->state.angular_velocity.z()) > 0.2)
        {
            ++in_bend;
            CHECK(std::abs(step->state.angular_velocity.z()) == Approx(8.0 / 30.0).margin(0.01));
            CHECK(step->state.linear_velocity.norm() == Approx(8.0).margin(0.05));
        }
    }
    CHECK(in_bend > 400);
}

TEST_CASE("The recorded trajectory jumps to the recording from another spawn", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    bench_options options = at_start(world);
    options.initial.pose.position = { -20.0, 4.0, 0.0 };
    model_bench bench{ info_of("recorded_trajectory"), world, options };
    REQUIRE(bench.load().has_value());
    const auto first = bench.step();
    REQUIRE(first.has_value());
    CHECK(first->state.pose == options.initial.pose);
    CHECK_FALSE(first->state.discontinuity);
    for (int k = 1; k < 5; ++k)
    {
        const auto step = bench.step();
        REQUIRE(step.has_value());
        CHECK(step->state.discontinuity == (k == 1));
        CHECK((step->state.pose.position - Eigen::Vector3d{ 0.16 * k, 0.0, 0.0 }).norm() < 1e-3);
        CHECK(step->state.speed == Approx(8.0));
        CHECK(step->state.acceleration.norm() < 1e-6);
    }
}

TEST_CASE("The recorded trajectory stands after the recording's end", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    world.add_route(straight_route("recorded_drive", {}, 8.0, 8.0)); // a second
    model_bench bench{ info_of("recorded_trajectory"), world, at_start(world) };
    REQUIRE(bench.load().has_value());
    for (int k = 0; k < 60; ++k)
    {
        REQUIRE(bench.step().has_value());
    }
    CHECK((bench.state().pose.position - Eigen::Vector3d{ 8.0, 0.0, 0.0 }).norm() < 1e-3);
    CHECK(bench.state().speed == 0.0);
    CHECK(bench.state().acceleration.isZero());
}

TEST_CASE("The recorded trajectory needs the recording", "[driver_host][unit]")
{
    fake_world world = make_flat_world();
    model::route untimed = *world.find_route("recorded_drive");
    const bench_options options = at_start(world);
    untimed.poses.clear();
    world.add_route(untimed);
    model_bench bench{ info_of("recorded_trajectory"), world, options };
    const auto loaded = bench.load();
    REQUIRE_FALSE(loaded.has_value());
    CHECK_THAT(loaded.error().message, ContainsSubstring("no recorded poses"));
}
