// The time anchor's events and the presentation time (docs/design/03-simulation-core.md §5, §5.2)

#include "avis/simulation/time_anchor.h"

#include <algorithm>
#include <cmath>

namespace avis::simulation
{
    time_anchor anchor_on_commit(
        const step_index k,
        const simulation_duration delta_time,
        const wall_time_point wall_now,
        const double s_effective) noexcept
    {
        const step_index previous = k == 0 ? 0 : k - 1;
        return { .t_base = time_of_step(previous, delta_time), .wall_base = wall_now, .rate = s_effective };
    }

    time_anchor
        anchor_hold(const step_index k, const simulation_duration delta_time, const wall_time_point wall_now) noexcept
    {
        return { .t_base = time_of_step(k, delta_time), .wall_base = wall_now, .rate = 0.0 };
    }

    render_time_result render_time(
        const time_anchor& anchor,
        const wall_time_point wall_now,
        const simulation_duration t_previous,
        const simulation_duration t_current) noexcept
    {
        // Not (rate > 0) also catches NaN
        if (t_current <= t_previous || !(anchor.rate > 0.0))
        {
            return { .t_render = t_current, .alpha = 1.0 };
        }

        const double elapsed = static_cast<double>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(wall_now - anchor.wall_base).count());
        // elapsed = 0 with an infinite rate stays at t_base rather than NaN
        const double offset = elapsed == 0.0 ? 0.0 : elapsed * anchor.rate;
        const double previous = static_cast<double>(t_previous.count());
        const double current = static_cast<double>(t_current.count());
        const double unclamped = static_cast<double>(anchor.t_base.count()) + offset;

        // Clamp in double, so an infinite or huge value never converts to int64
        if (!(unclamped > previous))
        {
            return { .t_render = t_previous, .alpha = 0.0 };
        }
        if (!(unclamped < current))
        {
            return { .t_render = t_current, .alpha = 1.0 };
        }
        const simulation_duration t_render{ std::clamp(
            static_cast<simulation_duration::rep>(std::llround(unclamped)), t_previous.count(), t_current.count()) };
        const double alpha = static_cast<double>((t_render - t_previous).count()) /
                             static_cast<double>((t_current - t_previous).count());
        return { .t_render = t_render, .alpha = alpha };
    }
} // namespace avis::simulation
