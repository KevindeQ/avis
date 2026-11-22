// The pacing of step requests (docs/tasks/14-simulation-core.md §14.3), driven by a fake wall clock

#include "avis/simulation/step_pacer.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

using namespace avis::simulation;
using namespace std::chrono_literals;

namespace
{
    // An arbitrary origin for the fake wall clock, away from the epoch
    const wall_time_point wall_origin = wall_time_point{} + 1h;

    // Sends and commits step 0 (the tick controller does it after the load), then resumes at wall_origin
    step_pacer running_pacer(const simulation_duration delta_time, const time_scale scale)
    {
        step_pacer pacer{ delta_time, scale };
        REQUIRE(pacer.next_step() == 0);
        pacer.on_step_sent();
        pacer.on_step_committed(0);
        pacer.resume(wall_origin);
        return pacer;
    }

    // The clamp: t_{k_c+1}, or t_{k_c+2} while a step is in flight
    simulation_duration clamp_of(const step_pacer& pacer)
    {
        return time_of_step(pacer.next_step() + (pacer.in_flight() ? 1 : 0), pacer.delta_time());
    }

    // Runs from wall_origin to wall_origin + duration in ticks of `tick`, in the simulation loop's order (03 §4.2):
    // advance, then the commits that arrived, then send when due. Each step is committed `latency` after it's sent
    // (0: in the same tick). Returns the wall times at which steps were sent.
    std::vector<wall_time_point> run(step_pacer& pacer,
        const std::chrono::nanoseconds duration,
        const std::chrono::nanoseconds tick,
        const std::chrono::nanoseconds latency = 0ns)
    {
        std::vector<wall_time_point> sent;
        std::optional<wall_time_point> commit_at;
        for (wall_time_point now = wall_origin + tick; now <= wall_origin + duration; now += tick)
        {
            pacer.advance(now);
            CHECK(pacer.target_time() <= clamp_of(pacer));
            if (commit_at && now >= *commit_at)
            {
                pacer.on_step_committed(pacer.next_step());
                commit_at.reset();
                CHECK(pacer.target_time() <= clamp_of(pacer));
            }
            if (pacer.due())
            {
                REQUIRE_FALSE(pacer.in_flight());
                pacer.on_step_sent();
                sent.push_back(now);
                if (latency == 0ns)
                {
                    pacer.on_step_committed(pacer.next_step());
                }
                else
                {
                    commit_at = now + latency;
                }
            }
        }
        return sent;
    }

    // The intervals between consecutive send times
    std::vector<std::chrono::nanoseconds> intervals(const std::vector<wall_time_point>& sent)
    {
        std::vector<std::chrono::nanoseconds> result;
        for (std::size_t i = 1; i < sent.size(); ++i)
        {
            result.push_back(sent[i] - sent[i - 1]);
        }
        return result;
    }

    bool all_equal(const std::vector<std::chrono::nanoseconds>& values, const std::chrono::nanoseconds expected)
    {
        for (const auto value : values)
        {
            if (value != expected)
            {
                return false;
            }
        }
        return true;
    }
} // namespace

TEST_CASE("time scale: the listed scales and from_double", "[simulation][unit]")
{
    STATIC_REQUIRE(finite_time_scales.size() == 7);
    CHECK(finite_time_scales[0].to_double() == 0.1);
    CHECK(finite_time_scales[3] == time_scale::ratio(1, 1));
    CHECK(time_scale::ratio(2, 4) == time_scale::ratio(1, 2));
    CHECK_FALSE(time_scale::max() == time_scale::ratio(1, 1));
    CHECK(time_scale::max() == time_scale::max());
    CHECK(std::isinf(time_scale::max().to_double()));

    for (const time_scale scale : finite_time_scales)
    {
        const auto mapped = time_scale::from_double(scale.to_double());
        REQUIRE(mapped.has_value());
        CHECK(*mapped == scale);
    }

    // The nearest by ratio
    CHECK(*time_scale::from_double(0.3) == time_scale::ratio(1, 4));
    CHECK(*time_scale::from_double(0.75) == time_scale::ratio(1, 1));
    CHECK(*time_scale::from_double(3.0) == time_scale::ratio(4, 1));
    CHECK(*time_scale::from_double(7.0) == time_scale::ratio(10, 1));
    CHECK(*time_scale::from_double(std::numeric_limits<double>::infinity()) == time_scale::max());

    // Outside the list's range
    for (const double value :
        { 0.05, 11.0, 0.0, -1.0, std::numeric_limits<double>::quiet_NaN(), -std::numeric_limits<double>::infinity() })
    {
        CAPTURE(value);
        const auto mapped = time_scale::from_double(value);
        REQUIRE_FALSE(mapped.has_value());
        CHECK(mapped.error().code == static_cast<std::int32_t>(avis::generic_error_kind::invalid_configuration));
    }
}

TEST_CASE("step pacer: starts paused, with step 0 next", "[simulation][unit]")
{
    step_pacer pacer{ 20ms };
    CHECK(pacer.paused());
    CHECK_FALSE(pacer.due());
    CHECK(pacer.next_step() == 0);
    CHECK_FALSE(pacer.committed_step().has_value());
    CHECK(pacer.target_time() == 0ns);
    CHECK(pacer.scale() == time_scale::ratio(1, 1));
    CHECK_FALSE(pacer.next_due_wall_time(wall_origin).has_value());

    pacer.advance(wall_origin + 10s);
    CHECK(pacer.target_time() == 0ns);
}

TEST_CASE("step pacer: 1x with instant commits sends a step every 20 ms", "[simulation][unit]")
{
    step_pacer pacer = running_pacer(20ms, time_scale::ratio(1, 1));
    const auto sent = run(pacer, 10s, 1ms);

    CHECK(sent.size() >= 499);
    CHECK(sent.size() <= 501);
    CHECK(sent.front() == wall_origin + 20ms);
    CHECK(all_equal(intervals(sent), 20ms));
    CHECK(pacer.committed_step() == sent.size());
}

TEST_CASE("step pacer: the scale sets the interval", "[simulation][unit]")
{
    SECTION("0.5x: every 40 ms")
    {
        step_pacer pacer = running_pacer(20ms, time_scale::ratio(1, 2));
        const auto sent = run(pacer, 2s, 1ms);
        CHECK(sent.size() == 50);
        CHECK(all_equal(intervals(sent), 40ms));
    }

    SECTION("10x: every 2 ms")
    {
        step_pacer pacer = running_pacer(20ms, time_scale::ratio(10, 1));
        const auto sent = run(pacer, 1s, 100us);
        CHECK(sent.size() == 500);
        CHECK(all_equal(intervals(sent), 2ms));
    }

    SECTION("0.1x: every 200 ms")
    {
        step_pacer pacer = running_pacer(20ms, time_scale::ratio(1, 10));
        const auto sent = run(pacer, 2s, 1ms);
        CHECK(sent.size() == 10);
        CHECK(all_equal(intervals(sent), 200ms));
    }

    SECTION("max: a step is due right after each commit")
    {
        step_pacer pacer = running_pacer(20ms, time_scale::max());
        CHECK(pacer.due());
        for (step_index k = 1; k <= 100; ++k)
        {
            REQUIRE(pacer.due());
            CHECK(pacer.next_due_wall_time(wall_origin) == wall_origin);
            pacer.on_step_sent();
            CHECK_FALSE(pacer.due());
            CHECK_FALSE(pacer.next_due_wall_time(wall_origin).has_value());
            pacer.on_step_committed(k);
        }
        CHECK(pacer.committed_step() == 100);

        // T follows the commits, so a finite scale picks up from the committed time
        CHECK(pacer.target_time() == time_of_step(100, 20ms));
    }
}

TEST_CASE("step pacer: silent slowdown, with no catch-up burst", "[simulation][unit]")
{
    step_pacer pacer = running_pacer(20ms, time_scale::ratio(1, 1));

    // Commits take 100 ms: one step per 100 ms. T clamps one step past the in-flight one, so each commit finds the
    // next step due.
    const auto slow = run(pacer, 1s, 1ms, 100ms);
    CHECK(slow.size() == 10);
    CHECK(slow.front() == wall_origin + 20ms);
    CHECK(all_equal(intervals(slow), 100ms));

    // The 10th step (sent at 920 ms) commits at 1020 ms, and from then on commits are instant. The step that waited
    // goes at once, and the next one is due 20 ms after its commit: one step, not a burst, then every 20 ms.
    REQUIRE(pacer.in_flight());
    const wall_time_point commit_time = slow.back() + 100ms;
    pacer.advance(commit_time);
    CHECK(pacer.target_time() == clamp_of(pacer));
    pacer.on_step_committed(pacer.next_step());
    REQUIRE(pacer.due());
    pacer.on_step_sent();
    pacer.on_step_committed(pacer.next_step());
    CHECK_FALSE(pacer.due());
    CHECK(pacer.next_due_wall_time(commit_time) == commit_time + 20ms);

    std::vector<wall_time_point> fast;
    for (wall_time_point now = commit_time + 1ms; now <= commit_time + 200ms; now += 1ms)
    {
        pacer.advance(now);
        if (pacer.due())
        {
            pacer.on_step_sent();
            pacer.on_step_committed(pacer.next_step());
            fast.push_back(now);
        }
    }
    REQUIRE(fast.size() == 10);
    CHECK(fast.front() == commit_time + 20ms);
    CHECK(all_equal(intervals(fast), 20ms));
}

TEST_CASE("step pacer: a World faster than delta time / s keeps the full speed", "[simulation][unit]")
{
    // Commits take 15 ms at 1x with delta time 20 ms: the World's time on a step counts towards the next one
    step_pacer pacer = running_pacer(20ms, time_scale::ratio(1, 1));
    const auto sent = run(pacer, 1s, 1ms, 15ms);
    CHECK(sent.size() == 50);
    CHECK(all_equal(intervals(sent), 20ms));
}

TEST_CASE("step pacer: a pause doesn't advance T", "[simulation][unit]")
{
    step_pacer pacer = running_pacer(20ms, time_scale::ratio(1, 1));
    const auto sent = run(pacer, 100ms, 1ms);
    REQUIRE(sent.size() == 5);

    const simulation_duration before = pacer.target_time();
    CHECK(before == 100ms);

    pacer.advance(wall_origin + 110ms);
    const simulation_duration at_pause = pacer.target_time();
    CHECK(at_pause == 110ms);
    pacer.pause();
    CHECK_FALSE(pacer.due());
    CHECK_FALSE(pacer.next_due_wall_time(wall_origin + 110ms).has_value());

    pacer.advance(wall_origin + 5s);
    CHECK(pacer.target_time() == at_pause);
    CHECK_FALSE(pacer.due());

    // Resumed 5 s later: T picks up where it stopped, so the next step is due 10 ms of wall time after the resume
    const wall_time_point resumed = wall_origin + 5s + 110ms;
    pacer.resume(resumed);
    pacer.advance(resumed + 1ms);
    CHECK(pacer.target_time() == at_pause + 1ms);
    CHECK(pacer.next_due_wall_time(resumed + 1ms) == resumed + 10ms);
    CHECK_FALSE(pacer.due());
    pacer.advance(resumed + 10ms);
    CHECK(pacer.due());
}

TEST_CASE("step pacer: a single step while paused", "[simulation][unit]")
{
    step_pacer pacer = running_pacer(20ms, time_scale::ratio(1, 1));
    run(pacer, 50ms, 1ms); // steps 1 and 2 committed, T = 50 ms
    REQUIRE(pacer.committed_step() == 2);
    pacer.pause();
    const simulation_duration at_pause = pacer.target_time();
    CHECK(at_pause == 50ms);

    pacer.request_single_step();
    CHECK(pacer.single_step_pending());
    CHECK(pacer.due());
    CHECK(pacer.next_due_wall_time(wall_origin + 1s) == wall_origin + 1s);

    pacer.on_step_sent();
    CHECK_FALSE(pacer.single_step_pending());
    CHECK_FALSE(pacer.due());
    pacer.advance(wall_origin + 2s);
    CHECK(pacer.target_time() == at_pause);

    // Step 3 at t = 60 ms: T is raised to the committed time and stays within the clamp
    pacer.on_step_committed(3);
    CHECK(pacer.target_time() == 60ms);
    CHECK(pacer.target_time() <= time_of_step(pacer.next_step(), 20ms));
    CHECK_FALSE(pacer.due());
    CHECK_FALSE(pacer.next_due_wall_time(wall_origin + 2s).has_value());

    // Resuming then waits one full delta time for step 4
    pacer.resume(wall_origin + 3s);
    CHECK(pacer.next_due_wall_time(wall_origin + 3s) == wall_origin + 3s + 20ms);
}

TEST_CASE("step pacer: a failed step clears in_flight with T still clamped", "[simulation][unit]")
{
    step_pacer pacer = running_pacer(20ms, time_scale::ratio(1, 1));
    pacer.advance(wall_origin + 20ms);
    REQUIRE(pacer.due());
    pacer.on_step_sent();

    // In flight, T can reach the step after it, and the failure brings it back
    pacer.advance(wall_origin + 500ms);
    CHECK(pacer.target_time() == 40ms);
    pacer.on_step_failed();
    CHECK_FALSE(pacer.in_flight());
    CHECK(pacer.next_step() == 1);
    CHECK(pacer.target_time() == 20ms);
    CHECK(pacer.due()); // the step can be retried
}

TEST_CASE("step pacer: next_due_wall_time is exact", "[simulation][unit]")
{
    for (const time_scale scale : { time_scale::ratio(1, 1), time_scale::ratio(1, 4), time_scale::ratio(1, 10) })
    {
        CAPTURE(scale.to_double());
        step_pacer pacer = running_pacer(20ms, scale);
        const auto interval = std::chrono::nanoseconds{ 20'000'000 * scale.denominator / scale.numerator };

        // From several starting phases, including advances at odd nanoseconds that leave a remainder
        wall_time_point now = wall_origin;
        for (int i = 0; i < 20; ++i)
        {
            now += std::chrono::nanoseconds{ 1 + 7'777 * i };
            pacer.advance(now);

            const auto due_at = pacer.next_due_wall_time(now);
            REQUIRE(due_at.has_value());
            CHECK(*due_at >= now);
            CHECK(*due_at - now <= interval);

            // One nanosecond early isn't due; at the time, it is
            if (*due_at > now)
            {
                step_pacer early = pacer;
                early.advance(*due_at - 1ns);
                CHECK_FALSE(early.due());
            }
            pacer.advance(*due_at);
            REQUIRE(pacer.due());
            pacer.on_step_sent();
            pacer.on_step_committed(pacer.next_step());
            now = *due_at;
        }
    }

    SECTION("1x and 0.25x from a commit at t_k: exactly one interval later")
    {
        step_pacer one = running_pacer(20ms, time_scale::ratio(1, 1));
        CHECK(one.next_due_wall_time(wall_origin) == wall_origin + 20ms);
        step_pacer quarter = running_pacer(20ms, time_scale::ratio(1, 4));
        CHECK(quarter.next_due_wall_time(wall_origin) == wall_origin + 80ms);
        quarter.advance(wall_origin + 30ms);
        CHECK(quarter.target_time() == 7'500us);
        CHECK(quarter.next_due_wall_time(wall_origin + 30ms) == wall_origin + 80ms);
    }
}

TEST_CASE("step pacer: set_scale takes effect at the next advance without resetting T", "[simulation][unit]")
{
    step_pacer pacer = running_pacer(20ms, time_scale::ratio(1, 1));
    pacer.advance(wall_origin + 10ms);
    CHECK(pacer.target_time() == 10ms);

    pacer.set_scale(time_scale::ratio(1, 2));
    CHECK(pacer.target_time() == 10ms);
    CHECK(pacer.next_due_wall_time(wall_origin + 10ms) == wall_origin + 30ms);
    pacer.advance(wall_origin + 20ms);
    CHECK(pacer.target_time() == 15ms);

    pacer.set_scale(time_scale::max());
    CHECK(pacer.due());
    pacer.on_step_sent();
    pacer.on_step_committed(1);

    // Back to 1x: T was raised to t_1 by the commit, and the next step is one interval away
    pacer.set_scale(time_scale::ratio(1, 1));
    pacer.advance(wall_origin + 25ms);
    CHECK(pacer.target_time() == 25ms);
    CHECK(pacer.next_due_wall_time(wall_origin + 25ms) == wall_origin + 40ms);
}

TEST_CASE("step pacer: 10x for a simulated hour, without overflow", "[simulation][unit]")
{
    step_pacer pacer = running_pacer(20ms, time_scale::ratio(10, 1));

    // Jump from due time to due time: 180 000 steps over 360 s of wall time
    wall_time_point now = wall_origin;
    for (step_index k = 1; k <= 180'000; ++k)
    {
        const auto due_at = pacer.next_due_wall_time(now);
        REQUIRE(due_at.has_value());
        now = *due_at;
        pacer.advance(now);
        REQUIRE(pacer.due());
        REQUIRE(pacer.target_time() <= time_of_step(k, 20ms));
        pacer.on_step_sent();
        pacer.on_step_committed(k);
    }
    CHECK(now == wall_origin + 360s);
    CHECK(pacer.target_time() == 1h);

    // A step in flight across a 100-year gap in wall time: T clamps one step past it, with no overflow, and the
    // commit leaves exactly one step due
    pacer.on_step_sent();
    pacer.advance(now + std::chrono::hours{ 24 * 365 * 100 });
    CHECK(pacer.target_time() == time_of_step(180'002, 20ms));
    pacer.on_step_committed(180'001);
    REQUIRE(pacer.due());
    pacer.on_step_sent();
    pacer.on_step_committed(180'002);
    CHECK_FALSE(pacer.due());
}
