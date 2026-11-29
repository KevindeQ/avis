// ideal_gnss_imu (docs/tasks/19-world.md §19.11, docs/design/05-world.md §8.2, D-224): the specific force at rest, a
// constant-yaw-rate turn's body rates (at the vehicle's origin and off it), the WGS84 position and the compass heading,
// the warnings for a report that contradicts the poses, and seeded noise.

#include "world/sensor_bench.h"
#include "world/sensors/built_in_models.h"
#include "world/sensors/ideal_gnss_imu.h"

#include "avis/geo/frames.h"

#include <Eigen/Geometry>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace
{
    namespace protocol = network::protocol;
    namespace wh = network::protocol::world_host;
    using avis::tests::bench_step_ns;
    using avis::tests::decoded;
    using avis::tests::sensor_bench;

    constexpr double dt = static_cast<double>(bench_step_ns) * 1e-9;

    sensors::sensor_model_registry built_in_models()
    {
        sensors::sensor_model_registry registry;
        REQUIRE(sensors::add_built_in_models(registry).has_value());
        return registry;
    }

    wh::sensor_subscription gnss(std::string name = "nav", std::string parameters = {}, protocol::pose mount = {})
    {
        return { .name = std::move(name),
                 .kind = wh::sensor_kind::gnss_imu,
                 .model = "ideal_gnss_imu",
                 .mount = mount,
                 .kind_parameters = protocol::no_fields{},
                 .parameters = std::move(parameters) };
    }

    Eigen::Quaternionf yawed(const double yaw)
    {
        return Eigen::Quaternionf{ Eigen::Quaterniond{ Eigen::AngleAxisd{ yaw, Eigen::Vector3d::UnitZ() } } };
    }

    // Constant speed and yaw rate around a circle, from `start` heading east
    protocol::vehicle_state turning(
        const Eigen::Vector3d& start, const std::uint64_t step, const double speed = 10.0, const double yaw_rate = 0.5)
    {
        const double yaw = yaw_rate * dt * static_cast<double>(step);
        const double radius = speed / yaw_rate;
        protocol::vehicle_state state;
        state.pose.position = start + radius * Eigen::Vector3d{ std::sin(yaw), 1.0 - std::cos(yaw), 0.0 };
        state.pose.orientation = yawed(yaw);
        state.linear_velocity = { speed, 0.0, 0.0 };
        state.angular_velocity = { 0.0, 0.0, yaw_rate };
        state.acceleration = { 0.0, speed * yaw_rate, 0.0 };
        state.speed = speed;
        return state;
    }

    void check_near(const Eigen::Vector3d& value, const Eigen::Vector3d& expected, const double tolerance)
    {
        CAPTURE(value.transpose(), expected.transpose());
        CHECK((value - expected).norm() <= tolerance);
    }

    // One sensor's records and markers over states
    struct recording
    {
        std::vector<wh::gnss_imu_record> records;
        std::vector<std::vector<protocol::timeline_event_entry>> events; // per step
    };

    template<typename Drive>
    recording record(sensor_bench& bench, const wh::sensor_subscription& sensor, const std::uint64_t steps, Drive drive)
    {
        (void)bench.subscribe({ sensor });
        auto producer = bench.producer();
        REQUIRE(producer.has_value());
        recording recorded;
        for (std::uint64_t k = 0; k < steps; ++k)
        {
            auto step = (*producer)->produce(bench.state(k, drive(k)));
            REQUIRE(step.has_value());
            REQUIRE(step->samples.size() == 1);
            recorded.records.push_back(decoded<wh::gnss_imu_record>(step->samples[0]));
            recorded.events.push_back(std::move(step->events));
        }
        return recorded;
    }
} // namespace

TEST_CASE("ideal_gnss_imu at rest", "[world][unit]")
{
    const auto models = built_in_models();
    sensor_bench bench{ models };
    const recording level = record(
        bench,
        gnss(),
        2,
        [&](std::uint64_t)
        {
            protocol::vehicle_state state;
            state.pose.position = bench.road();
            return state;
        });
    const wh::gnss_imu_record& r = level.records[1];
    // The run frame's z is up at the anchor, some 250 m away: 4e-5 rad off
    check_near(r.specific_force, { 0.0, 0.0, 9.81 }, 1e-3);
    check_near(r.angular_rate, Eigen::Vector3d::Zero(), 1e-12);
    check_near(r.velocity, Eigen::Vector3d::Zero(), 1e-12);
    check_near(r.position_run, bench.road(), 1e-9);
    CHECK_THAT(r.heading, WithinAbs(std::numbers::pi / 2.0, 1e-3)); // facing east
    CHECK(r.fix_type == wh::gnss_fix_type::rtk_fixed);
    CHECK(r.position_accuracy == Eigen::Vector3f::Zero());
    CHECK_FALSE(r.raw_imu.has_value());
    CHECK(r.header.status == wh::sample_status::ok);

    // WGS84 and back
    const geo::geodetic place{ .latitude_deg = r.position_wgs84.x(),
                               .longitude_deg = r.position_wgs84.y(),
                               .height_m = r.position_wgs84.z() };
    check_near(geo::geodetic_to_anchor(place, bench.frame().anchor), bench.road(), 1e-4);
    CHECK_THAT(place.latitude_deg, WithinAbs(49.0094, 0.005));
    CHECK_THAT(place.longitude_deg, WithinAbs(8.4044, 0.005));
    CHECK_THAT(place.height_m, WithinAbs(162.0, 0.1)); // ellipsoidal

    // Nose up by 30°: gravity's reaction has a part along the x axis
    const double pitch = std::numbers::pi / 6.0;
    const recording pitched = record(
        bench,
        gnss(),
        1,
        [&](std::uint64_t)
        {
            protocol::vehicle_state state;
            state.pose.position = bench.road();
            state.pose.orientation =
                Eigen::Quaternionf{ Eigen::Quaterniond{ Eigen::AngleAxisd{ -pitch, Eigen::Vector3d::UnitY() } } };
            return state;
        });
    check_near(pitched.records[0].specific_force, { 9.81 * std::sin(pitch), 0.0, 9.81 * std::cos(pitch) }, 1e-3);
}

TEST_CASE("ideal_gnss_imu in a constant-yaw-rate turn", "[world][unit]")
{
    const auto models = built_in_models();
    sensor_bench bench{ models };
    const auto drive = [&](const std::uint64_t k) { return turning(bench.road(), k); };

    const recording centre = record(bench, gnss(), 100, drive);
    for (std::size_t k = 0; k < centre.records.size(); ++k)
    {
        const wh::gnss_imu_record& r = centre.records[k];
        const double yaw = 0.5 * dt * static_cast<double>(k);
        check_near(r.angular_rate, { 0.0, 0.0, 0.5 }, 1e-6);
        check_near(r.specific_force, { 0.0, 5.0, 9.81 }, 2e-3);
        check_near(r.velocity, { 10.0 * std::cos(yaw), 10.0 * std::sin(yaw), 0.0 }, 1e-5);
        CHECK(centre.events[k].empty());
    }
    // A yaw of 0.99 rad counter-clockwise from east
    CHECK_THAT(centre.records.back().heading, WithinAbs(std::numbers::pi / 2.0 - 0.99, 1e-3));

    // 2 m ahead of the origin, its x axis to the left
    const recording mounted = record(
        bench,
        gnss("nav", {}, { .position = { 2.0, 0.0, 0.0 }, .orientation = yawed(std::numbers::pi / 2.0) }),
        3,
        drive);
    const wh::gnss_imu_record& first = mounted.records[0];
    check_near(first.position_run, bench.road() + Eigen::Vector3d{ 2.0, 0.0, 0.0 }, 1e-9);
    check_near(first.velocity, { 10.0, 1.0, 0.0 }, 1e-5);
    // In the vehicle frame 5 m/s² to the left and 0.5 m/s² back (ω² r): along the sensor's x and y axes
    check_near(first.specific_force, { 5.0, 0.5, 9.81 }, 2e-3);
    check_near(mounted.records[2].specific_force, { 5.0, 0.5, 9.81 }, 2e-3);
    check_near(first.angular_rate, { 0.0, 0.0, 0.5 }, 1e-6);
    CHECK_THAT(first.heading, WithinAbs(0.0, 1e-3) || WithinAbs(2.0 * std::numbers::pi, 1e-3));
    check_near(first.header.sensor_pose.position, first.position_run, 1e-12);

    // Spinning up at 1 rad/s² around the origin adds 2 m/s² to the left
    const recording spinning = record(
        bench,
        gnss("nav", {}, { .position = { 2.0, 0.0, 0.0 } }),
        2,
        [&](const std::uint64_t k)
        {
            const double t = static_cast<double>(k) * dt;
            protocol::vehicle_state state;
            state.pose.position = bench.road();
            state.pose.orientation = yawed(0.5 * t * t);
            state.angular_velocity = { 0.0, 0.0, t };
            return state;
        });
    check_near(spinning.records[1].specific_force, { -2.0 * dt * dt, 2.0, 9.81 }, 2e-3);
}

TEST_CASE("ideal_gnss_imu's north and up are the sensor's own", "[world][unit]")
{
    const auto models = built_in_models();
    sensor_bench bench{ models };
    // 9 km east of the anchor a meridian is 1.6 mrad off the run frame's y axis
    const geo::geodetic place = geo::anchor_to_geodetic({ 9000.0, 0.0, 100.0 }, bench.frame().anchor);
    geo::geodetic north = place;
    north.latitude_deg += 1e-3;
    geo::geodetic above = place;
    above.height_m += 100.0;
    const Eigen::Vector3d here = geo::geodetic_to_anchor(place, bench.frame().anchor);
    const Eigen::Vector3d northwards = geo::geodetic_to_anchor(north, bench.frame().anchor) - here;
    const Eigen::Vector3d up = (geo::geodetic_to_anchor(above, bench.frame().anchor) - here).normalized();
    REQUIRE(std::abs(northwards.x() / northwards.y()) > 1e-3);

    const recording recorded = record(
        bench,
        gnss(),
        1,
        [&](std::uint64_t)
        {
            protocol::vehicle_state state;
            state.pose.position = here;
            state.pose.orientation = yawed(std::atan2(northwards.y(), northwards.x()));
            return state;
        });
    const wh::gnss_imu_record& r = recorded.records[0];
    CHECK_THAT(std::sin(r.heading), WithinAbs(0.0, 1e-5));
    CHECK(std::cos(r.heading) > 0.0);
    check_near(r.attitude * r.specific_force, 9.81 * up, 1e-6);
}

TEST_CASE("ideal_gnss_imu warns when the report contradicts the poses", "[world][unit]")
{
    const auto models = built_in_models();
    sensor_bench bench{ models };

    // 10 m/s east; from step 3 to step 5 it reports 3 m/s, and again at step 8
    const recording recorded = record(
        bench,
        gnss(),
        10,
        [&](const std::uint64_t k)
        {
            protocol::vehicle_state state;
            state.pose.position = bench.road() + Eigen::Vector3d{ 10.0 * dt * static_cast<double>(k), 0.0, 0.0 };
            state.linear_velocity = { (k >= 3 && k <= 5) || k >= 8 ? 3.0 : 10.0, 0.0, 0.0 };
            return state;
        });
    const auto velocity_warnings = [](const std::vector<protocol::timeline_event_entry>& events)
    {
        return std::ranges::count_if(
            events,
            [](const protocol::timeline_event_entry& e)
            {
                return e.kind == protocol::timeline_event_kind::warning && e.name == "nav" && e.host_id == "host-a" &&
                       e.message.contains("linear_velocity");
            });
    };
    // Both ends of a step must disagree: step 2→3 could have been driven at either speed
    const std::vector<std::ptrdiff_t> expected{ 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    for (std::size_t k = 0; k < expected.size(); ++k)
    {
        CAPTURE(k);
        CHECK(velocity_warnings(recorded.events[k]) == expected[k]);
    }
    CHECK_THAT(recorded.events[4][0].message, ContainsSubstring("7.000 m/s"));
    // Reported, not corrected
    check_near(recorded.records[4].velocity, { 3.0, 0.0, 0.0 }, 1e-6);
    CHECK(recorded.records[4].header.status == wh::sample_status::ok);

    const protocol::vehicle_state before = turning(bench.road(), 1);
    protocol::vehicle_state after = turning(bench.road(), 2);
    auto at = [](protocol::vehicle_state state, const std::uint64_t k)
    {
        state.simulation_time_ns = static_cast<std::int64_t>(k) * bench_step_ns;
        return state;
    };
    const auto compare = [&] { return sensors::compare_motion(at(before, 1), at(after, 2), bench_step_ns); };
    REQUIRE(compare().has_value());
    CHECK(compare()->velocity_mps < 0.05);
    CHECK(compare()->yaw_rate_radps < 1e-3);
    CHECK(compare()->acceleration_mps2 < 0.05);

    SECTION("a turn the rate doesn't report")
    {
        protocol::vehicle_state still = before;
        still.angular_velocity = after.angular_velocity = Eigen::Vector3d::Zero();
        const auto found = sensors::compare_motion(at(still, 1), at(after, 2), bench_step_ns);
        REQUIRE(found.has_value());
        CHECK_THAT(found->yaw_rate_radps, WithinAbs(0.5, 1e-3));
        CHECK(found->yaw_rate_radps > sensors::yaw_rate_tolerance_radps);
    }
    SECTION("an acceleration the velocities don't have")
    {
        protocol::vehicle_state still = before;
        still.acceleration = after.acceleration = Eigen::Vector3d::Zero();
        const auto found = sensors::compare_motion(at(still, 1), at(after, 2), bench_step_ns);
        REQUIRE(found.has_value());
        CHECK_THAT(found->acceleration_mps2, WithinAbs(5.0, 0.05));
        CHECK(found->acceleration_mps2 > sensors::acceleration_tolerance_mps2);
    }
    SECTION("no motion to compare")
    {
        after.discontinuity = true;
        CHECK_FALSE(compare().has_value());
        after.discontinuity = false;
        CHECK_FALSE(sensors::compare_motion(at(before, 1), at(after, 3), bench_step_ns).has_value());
    }
}

TEST_CASE("ideal_gnss_imu's noise depends on the sensor's seed and the step only", "[world][unit]")
{
    const auto models = built_in_models();
    sensor_bench bench{ models };
    const std::string noisy = R"(fix_type: rtk_float
noise: { position_horizontal: 0.5, position_vertical: 1.0, velocity: 0.1, attitude: 0.01, heading: 0.02, angular_rate: 0.03, specific_force: 0.2 }
)";
    constexpr std::uint64_t steps = 400;
    const auto drive = [&](const std::uint64_t k) { return turning(bench.road(), k); };
    const recording truth = record(bench, gnss(), steps, drive);
    const recording first = record(bench, gnss("nav", noisy), steps, drive);
    const recording again = record(bench, gnss("nav", noisy), steps, drive);
    const recording other = record(bench, gnss("nav-2", noisy), steps, drive);

    double sum = 0.0;
    double squares = 0.0;
    double vertical_squares = 0.0;
    for (std::size_t k = 0; k < steps; ++k)
    {
        CHECK(first.records[k].position_run == again.records[k].position_run);
        CHECK(first.records[k].specific_force == again.records[k].specific_force);
        CHECK(first.records[k].heading == again.records[k].heading);
        CHECK(first.records[k].position_run != other.records[k].position_run);
        CHECK(first.records[k].specific_force != other.records[k].specific_force);
        const Eigen::Vector3d error = first.records[k].position_run - truth.records[k].position_run;
        sum += error.x();
        squares += error.x() * error.x();
        vertical_squares += error.z() * error.z();
    }
    const auto n = static_cast<double>(steps);
    CHECK_THAT(sum / n, WithinAbs(0.0, 0.1));
    CHECK_THAT(std::sqrt(squares / n), WithinAbs(0.5, 0.08));
    CHECK_THAT(std::sqrt(vertical_squares / n), WithinAbs(1.0, 0.16));
    CHECK(first.records[0].position_accuracy == Eigen::Vector3f{ 0.5F, 0.5F, 1.0F });
    CHECK(first.records[0].heading_accuracy == 0.02F);
    CHECK(first.records[0].fix_type == wh::gnss_fix_type::rtk_float);

    // Another σ leaves the other values' noise alone, and a step's noise doesn't need the steps before it
    const recording quieter = record(bench, gnss("nav", "noise: { specific_force: 0.2 }\n"), 3, drive);
    CHECK(quieter.records[2].specific_force == first.records[2].specific_force);
    CHECK(quieter.records[2].position_run == truth.records[2].position_run);
    (void)bench.subscribe({ gnss("nav", noisy) });
    auto late = bench.producer();
    REQUIRE(late.has_value());
    auto step = (*late)->produce(bench.state(7, drive(7)));
    REQUIRE(step.has_value());
    CHECK(decoded<wh::gnss_imu_record>(step->samples[0]).position_run == first.records[7].position_run);
}
