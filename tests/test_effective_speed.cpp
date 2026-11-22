// The effective speed (docs/tasks/14-simulation-core.md §14.4), driven by a fake wall clock

#include "avis/simulation/effective_speed.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>

using namespace avis::simulation;
using namespace std::chrono_literals;

namespace
{
    const wall_time_point wall_origin = wall_time_point{} + 1h;

    constexpr time_scale one_x = time_scale::ratio(1, 1);

    // Commits steps first..first+count-1, one every `interval` from `start`, checking s_effective <= s for a finite
    // scale after each. Returns the wall time of the last commit.
    wall_time_point commit_every(
        effective_speed& speed,
        const time_scale scale,
        const step_index first,
        const int count,
        const std::chrono::nanoseconds interval,
        const wall_time_point start)
    {
        wall_time_point now = start;
        for (int i = 0; i < count; ++i)
        {
            now = start + interval * i;
            speed.on_commit(first + static_cast<step_index>(i), now, scale);
            if (!scale.is_max())
            {
                CHECK(speed.value(scale) <= scale.to_double());
            }
        }
        return now;
    }
} // namespace

TEST_CASE("effective_speed: before any sample, the value is the scale", "[simulation][unit]")
{
    effective_speed speed{ 20ms };
    CHECK(speed.value(one_x) == 1.0);
    CHECK(speed.value(time_scale::ratio(1, 4)) == 0.25);
    CHECK(speed.value(time_scale::ratio(10, 1)) == 10.0);
    CHECK(speed.value(time_scale::max()) == 1.0); // no round trip yet
    CHECK_FALSE(speed.average());

    // The first commit after start only records its wall time
    speed.on_commit(0, wall_origin, one_x);
    CHECK_FALSE(speed.average());
    CHECK(speed.value(one_x) == 1.0);

    speed.on_commit(1, wall_origin + 20ms, one_x);
    REQUIRE(speed.average());
    CHECK(*speed.average() == Catch::Approx(1.0));
}

TEST_CASE("effective_speed: at 1x with commits every 20 ms it converges to 1", "[simulation][unit]")
{
    effective_speed speed{ 20ms };
    commit_every(speed, one_x, 0, 41, 20ms, wall_origin);
    REQUIRE(speed.average());
    CHECK(std::abs(speed.value(one_x) - 1.0) < 0.01);
}

TEST_CASE("effective_speed: at 1x with commits every 40 ms it converges to 0.5", "[simulation][unit]")
{
    effective_speed speed{ 20ms };
    commit_every(speed, one_x, 0, 41, 40ms, wall_origin); // 40 samples
    CHECK(std::abs(speed.value(one_x) - 0.5) < 0.005);

    // The first sample starts the average at s: ema = 1 + (0.5 - 1) / 8
    effective_speed fresh{ 20ms };
    fresh.on_commit(0, wall_origin, one_x);
    fresh.on_commit(1, wall_origin + 40ms, one_x);
    CHECK(fresh.value(one_x) == Catch::Approx(1.0 - 0.5 / 8.0));
}

TEST_CASE("effective_speed: it never exceeds a finite scale", "[simulation][unit]")
{
    SECTION("commits faster than the scale")
    {
        const time_scale half = time_scale::ratio(1, 2);
        effective_speed speed{ 20ms };
        commit_every(speed, half, 0, 100, 10ms, wall_origin); // r = 2
        REQUIRE(speed.average());
        CHECK(*speed.average() > 1.9);
        CHECK(speed.value(half) == 0.5);
    }
    SECTION("2x with commits at 1x")
    {
        const time_scale two_x = time_scale::ratio(2, 1);
        effective_speed speed{ 20ms };
        commit_every(speed, two_x, 0, 60, 20ms, wall_origin);
        CHECK(std::abs(speed.value(two_x) - 1.0) < 0.01);
    }
}

TEST_CASE("effective_speed: the interval spanning a pause isn't sampled", "[simulation][unit]")
{
    effective_speed speed{ 20ms };
    const wall_time_point last = commit_every(speed, one_x, 0, 41, 20ms, wall_origin);
    const double before = *speed.average();

    speed.on_pause();
    CHECK(speed.paused());
    // Single steps while paused are neither sampled nor recorded
    speed.on_commit(41, last + 2s, one_x);
    speed.on_commit(42, last + 5s, one_x);
    CHECK(*speed.average() == before);

    speed.on_resume();
    CHECK_FALSE(speed.paused());
    // A 10 s pause: the first commit after resume only records
    speed.on_commit(43, last + 10s, one_x);
    CHECK(*speed.average() == before);
    CHECK(speed.value(one_x) > 0.99);

    // Then sampling goes on
    speed.on_commit(44, last + 10s + 40ms, one_x);
    CHECK(*speed.average() == Catch::Approx(before + (0.5 - before) / 8.0));
}

TEST_CASE("effective_speed: max converges to the commit rate", "[simulation][unit]")
{
    const time_scale max = time_scale::max();

    SECTION("commits every 5 ms at a 20 ms timestep give 4")
    {
        effective_speed speed{ 20ms };
        speed.on_first_commit_round_trip(5ms);
        CHECK(speed.value(max) == Catch::Approx(4.0));
        commit_every(speed, max, 0, 41, 5ms, wall_origin);
        CHECK(std::abs(speed.value(max) - 4.0) < 0.04);
    }
    SECTION("the first round trip seeds the average")
    {
        effective_speed speed{ 20ms };
        speed.on_first_commit_round_trip(10ms); // 2
        speed.on_commit(0, wall_origin, max);
        speed.on_commit(1, wall_origin + 5ms, max); // 4
        CHECK(speed.value(max) == Catch::Approx(2.0 + (4.0 - 2.0) / 8.0));
    }
    SECTION("without a round trip, the first sample is the start")
    {
        effective_speed speed{ 20ms };
        speed.on_commit(0, wall_origin, max);
        speed.on_commit(1, wall_origin + 5ms, max);
        CHECK(speed.value(max) == Catch::Approx(4.0));
    }
    SECTION("a round trip <= 0 is ignored")
    {
        effective_speed speed{ 20ms };
        speed.on_first_commit_round_trip(0ns);
        speed.on_first_commit_round_trip(-5ms);
        CHECK(speed.value(max) == 1.0);
    }
}

TEST_CASE("effective_speed: samples count the steps between commits", "[simulation][unit]")
{
    effective_speed speed{ 20ms };
    speed.on_commit(1, wall_origin, one_x);
    speed.on_commit(3, wall_origin + 40ms, one_x); // two steps in 40 ms: 1
    CHECK(*speed.average() == Catch::Approx(1.0));

    // A step that isn't after the last, or a wall time that isn't later, only records
    effective_speed other{ 20ms };
    other.on_commit(5, wall_origin, one_x);
    other.on_commit(5, wall_origin + 20ms, one_x);
    CHECK_FALSE(other.average());
    other.on_commit(6, wall_origin + 20ms, one_x);
    CHECK_FALSE(other.average());
    other.on_commit(7, wall_origin + 60ms, one_x); // since step 6 at +20 ms: 0.5
    CHECK(*other.average() == Catch::Approx(1.0 + (0.5 - 1.0) / 8.0));
}

TEST_CASE("effective_speed: reset is a new start", "[simulation][unit]")
{
    effective_speed speed{ 20ms };
    speed.on_first_commit_round_trip(5ms);
    commit_every(speed, one_x, 0, 10, 40ms, wall_origin);
    speed.on_pause();
    speed.reset();
    CHECK_FALSE(speed.average());
    CHECK_FALSE(speed.paused());
    CHECK(speed.value(time_scale::max()) == 1.0);
    speed.on_commit(10, wall_origin + 10s, one_x);
    CHECK_FALSE(speed.average());
}
