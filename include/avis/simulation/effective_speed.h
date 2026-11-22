#ifndef AVIS_SIMULATION_EFFECTIVE_SPEED_H
#define AVIS_SIMULATION_EFFECTIVE_SPEED_H

// The effective speed s_effective (docs/design/03-simulation-core.md §5.1): how fast steps actually commit, as an
// exponential moving average over about the last 8 commits. Presentation only (the anchor's rate and the simulation
// bar); it never feeds back into the pacing or simulation state.
//
// Pure and single-threaded, driven by explicit wall times.

#include "avis/simulation/step_pacer.h"
#include "avis/simulation/time.h"

#include <chrono>
#include <optional>

namespace avis::simulation
{
    class effective_speed
    {
    public:
        // The weight of a new sample: ema += (r - ema) / 8
        static constexpr double smoothing = 8.0;

        // In the state right after a start: the first commit only records its wall time. delta_time > 0.
        explicit effective_speed(simulation_duration delta_time);

        // Step k committed at wall_now. Samples r = (k - k_last) x delta_time / (wall_now - wall_last), when there's
        // a previous commit since the last start or resume, k > k_last and the interval is positive; otherwise it
        // only records k and wall_now. The first sample starts the average at the scale's value (s for a finite
        // scale; for max, delta_time / the first round trip, or the sample itself without one). While paused (single
        // steps), commits are neither sampled nor recorded.
        void on_commit(step_index k, wall_time_point wall_now, time_scale scale) noexcept;

        // The round trip of the first step (send to commit), for max's value before there's a sample (03 §5.1).
        // A round trip <= 0 is ignored.
        void on_first_commit_round_trip(std::chrono::nanoseconds round_trip) noexcept;

        // The interval that spans a pause isn't sampled: after a resume, the next commit only records its wall time
        void on_pause() noexcept;
        void on_resume() noexcept;

        // Back to the state of a new start: no average, no round trip, no recorded commit
        void reset() noexcept;

        // s_effective: min(s, ema) for a finite scale, ema for max. Before the first sample: s for a finite scale; for
        // max, delta_time / the first round trip, or 1 when there's none yet.
        double value(time_scale scale) const noexcept;

        // The average itself, once there's a sample
        std::optional<double> average() const noexcept;

        simulation_duration delta_time() const noexcept;
        bool paused() const noexcept;

    private:
        struct recorded_commit
        {
            step_index step = 0;
            wall_time_point wall{};
        };

        double initial_value(time_scale scale) const noexcept;

        simulation_duration delta_time_;
        std::optional<double> ema_;
        std::optional<double> round_trip_rate_; // delta_time / the first round trip
        std::optional<recorded_commit> last_;
        bool paused_ = false;
    };
} // namespace avis::simulation

#endif
