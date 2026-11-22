#ifndef AVIS_SIMULATION_STEP_PACER_H
#define AVIS_SIMULATION_STEP_PACER_H

// The pacing of step requests (docs/design/03-simulation-core.md §4.1, §4.2): the virtual target time T, advanced by
// wall time x the time scale in integer nanoseconds and clamped to the time of the next step not yet sent, which is
// silent slowdown. That's t_{k_c+1}, or t_{k_c+2} while step k_c+1 is in flight: the World's and the hosts' time on
// a step counts towards the next one, so a step that commits within delta_time / s keeps the full speed, and a slower
// one leaves at most one step due at its commit, never a burst.
//
// Pure and single-threaded, driven by explicit wall times: it never reads the clock, sleeps or talks to the World.
// The tick controller (14.5) asks it whether a step is due and when the next one will be.

#include "avis/error.h"
#include "avis/simulation/time.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>

namespace avis::simulation
{
    using wall_clock = std::chrono::steady_clock;
    using wall_time_point = wall_clock::time_point;

    // A time scale as an exact ratio of simulation time to wall time, or max (as fast as the World and the hosts
    // allow, 03 §4.1). The UI offers the finite scales of finite_time_scales (12 §6).
    struct time_scale
    {
        std::int64_t numerator = 1;
        std::int64_t denominator = 1;
        bool unlimited = false;

        static constexpr time_scale ratio(const std::int64_t numerator, const std::int64_t denominator) noexcept
        {
            return { .numerator = numerator, .denominator = denominator, .unlimited = false };
        }

        static constexpr time_scale max() noexcept
        {
            return { .numerator = 1, .denominator = 1, .unlimited = true };
        }

        constexpr bool is_max() const noexcept
        {
            return unlimited;
        }

        // The scale as a double, for presentation (s in s_effective = min(s, ema), 03 §5.1); infinity for max
        double to_double() const noexcept;

        // The nearest scale of finite_time_scales (by ratio, so 0.3 maps to 0.25), or max for +infinity. Fails with
        // generic_error_kind::invalid_configuration for NaN or a value outside 0.1 to 10.
        static result<time_scale> from_double(double scale);

        // Equal when both are max, or both are finite with equal ratios
        friend constexpr bool operator==(const time_scale& a, const time_scale& b) noexcept
        {
            if (a.unlimited || b.unlimited)
            {
                return a.unlimited == b.unlimited;
            }
            return a.numerator * b.denominator == b.numerator * a.denominator;
        }
    };

    // 0.1x, 0.25x, 0.5x, 1x, 2x, 4x and 10x (12 §6), in increasing order
    inline constexpr std::array<time_scale, 7> finite_time_scales{ time_scale::ratio(1, 10), time_scale::ratio(1, 4),
                                                                   time_scale::ratio(1, 2),  time_scale::ratio(1, 1),
                                                                   time_scale::ratio(2, 1),  time_scale::ratio(4, 1),
                                                                   time_scale::ratio(10, 1) };

    class step_pacer
    {
    public:
        // Starts paused, with no committed step: the first step due is step 0 (the tick controller sends step 0
        // itself, right after the load, 02 §7.2 rule 4). delta_time > 0; a finite scale has a positive ratio.
        explicit step_pacer(simulation_duration delta_time, time_scale scale = time_scale::ratio(1, 1));

        // T += (wall_now - wall_previous) x scale, exactly (the division's remainder carries to the next call), then
        // T = min(T, t_{k_c+1}), or min(T, t_{k_c+2}) while a step is in flight; the excess is dropped, so nothing
        // accumulates and there's no catch-up. Does nothing to T while paused or at max. A wall_now before the previous
        // one counts as no time.
        void advance(wall_time_point wall_now) noexcept;

        // Whether a step should be sent now: nothing is in flight, and a single step is pending, or the pacer is
        // running and either the scale is max or T >= t_{k_c+1}
        bool due() const noexcept;

        // The step to send next: k_c + 1, or 0 before any commit
        step_index next_step() const noexcept;

        // Marks next_step() as sent: in flight until committed or failed. Consumes a pending single step.
        void on_step_sent() noexcept;

        // Sets k_c = k and clears in_flight. T is raised to t_k when it's behind (after a single step), so it never
        // trails the committed time.
        void on_step_committed(step_index k) noexcept;

        // Clears in_flight and clamps T back to t_{k_c+1}
        void on_step_failed() noexcept;

        // When T will reach t_{k_c+1} at the current scale, given no further commits: the wall time at which an
        // advance makes due() true. wall_now when the step is already due (or at max, or for a pending single step).
        // nullopt while a step is in flight, or while paused with no single step pending.
        std::optional<wall_time_point> next_due_wall_time(wall_time_point wall_now) const noexcept;

        // pause stops T. resume restarts it from wall_now, so the paused interval doesn't advance T.
        void pause() noexcept;
        void resume(wall_time_point wall_now) noexcept;

        // One step while paused (03 §3): due once, then consumed by on_step_sent. T doesn't advance.
        void request_single_step() noexcept;

        // Drops a pending single step (the clock drops it on leaving paused)
        void cancel_single_step() noexcept;

        // Takes effect at the next advance, without resetting T
        void set_scale(time_scale scale) noexcept;

        time_scale scale() const noexcept;
        simulation_duration delta_time() const noexcept;
        simulation_duration target_time() const noexcept; // T
        std::optional<step_index> committed_step() const noexcept; // k_c
        bool in_flight() const noexcept;
        bool paused() const noexcept;
        bool single_step_pending() const noexcept;

    private:
        simulation_duration next_step_time() const noexcept; // t_{k_c+1}
        simulation_duration clamp_time() const noexcept; // t_{k_c+1}, or t_{k_c+2} while in flight

        simulation_duration delta_time_;
        time_scale scale_;
        simulation_duration target_{}; // T
        std::int64_t remainder_ = 0; // (wall ns x numerator) mod denominator not yet in T
        wall_time_point wall_previous_{};
        std::optional<step_index> committed_;
        bool in_flight_ = false;
        bool paused_ = true;
        bool single_step_pending_ = false;
    };
} // namespace avis::simulation

#endif
