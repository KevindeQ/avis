// The model library (docs/tasks/20-driver-host.md §20.9): each helper alone, two of them in a loop, and the ground
// cache against the World's own ground rule on the synthetic test world (task 18.9).

#include "driver_host/model/world_services.h"
#include "driver_host/model_conversions.h"
#include "driver_host/model_library/delayed.h"
#include "driver_host/model_library/ground_cache.h"
#include "driver_host/model_library/kinematic_bicycle.h"
#include "driver_host/model_library/pid.h"
#include "driver_host/model_library/pure_pursuit.h"
#include "driver_host/model_library/route_follower.h"
#include "driver_host/model_testing/fake_world.h"
#include "helpers/runtime_fixture.h"
#include "world/geometry/ground_rule.h"
#include "world/synthetic_world.h"
#include "world/world_store.h"

#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/runtime.h"
#include "avis/world_asset/world_asset_pack.h"

#include <Eigen/Geometry>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

using namespace avis::driver_host;
using namespace avis::driver_host::model_library;
using Catch::Matchers::WithinAbs;

namespace
{
    namespace geo = avis::geo;
    namespace wh = avis::network::protocol::world_host;
    namespace world = avis::world;
    namespace world_asset = avis::world_asset;

    constexpr std::int64_t dt_ns = 20'000'000;
    constexpr double pi = std::numbers::pi;

    model::pose pose_at(const double x, const double y, const double heading = 0.0, const double z = 0.0)
    {
        return { .position = { x, y, z },
                 .orientation = Eigen::Quaterniond{ Eigen::AngleAxisd{ heading, Eigen::Vector3d::UnitZ() } } };
    }

    double heading_of(const model::pose& pose)
    {
        const Eigen::Vector3d forward = pose.orientation * Eigen::Vector3d::UnitX();
        return std::atan2(forward.y(), forward.x());
    }

    kinematic_bicycle bicycle_at(
        const model::pose& pose, const double speed, const double steering = 0.0, const bicycle_parameters& p = {})
    {
        kinematic_bicycle bicycle{ p };
        bicycle.reset({ .pose = pose, .speed = speed, .steering_angle = steering });
        return bicycle;
    }

    std::vector<std::optional<model::ground_sample>> heights(const std::vector<std::optional<double>>& values)
    {
        std::vector<std::optional<model::ground_sample>> samples;
        for (const std::optional<double>& value : values)
        {
            samples.push_back(value ? std::optional{ model::ground_sample{ .height = *value } } : std::nullopt);
        }
        return samples;
    }
} // namespace

// ---- The bicycle

TEST_CASE("a straight drive covers v t", "[driver_host][unit]")
{
    kinematic_bicycle bicycle = bicycle_at(pose_at(1.0, 2.0, pi / 6.0, 5.0), 10.0);
    for (int step = 0; step < 500; ++step)
    {
        bicycle.move({}, dt_ns);
    }
    const model::vehicle_state& state = bicycle.state();
    CHECK(state.time_ns == 500 * dt_ns);
    CHECK_THAT(state.pose.position.x(), WithinAbs(1.0 + 100.0 * std::cos(pi / 6.0), 1e-9));
    CHECK_THAT(state.pose.position.y(), WithinAbs(2.0 + 100.0 * std::sin(pi / 6.0), 1e-9));
    CHECK(state.pose.position.z() == 5.0);
    CHECK_THAT(heading_of(state.pose), WithinAbs(pi / 6.0, 1e-12));
    CHECK(state.speed == 10.0);
    CHECK(state.linear_velocity == Eigen::Vector3d{ 10.0, 0.0, 0.0 });
    CHECK(state.angular_velocity.isZero());
    CHECK(state.acceleration.isZero());
}

TEST_CASE("a bicycle reports the state it was reset to", "[driver_host][unit]")
{
    const model::vehicle_state initial{ .time_ns = 7,
                                        .pose = pose_at(1.0, 2.0, 3.0),
                                        .linear_velocity = { 4.0, 0.1, 0.0 },
                                        .speed = 4.0,
                                        .steering_angle = 0.1,
                                        .discontinuity = true };
    kinematic_bicycle bicycle{ {} };
    bicycle.reset(initial);
    CHECK(bicycle.state() == initial);
    bicycle.move({}, dt_ns);
    CHECK_FALSE(bicycle.state().discontinuity);
}

TEST_CASE("a constant steering angle gives the turn radius", "[driver_host][unit]")
{
    const double steering = GENERATE_COPY(0.2, -0.35);
    const bicycle_parameters parameters{};
    const double radius = parameters.wheelbase / std::tan(steering); // negative to the right
    kinematic_bicycle bicycle = bicycle_at(pose_at(0.0, 0.0), 5.0, steering);
    const Eigen::Vector2d centre{ 0.0, radius };
    double largest = 0.0;
    for (int step = 1; step <= 400; ++step)
    {
        bicycle.move({ .steering_angle = steering }, dt_ns);
        largest =
            std::max(largest, std::abs((bicycle.state().pose.position.head<2>() - centre).norm() - std::abs(radius)));
    }
    CHECK(largest < 1e-9);
    const double yaw_rate = 5.0 / radius;
    CHECK_THAT(std::remainder(heading_of(bicycle.state().pose) - yaw_rate * 8.0, 2.0 * pi), WithinAbs(0.0, 1e-9));
    CHECK_THAT(bicycle.state().angular_velocity.z(), WithinAbs(yaw_rate, 1e-12));
    CHECK_THAT(bicycle.state().acceleration.y(), WithinAbs(25.0 / radius, 1e-12)); // centripetal
    CHECK(bicycle.state().steering_angle == steering);
}

TEST_CASE("a bicycle's steering and acceleration are limited", "[driver_host][unit]")
{
    const bicycle_parameters parameters{ .maximum_steering_angle = 0.5,
                                         .maximum_steering_rate = 0.4,
                                         .maximum_acceleration = 2.0,
                                         .maximum_deceleration = 6.0 };
    kinematic_bicycle bicycle = bicycle_at(pose_at(0.0, 0.0), 10.0, 0.0, parameters);
    bicycle.move({ .steering_angle = 3.0, .acceleration = 50.0 }, 500'000'000);
    CHECK_THAT(bicycle.state().steering_angle, WithinAbs(0.2, 1e-12));
    CHECK_THAT(bicycle.state().speed, WithinAbs(11.0, 1e-12));
    CHECK(bicycle.state().acceleration.x() == 2.0);
    bicycle.move({ .steering_angle = 3.0 }, 2'000'000'000);
    CHECK_THAT(bicycle.state().steering_angle, WithinAbs(0.5, 1e-12));
    bicycle.move({ .steering_angle = -3.0, .acceleration = -50.0 }, 500'000'000);
    CHECK_THAT(bicycle.state().steering_angle, WithinAbs(0.3, 1e-12));
    CHECK_THAT(bicycle.state().speed, WithinAbs(8.0, 1e-12));
}

TEST_CASE("a bicycle brakes to standstill", "[driver_host][unit]")
{
    bicycle_parameters parameters{ .maximum_deceleration = 4.0 };
    kinematic_bicycle bicycle = bicycle_at(pose_at(0.0, 0.0), 10.0, 0.0, parameters);
    for (int step = 0; step < 200; ++step)
    {
        bicycle.move({ .acceleration = -4.0 }, dt_ns);
    }
    CHECK_THAT(bicycle.state().pose.position.x(), WithinAbs(12.5, 1e-9)); // v² / 2a
    CHECK(bicycle.state().speed == 0.0);
    CHECK(bicycle.state().acceleration.isZero());
    bicycle.move({ .acceleration = 2.0 }, dt_ns);
    CHECK_THAT(bicycle.state().speed, WithinAbs(0.04, 1e-12));

    // Within a step too, wherever it ends
    kinematic_bicycle abrupt = bicycle_at(pose_at(0.0, 0.0), 1.0, 0.0, parameters);
    abrupt.move({ .acceleration = -4.0 }, 1'000'000'000);
    CHECK_THAT(abrupt.state().pose.position.x(), WithinAbs(0.125, 1e-9));
    CHECK(abrupt.state().speed == 0.0);

    // In the reverse gear: backwards from standstill, and braked to it from behind
    kinematic_bicycle backing = bicycle_at(pose_at(0.0, 0.0), 0.0, 0.0, parameters);
    backing.move({ .acceleration = -2.0, .reverse_gear = true }, 1'000'000'000);
    CHECK_THAT(backing.state().speed, WithinAbs(-2.0, 1e-12));
    CHECK_THAT(backing.state().pose.position.x(), WithinAbs(-1.0, 1e-9));
    backing.move({ .acceleration = 4.0, .reverse_gear = true }, 1'000'000'000);
    CHECK(backing.state().speed == 0.0);
    CHECK_THAT(backing.state().pose.position.x(), WithinAbs(-1.5, 1e-9));
    backing.move({ .acceleration = 4.0, .reverse_gear = true }, 1'000'000'000);
    CHECK(backing.state().speed == 0.0); // it doesn't go forwards in the reverse gear

    parameters.reverse = true;
    kinematic_bicycle back = bicycle_at(pose_at(0.0, 0.0), 1.0, 0.0, parameters);
    back.move({ .acceleration = -4.0 }, 1'000'000'000);
    CHECK_THAT(back.state().pose.position.x(), WithinAbs(-1.0, 1e-9));
    CHECK_THAT(back.state().speed, WithinAbs(-3.0, 1e-12));
}

TEST_CASE("a bicycle follows the ground under its wheels", "[driver_host][unit]")
{
    const bicycle_parameters parameters{ .wheelbase = 2.0, .track = 1.0 };
    kinematic_bicycle bicycle = bicycle_at(pose_at(10.0, 20.0, pi / 2.0, 1.0), 4.0, 0.0, parameters);

    const auto wheels = bicycle.wheel_points();
    CHECK((wheels[kinematic_bicycle::front_left] - Eigen::Vector3d{ 9.5, 22.0, 1.0 }).norm() < 1e-12);
    CHECK((wheels[kinematic_bicycle::front_right] - Eigen::Vector3d{ 10.5, 22.0, 1.0 }).norm() < 1e-12);
    CHECK((wheels[kinematic_bicycle::rear_left] - Eigen::Vector3d{ 9.5, 20.0, 1.0 }).norm() < 1e-12);
    CHECK((wheels[kinematic_bicycle::rear_right] - Eigen::Vector3d{ 10.5, 20.0, 1.0 }).norm() < 1e-12);

    SECTION("level ground at another height")
    {
        bicycle.settle(heights({ 3.0, 3.0, 3.0, 3.0 }));
        CHECK(bicycle.state().pose.position == Eigen::Vector3d{ 10.0, 20.0, 3.0 });
        CHECK(bicycle.state().pose.orientation.angularDistance(pose_at(0, 0, pi / 2.0).orientation) < 1e-9);
    }

    SECTION("up a slope that also leans: the axes are the plane's")
    {
        const auto plane = [](const Eigen::Vector3d& p) { return 1.0 + 0.1 * (p.x() - 10.0) + 0.2 * (p.y() - 20.0); };
        const Eigen::Vector3d normal = Eigen::Vector3d{ -0.1, -0.2, 1.0 }.normalized();
        for (int step = 0; step < 20; ++step)
        {
            std::vector<std::optional<double>> under;
            for (const Eigen::Vector3d& wheel : bicycle.wheel_points())
            {
                under.emplace_back(plane(wheel));
            }
            bicycle.settle(heights(under));
        }
        const model::pose& pose = bicycle.state().pose;
        CHECK_THAT(pose.position.z(), WithinAbs(plane(pose.position), 1e-9));
        CHECK((pose.orientation * Eigen::Vector3d::UnitZ() - normal).norm() < 1e-6);
        CHECK_THAT(heading_of(pose), WithinAbs(pi / 2.0, 1e-12));
        CHECK_THAT(pose.orientation.norm(), WithinAbs(1.0, 1e-12));

        // It moves along the slope: less far horizontally
        const double before = pose.position.y();
        bicycle.move({}, 1'000'000'000);
        CHECK_THAT(bicycle.state().pose.position.y() - before, WithinAbs(4.0 / std::sqrt(1.04), 1e-6));
    }

    SECTION("a wheel without ground keeps its height")
    {
        bicycle.settle(heights({ std::nullopt, std::nullopt, 1.2, 1.2 }));
        CHECK_THAT(bicycle.state().pose.position.z(), WithinAbs(1.2, 1e-12));
        CHECK((bicycle.state().pose.orientation * Eigen::Vector3d::UnitX()).z() < 0.0); // the front is lower now
        bicycle.settle({});
        CHECK_THAT(bicycle.state().pose.position.z(), WithinAbs(1.2, 1e-12));
    }
}

// ---- The delay

TEST_CASE("a delayed decision takes effect d steps late", "[driver_host][unit]")
{
    delayed<int> none{ 0, -1 };
    CHECK(none.current() == -1);
    none.push(5);
    CHECK(none.current() == 5);

    delayed<int> two{ 2, -1 };
    std::vector<int> seen;
    for (int step = 0; step < 6; ++step)
    {
        seen.push_back(two.current()); // advance
        two.push(step); // observe
    }
    // Observe 0's decision is in effect from t_2, so in advance 3's motion over (t_2, t_3]
    CHECK(seen == std::vector<int>{ -1, -1, -1, 0, 1, 2 });
    two.reset(9);
    CHECK(two.current() == 9);
    two.push(1);
    two.push(2);
    CHECK(two.current() == 9);
    two.push(3);
    CHECK(two.current() == 1);
}

// ---- The controllers

TEST_CASE("a PID adds its three terms", "[driver_host][unit]")
{
    pid controller{ { .kp = 2.0, .ki = 0.5, .kd = 0.1 } };
    CHECK_THAT(controller.update(1.0, 0.1), WithinAbs(2.0 + 0.05, 1e-12)); // no derivative yet
    CHECK_THAT(controller.update(3.0, 0.1), WithinAbs(6.0 + 0.05 + 0.15 + 0.1 * 20.0, 1e-12));
    CHECK_THAT(controller.update(3.0, 0.0), WithinAbs(6.0 + 0.2, 1e-12)); // no time passed
    controller.reset();
    CHECK_THAT(controller.update(1.0, 0.1), WithinAbs(2.05, 1e-12));
}

TEST_CASE("a PID's integral doesn't wind up at its limits", "[driver_host][unit]")
{
    pid controller{ { .kp = 1.0, .ki = 1.0, .minimum = -1.0, .maximum = 1.0 } };
    for (int step = 0; step < 1000; ++step)
    {
        CHECK(controller.update(5.0, 0.1) == 1.0);
    }
    CHECK(controller.update(-0.5, 0.1) < 0.0); // at once
    for (int step = 0; step < 1000; ++step)
    {
        controller.update(-5.0, 0.1);
    }
    CHECK(controller.update(0.5, 0.1) > -0.6);
}

TEST_CASE("pure pursuit steers along the circle to its target", "[driver_host][unit]")
{
    const model::pose vehicle = pose_at(3.0, 4.0, pi / 2.0);
    CHECK_THAT(pure_pursuit(vehicle, { 3.0, 14.0, 0.0 }, 2.7), WithinAbs(0.0, 1e-12)); // straight ahead
    // On the circle of radius 10 to the left: a quarter of it on
    CHECK_THAT(pure_pursuit(vehicle, { -7.0, 14.0, 0.0 }, 2.7), WithinAbs(std::atan(2.7 / 10.0), 1e-12));
    CHECK_THAT(pure_pursuit(vehicle, { 13.0, 14.0, 0.0 }, 2.7), WithinAbs(-std::atan(2.7 / 10.0), 1e-12));
    CHECK(pure_pursuit(vehicle, vehicle.position, 2.7) == 0.0);
}

TEST_CASE("pure pursuit converges onto a straight route from 1 m beside it", "[driver_host][unit]")
{
    auto route = route_follower::create(std::vector<Eigen::Vector3d>{ { 0.0, 0.0, 0.0 }, { 100.0, 0.0, 0.0 } });
    REQUIRE(route);
    kinematic_bicycle bicycle = bicycle_at(pose_at(0.0, 1.0), 8.0);
    double least = 1.0;
    for (int step = 0; step < 500; ++step) // 80 m
    {
        const model::pose& pose = bicycle.state().pose;
        const route_projection on = route->project(pose);
        least = std::min(least, on.lateral);
        const double steering =
            pure_pursuit(pose, route->point_at(on.arc_length + 6.0), bicycle.parameters().wheelbase);
        bicycle.move({ .steering_angle = steering }, dt_ns);
    }
    CHECK(std::abs(bicycle.state().pose.position.y()) < 0.01);
    CHECK(std::abs(heading_of(bicycle.state().pose)) < 0.01);
    CHECK(least > -0.2); // it overshoots little
}

// ---- The route

TEST_CASE("a route projects and interpolates", "[driver_host][unit]")
{
    auto route = route_follower::create(
        std::vector<Eigen::Vector3d>{
            { 0.0, 0.0, 0.0 }, { 0.0, 0.0, 0.0 }, { 10.0, 0.0, 0.0 }, { 10.0, 0.0, 3.0 }, { 10.0, 8.0, 6.0 } });
    REQUIRE(route);
    CHECK(route->points().size() == 3); // a repeated point, and one straight above its predecessor
    CHECK_THAT(route->length(), WithinAbs(20.0, 1e-12)); // 10, and 8 wide and 6 high: in 3D

    const route_projection on = route->project(pose_at(4.0, 1.5, 0.1, 7.0));
    CHECK(on.segment == 0);
    CHECK_THAT(on.arc_length, WithinAbs(4.0, 1e-12));
    CHECK_THAT(on.lateral, WithinAbs(1.5, 1e-12));
    CHECK_THAT(on.distance, WithinAbs(1.5, 1e-12));
    CHECK(on.heading == 0.0);
    const route_projection up = route->project(pose_at(10.5, 4.0, pi / 2.0));
    CHECK(up.segment == 1);
    CHECK_THAT(up.arc_length, WithinAbs(15.0, 1e-12));
    CHECK_THAT(up.lateral, WithinAbs(-0.5, 1e-12));
    CHECK((up.point - Eigen::Vector3d{ 10.0, 4.0, 3.0 }).norm() < 1e-12);
    CHECK_THAT(up.heading, WithinAbs(pi / 2.0, 1e-12));

    CHECK((route->point_at(15.0) - Eigen::Vector3d{ 10.0, 4.0, 3.0 }).norm() < 1e-12);
    CHECK((route->point_at(-2.0) - Eigen::Vector3d{ -2.0, 0.0, 0.0 }).norm() < 1e-12);
    CHECK((route->point_at(22.5) - Eigen::Vector3d{ 10.0, 10.0, 7.5 }).norm() < 1e-12);
    CHECK(route->segment_at(-1.0) == 0);
    CHECK(route->segment_at(10.0) == 1);
    CHECK(route->segment_at(99.0) == 1);

    // Past the end it stays there
    const route_projection end = route->project(pose_at(10.0, 30.0, pi / 2.0));
    CHECK_THAT(end.arc_length, WithinAbs(20.0, 1e-12));
    CHECK_THAT(end.distance, WithinAbs(22.0, 1e-12));
}

TEST_CASE("a route needs finite points that are apart", "[driver_host][unit]")
{
    using points = std::vector<Eigen::Vector3d>;
    CHECK_FALSE(route_follower::create(points{}));
    CHECK_FALSE(route_follower::create(points{ { 1.0, 1.0, 0.0 }, { 1.0, 1.0, 5.0 } }));
    CHECK_FALSE(
        route_follower::create(points{ { 1.0, 1.0, 0.0 }, { std::numeric_limits<double>::quiet_NaN(), 1.0, 5.0 } }));
}

TEST_CASE("a route's cusps split it into legs, and a projection stays within one", "[driver_host][unit]")
{
    // 30 m east, 10 m back west on the same line, and 20 m east again: a turn of 180° at x = 30 and at x = 20
    std::vector<Eigen::Vector3d> points;
    for (int x = 0; x <= 30; x += 2)
    {
        points.emplace_back(x, 0.0, 0.0);
    }
    for (int x = 28; x >= 20; x -= 2)
    {
        points.emplace_back(x, 0.0, 0.0);
    }
    for (int x = 22; x <= 40; x += 2)
    {
        points.emplace_back(x, 0.0, 0.0);
    }
    auto created = route_follower::create(points);
    REQUIRE(created);
    route_follower& route = *created;
    REQUIRE(route.cusps() == std::vector<double>{ 30.0, 40.0 });
    CHECK(route.cusps(pi).empty()); // no turn is more than 180°

    // The same place on each leg, with the vehicle facing east all along
    const model::pose here = pose_at(25.0, 0.5, 0.0);
    CHECK_THAT(route.project(here, { .from = 0.0, .to = 30.0 }).arc_length, WithinAbs(25.0, 1e-9));
    route.reset();
    const route_projection backwards = route.project(here, { .from = 30.0, .to = 40.0, .backwards = true });
    CHECK_THAT(backwards.arc_length, WithinAbs(35.0, 1e-9));
    CHECK_THAT(backwards.lateral, WithinAbs(-0.5, 1e-9)); // to the right of the westward leg
    route.reset();
    CHECK_THAT(route.project(here, { .from = 40.0 }).arc_length, WithinAbs(45.0, 1e-9));

    // Beyond a leg's end, its projection stays at the end
    route.reset();
    CHECK_THAT(route.project(pose_at(33.0, 0.0, 0.0), { .from = 0.0, .to = 30.0 }).arc_length, WithinAbs(30.0, 1e-9));
}

TEST_CASE("a route's projection stays on its leg near a U-turn", "[driver_host][unit]")
{
    // 60 m east, a half circle of 3 m radius to the left, and 60 m back west
    std::vector<Eigen::Vector3d> points{ { 0.0, 0.0, 0.0 } };
    for (int i = 0; i <= 20; ++i)
    {
        const double angle = pi * i / 20.0;
        points.emplace_back(60.0 + 3.0 * std::sin(angle), 3.0 - 3.0 * std::cos(angle), 0.0);
    }
    points.emplace_back(0.0, 6.0, 0.0);
    auto created = route_follower::create(points);
    REQUIRE(created);
    route_follower& route = *created;
    const double turn = route.length() - 120.0;

    // Where it starts is the heading's, even when the other leg is nearer
    CHECK_THAT(route.project(pose_at(30.0, 3.5, 0.0)).arc_length, WithinAbs(30.0, 1e-9));
    route.reset();
    CHECK_THAT(route.project(pose_at(30.0, 2.5, pi)).arc_length, WithinAbs(60.0 + turn + 30.0, 1e-9));

    // Once on a leg it stays there, between the legs and whatever the heading
    route.reset();
    REQUIRE(route.project(pose_at(30.0, 0.0, 0.0)).segment == 0);
    CHECK_THAT(route.project(pose_at(31.0, 4.5, 0.0)).arc_length, WithinAbs(31.0, 1e-9));
    CHECK_THAT(route.project(pose_at(32.0, 4.5, pi)).arc_length, WithinAbs(32.0, 1e-9));

    // Along the whole route, 1.4 m to its left, the arc length only grows
    route.reset();
    double last = -1.0;
    double largest_step = 0.0;
    for (double arc = 0.0; arc <= route.length(); arc += 0.25)
    {
        const std::size_t segment = route.segment_at(arc);
        const Eigen::Vector3d along = route.points()[segment + 1] - route.points()[segment];
        const double heading = std::atan2(along.y(), along.x());
        const Eigen::Vector3d at =
            route.point_at(arc) + 1.4 * Eigen::Vector3d{ -std::sin(heading), std::cos(heading), 0.0 };
        const route_projection on = route.project(pose_at(at.x(), at.y(), heading));
        CHECK(on.arc_length >= last);
        if (last >= 0.0)
        {
            largest_step = std::max(largest_step, on.arc_length - last);
        }
        last = on.arc_length;
    }
    CHECK(largest_step < 1.5);
    CHECK_THAT(last, WithinAbs(route.length(), 0.3));
}

// ---- The ground

namespace
{
    avis::runtime_configuration ground_configuration()
    {
        avis::runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 4;
        return configuration;
    }

    // The World's side of the synthetic world, and its tiles as the host would hand them out
    class library_ground_fixture
    {
    protected:
        library_ground_fixture()
        {
            cell = geo::cell_id::containing(geo::geodetic{ .latitude_deg = 49.0094, .longitude_deg = 8.4044 }, 19);
            auto frame = geo::make_run_frame(cell);
            REQUIRE(frame.has_value());
            auto created = world::world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
            REQUIRE(created.has_value());
            store = std::move(*created);
            auto pack = world_asset::world_asset_pack::open(avis::tests::synthetic_directory());
            REQUIRE(pack.has_value());
            store->open(std::move(*pack), *frame);

            const model_testing::fake_world synthetic = model_testing::make_synthetic_world();
            tiles = synthetic.ground_tiles();
            description = synthetic.description();
            REQUIRE(tiles.size() > 1);
        }

        // The generator's local origin is 162 m up, at the cell's centre
        Eigen::Vector3d local(const double x, const double y, const double height) const
        {
            return geo::geodetic_to_anchor(geo::cell_centre_geodetic(cell), cell.ancestor(geo::anchor_level)) +
                   Eigen::Vector3d{ x, y, 162.0 + height };
        }

        std::optional<model::ground_sample> world_answer(const Eigen::Vector3d& point) const
        {
            const world::geometry::ground_rule rule{ *store };
            const auto sample = rule.answer(point);
            REQUIRE(sample.has_value());
            return from_protocol(*sample);
        }

        avis::runtime runtime{ ground_configuration() };
        geo::cell_id cell;
        std::unique_ptr<world::world_store> store;
        std::vector<model::placed_tile> tiles;
        model::world_description description;
    };

    // Hands out some tiles as the corridor
    class corridor_world final : public model::world_services
    {
    public:
        avis::result<model::world_description> world_info() override
        {
            return model::world_description{};
        }

        avis::result<std::vector<std::optional<model::ground_sample>>>
            ground(const std::span<const Eigen::Vector3d>) override
        {
            return std::vector<std::optional<model::ground_sample>>{};
        }

        avis::result<std::vector<model::placed_tile>>
            ground_corridor(const std::span<const Eigen::Vector3d> polyline, const float width) override
        {
            asked_points = polyline.size();
            asked_width = width;
            return answer;
        }

        avis::result<model::route> route(std::optional<std::string_view>, bool) override
        {
            return model::route{};
        }

        avis::result<std::vector<model::placed_tile>> answer;
        std::size_t asked_points = 0;
        float asked_width = 0.0f;
    };
} // namespace

TEST_CASE_METHOD(library_ground_fixture, "the ground cache answers like the World", "[driver_host][unit]")
{
    ground_cache cache{ description };
    cache.add(tiles);
    CHECK(cache.tile_count() == tiles.size());
    cache.add(tiles);
    CHECK(cache.tile_count() == tiles.size());

    // Over the whole world and beyond it, at the road's, the kerb's and the deck's heights. The offsets keep the points
    // off the faces' edges, where the two may pick different neighbours.
    std::size_t compared = 0;
    std::size_t grounded = 0;
    std::size_t on_deck = 0;
    std::size_t different = 0;
    for (double x = -48.0137; x < 48.0; x += 0.711)
    {
        for (double y = -48.0071; y < 48.0; y += 0.737)
        {
            for (const double height : { -1.0, 0.1, 5.1, 9.0 })
            {
                const Eigen::Vector3d point = local(x, y, height);
                const auto mine = cache.ground(point);
                const auto theirs = world_answer(point);
                ++compared;
                grounded += theirs ? 1 : 0;
                on_deck += theirs && theirs->height > point.z() - height + 4.0 ? 1 : 0;
                const bool same =
                    mine.has_value() == theirs.has_value() &&
                    (!mine || (std::abs(mine->height - theirs->height) < 2e-3 && mine->class_id == theirs->class_id &&
                               mine->material == theirs->material && mine->drivable == theirs->drivable &&
                               (mine->normal - theirs->normal).norm() < 2e-2f));
                if (!same)
                {
                    ++different;
                    UNSCOPED_INFO(
                        "at " << x << ", " << y << ", " << height << ": " << (mine ? mine->height : -1.0) << " and "
                              << (theirs ? theirs->height : -1.0));
                }
            }
        }
    }
    CHECK(compared > 60'000);
    CHECK(grounded > 5'000);
    CHECK(on_deck > 50);
    CHECK(different == 0);

    // The documented places (test_world_ground.cpp)
    const auto road = cache.ground(local(-11.3, -3.3, 1.0)); // under the deck
    REQUIRE(road);
    CHECK_THAT(road->height, WithinAbs(local(0.0, 0.0, 0.0).z(), 1e-3));
    CHECK(road->drivable);
    const auto deck = cache.ground(local(-11.3, -3.3, 5.0));
    REQUIRE(deck);
    CHECK_THAT(deck->height, WithinAbs(local(0.0, 0.0, 5.0).z(), 1e-3));
    const auto sidewalk = cache.ground(local(0.3, 7.2, 0.15));
    REQUIRE(sidewalk);
    CHECK_FALSE(sidewalk->drivable);
    CHECK_FALSE(cache.ground(local(11.1, -13.2, 0.15))); // the hole
    CHECK_FALSE(cache.ground(local(3.3, -2.2, -2.1))); // the ray starts below the road
    CHECK_FALSE(cache.ground(local(3.3, -2.2, 7.5))); // and ends above it
    const std::vector<Eigen::Vector3d> two{ local(0.3, 7.2, 0.15), local(11.1, -13.2, 0.15) };
    const auto batch = cache.ground(two);
    REQUIRE(batch.size() == 2);
    CHECK(batch[0] == sidewalk);
    CHECK_FALSE(batch[1]);

    cache.clear();
    CHECK_FALSE(cache.ground(local(0.3, 7.2, 0.15)));
}

TEST_CASE_METHOD(library_ground_fixture, "the ground cache has no gaps at tile borders", "[driver_host][unit]")
{
    ground_cache cache{ description };
    cache.add(tiles);
    // Across every border between two tiles of the road, in steps far smaller than the weld moves a vertex
    std::size_t missing = 0;
    std::size_t crossed = 0;
    for (const model::placed_tile& placed : tiles)
    {
        for (const Eigen::Vector3d& corner : geo::tile_corners_ecef(placed.handle.tile))
        {
            const Eigen::Vector3d border =
                geo::anchor_frame(placed.handle.anchor).inverse().apply(corner); // anchor = run here
            for (double offset = -0.003; offset <= 0.003; offset += 0.00005)
            {
                const Eigen::Vector3d point{ border.x() + offset, local(0.0, 1.234, 0.0).y(), local(0, 0, 0.5).z() };
                if (world_answer(point))
                {
                    ++crossed;
                    missing += cache.ground(point) ? 0 : 1;
                }
            }
        }
    }
    CHECK(crossed > 100);
    CHECK(missing == 0);
}

TEST_CASE_METHOD(library_ground_fixture, "the ground cache loads corridors", "[driver_host][unit]")
{
    ground_cache cache{ description };
    corridor_world services;
    services.answer = std::vector{ tiles.front() };
    const std::vector<Eigen::Vector3d> polyline{ { 0.0, 0.0, 0.0 }, { 10.0, 0.0, 0.0 } };
    REQUIRE(cache.load(services, polyline, 6.0f));
    CHECK(services.asked_points == 2);
    CHECK(services.asked_width == 6.0f);
    CHECK(cache.tile_count() == 1);
    services.answer = tiles;
    REQUIRE(cache.load(services, polyline, 60.0f));
    CHECK(cache.tile_count() == tiles.size());

    // A tile without ground is held too; a failure adds nothing
    model::placed_tile empty = tiles.front();
    empty.handle.tile = geo::cell_id::containing(geo::geodetic{ .latitude_deg = 1.0, .longitude_deg = 1.0 }, 20);
    empty.mesh = std::make_shared<const model::tile_mesh>();
    services.answer = std::vector{ empty };
    REQUIRE(cache.load(services, polyline, 6.0f));
    CHECK(cache.tile_count() == tiles.size() + 1);
    services.answer = std::unexpected{ make_error(avis::generic_error_kind::cancelled, "gone") };
    const auto failed = cache.load(services, polyline, 6.0f);
    REQUIRE_FALSE(failed);
    CHECK(failed.error().message == "gone");
}

TEST_CASE("the ground cache bridges the weld's gap between tiles, and no wider one", "[driver_host][unit]")
{
    // Two 2 m squares side by side along x, `gap` apart at x = 0; the right one slopes up
    const auto answer_in_gap = [](const float gap, const double x, const double z)
    {
        const auto tile_of = [](const float from, const float to, const float end_height, const double longitude)
        {
            model::tile_mesh mesh{ .positions = { { from, -1.0f, 0.0f },
                                                  { to, -1.0f, end_height },
                                                  { to, 1.0f, end_height },
                                                  { from, 1.0f, 0.0f } },
                                   .indices = { 0, 1, 2, 0, 2, 3 },
                                   .face_class = { 7, 7 },
                                   .face_material = { 3, 3 },
                                   .face_filled = { 0, 0 } };
            return model::placed_tile{
                .handle = { .tile = geo::cell_id::containing(
                                geo::geodetic{ .latitude_deg = 49.0, .longitude_deg = longitude }, 20) },
                .mesh = std::make_shared<const model::tile_mesh>(std::move(mesh))
            };
        };
        ground_cache cache{ model::world_description{ .classes = { { .id = 7, .ground = true, .drivable = true } } } };
        cache.add(std::vector{ tile_of(-2.0f, -0.5f * gap, 0.0f, 8.0), tile_of(0.5f * gap, 2.0f, 1.0f, 9.0) });
        return cache.ground(Eigen::Vector3d{ x, 0.3, z });
    };
    const auto bridged = answer_in_gap(0.002f, 0.0002, 0.0);
    REQUIRE(bridged);
    CHECK(bridged->height == 0.0); // not extrapolated below the slope
    CHECK(bridged->class_id == 7);
    CHECK(bridged->material == 3);
    CHECK(bridged->drivable);
    CHECK_FALSE(answer_in_gap(0.02f, 0.0, 0.0));
    const auto slope = answer_in_gap(0.002f, 1.0, 0.0);
    REQUIRE(slope);
    CHECK_THAT(slope->height, WithinAbs(0.5, 1e-3));
    CHECK((slope->normal - Eigen::Vector3f{ -1.0f, 0.0f, 2.0f }.normalized()).norm() < 1e-3f);

    // The rule's range, in the description
    CHECK(answer_in_gap(0.002f, -1.0, 5.0));
    CHECK_FALSE(answer_in_gap(0.002f, -1.0, 5.1));
    CHECK(answer_in_gap(0.002f, -1.0, -2.0));
    CHECK_FALSE(answer_in_gap(0.002f, -1.0, -2.1));
}
