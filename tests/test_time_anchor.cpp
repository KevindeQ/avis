// The time anchor's events and the presentation time (docs/tasks/14-simulation-core.md §14.4)

#include "avis/simulation/time_anchor.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <limits>

using namespace avis::simulation;
using namespace std::chrono_literals;

namespace
{
    const wall_time_point wall_origin = wall_time_point{} + 1h;
    constexpr simulation_duration delta_time = 20ms;

    simulation_duration t(const step_index k)
    {
        return time_of_step(k, delta_time);
    }

    // What the renderer shows for snapshot k (t_{k-1} to t_k) at wall_now
    render_time_result shown(const time_anchor& anchor, const step_index k, const wall_time_point wall_now)
    {
        return render_time(anchor, wall_now, t(k == 0 ? 0 : k - 1), t(k));
    }
} // namespace

TEST_CASE("time_anchor: the events' anchors", "[simulation][unit]")
{
    const time_anchor commit = anchor_on_commit(5, delta_time, wall_origin, 0.75);
    CHECK(commit.t_base == 80ms);
    CHECK(commit.wall_base == wall_origin);
    CHECK(commit.rate == 0.75);

    const time_anchor first = anchor_on_commit(0, delta_time, wall_origin, 1.0);
    CHECK(first.t_base == 0ms);
    CHECK(first.rate == 1.0);

    const time_anchor hold = anchor_hold(5, delta_time, wall_origin + 3ms);
    CHECK(hold.t_base == 100ms);
    CHECK(hold.wall_base == wall_origin + 3ms);
    CHECK(hold.rate == 0.0);
}

TEST_CASE("time_anchor: render_time interpolates between the snapshot's times", "[simulation][unit]")
{
    const time_anchor anchor = anchor_on_commit(5, delta_time, wall_origin, 1.0);

    SECTION("at the commit, the image is at t_{k-1}")
    {
        const render_time_result r = shown(anchor, 5, wall_origin);
        CHECK(r.t_render == 80ms);
        CHECK(r.alpha == 0.0);
    }
    SECTION("halfway between commits at rate 1 gives alpha = 0.5")
    {
        const render_time_result r = shown(anchor, 5, wall_origin + 10ms);
        CHECK(r.t_render == 90ms);
        CHECK(r.alpha == Catch::Approx(0.5));
    }
    SECTION("a slower rate moves slower")
    {
        const time_anchor slow = anchor_on_commit(5, delta_time, wall_origin, 0.5);
        const render_time_result r = shown(slow, 5, wall_origin + 20ms);
        CHECK(r.t_render == 90ms);
        CHECK(r.alpha == Catch::Approx(0.5));
    }
    SECTION("a late commit saturates at 1 instead of extrapolating")
    {
        for (const auto late : { 20ms, 25ms, 100ms, 10'000ms })
        {
            const render_time_result r = shown(anchor, 5, wall_origin + late);
            CHECK(r.t_render == 100ms);
            CHECK(r.alpha == 1.0);
        }
    }
    SECTION("a wall time before the anchor's stays at t_{k-1}")
    {
        const render_time_result r = shown(anchor, 5, wall_origin - 5ms);
        CHECK(r.t_render == 80ms);
        CHECK(r.alpha == 0.0);
    }
}

TEST_CASE("time_anchor: render_time's edge cases", "[simulation][unit]")
{
    SECTION("rate 0 gives alpha = 1, and the image shows t_k")
    {
        // Even from an anchor at t_{k-1}
        const time_anchor stopped{ .t_base = 80ms, .wall_base = wall_origin, .rate = 0.0 };
        const render_time_result r = shown(stopped, 5, wall_origin + 7ms);
        CHECK(r.t_render == 100ms);
        CHECK(r.alpha == 1.0);
    }
    SECTION("t_current == t_previous gives alpha = 1")
    {
        const time_anchor anchor = anchor_on_commit(0, delta_time, wall_origin, 1.0);
        const render_time_result r = shown(anchor, 0, wall_origin + 7ms);
        CHECK(r.t_render == 0ms);
        CHECK(r.alpha == 1.0);
    }
    SECTION("a negative or NaN rate is treated as 0")
    {
        for (const double rate : { -1.0, std::numeric_limits<double>::quiet_NaN() })
        {
            const time_anchor anchor{ .t_base = 80ms, .wall_base = wall_origin, .rate = rate };
            const render_time_result r = shown(anchor, 5, wall_origin + 7ms);
            CHECK(r.t_render == 100ms);
            CHECK(r.alpha == 1.0);
        }
    }
    SECTION("an infinite rate reaches t_k once any wall time has passed")
    {
        const time_anchor anchor{ .t_base = 80ms,
                                  .wall_base = wall_origin,
                                  .rate = std::numeric_limits<double>::infinity() };
        CHECK(shown(anchor, 5, wall_origin) == render_time_result{ .t_render = 80ms, .alpha = 0.0 });
        CHECK(shown(anchor, 5, wall_origin + 1ns) == render_time_result{ .t_render = 100ms, .alpha = 1.0 });
    }
    SECTION("large times stay exact to the nanosecond")
    {
        // About 30 days of simulation
        const step_index k = 130'000'000;
        const time_anchor anchor = anchor_on_commit(k, delta_time, wall_origin, 1.0);
        const render_time_result r = shown(anchor, k, wall_origin + 5ms);
        CHECK(r.t_render == t(k - 1) + 5ms);
        CHECK(r.alpha == Catch::Approx(0.25));
    }
}

// 03 §5.2's table, row by row: each event's anchor and what you see
TEST_CASE("time_anchor: the 03 §5.2 table", "[simulation][unit]")
{
    SECTION("step k commits while running: motion from t_{k-1} towards t_k")
    {
        const time_anchor anchor = anchor_on_commit(5, delta_time, wall_origin, 1.0);
        CHECK(shown(anchor, 5, wall_origin).t_render == t(4));
        CHECK(shown(anchor, 5, wall_origin + 5ms).t_render == t(4) + 5ms);
        CHECK(shown(anchor, 5, wall_origin + 15ms).t_render == t(4) + 15ms);
        CHECK(shown(anchor, 5, wall_origin + 20ms).t_render == t(5));
    }
    SECTION("pause, pause on marker or a failure: the image snaps to step k")
    {
        // Paused halfway through the motion towards t_5
        const wall_time_point paused_at = wall_origin + 10ms;
        const time_anchor anchor = anchor_hold(5, delta_time, paused_at);
        for (const auto later : { 0ms, 1ms, 10ms, 10'000ms })
        {
            const render_time_result r = shown(anchor, 5, paused_at + later);
            CHECK(r.t_render == t(5));
            CHECK(r.alpha == 1.0);
        }
    }
    SECTION("single step (while paused) commits step k: the new step at t_k, right away")
    {
        const wall_time_point committed_at = wall_origin + 2s;
        const time_anchor anchor = anchor_hold(6, delta_time, committed_at);
        CHECK(shown(anchor, 6, committed_at) == render_time_result{ .t_render = t(6), .alpha = 1.0 });
        CHECK(shown(anchor, 6, committed_at + 1s) == render_time_result{ .t_render = t(6), .alpha = 1.0 });
    }
    SECTION("resume: holds at t_k until step k+1 commits, then interpolates t_k to t_{k+1}")
    {
        const time_anchor held = anchor_hold(5, delta_time, wall_origin);
        // Resumed at +3 s: the anchor stays, so the image holds at t_5
        const wall_time_point resumed_at = wall_origin + 3s;
        CHECK(shown(held, 5, resumed_at) == render_time_result{ .t_render = t(5), .alpha = 1.0 });
        CHECK(shown(held, 5, resumed_at + 19ms) == render_time_result{ .t_render = t(5), .alpha = 1.0 });

        // Step 6 commits 20 ms after the resume
        const wall_time_point committed_at = resumed_at + 20ms;
        const time_anchor next = anchor_on_commit(6, delta_time, committed_at, 1.0);
        CHECK(shown(next, 6, committed_at).t_render == t(5));
        CHECK(shown(next, 6, committed_at + 10ms).alpha == Catch::Approx(0.5));
        CHECK(shown(next, 6, committed_at + 20ms).t_render == t(6));
    }
    SECTION("stop or end of data: the final committed state")
    {
        const time_anchor anchor = anchor_hold(499, delta_time, wall_origin);
        CHECK(shown(anchor, 499, wall_origin + 1h) == render_time_result{ .t_render = t(499), .alpha = 1.0 });
    }
}
