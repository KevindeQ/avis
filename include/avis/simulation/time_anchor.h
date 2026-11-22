#ifndef AVIS_SIMULATION_TIME_ANCHOR_H
#define AVIS_SIMULATION_TIME_ANCHOR_H

// The time anchor's events and the renderer's presentation time (docs/design/03-simulation-core.md §5, §5.2). The
// time_anchor struct itself is in time.h, since the snapshot carries it (08 §6.1). Presentation only: doubles are
// fine here, and nothing feeds back into simulation state.
//
// The anchor per event (03 §5.2's table):
// - step k commits while running: anchor_on_commit, motion from t_{k-1} towards t_k
// - pause, pause on marker, failure, single step, stop, end of data: anchor_hold, the image at t_k
// - resume: the current anchor stays (held at t_k) until step k+1 commits

#include "avis/simulation/step_pacer.h"
#include "avis/simulation/time.h"

namespace avis::simulation
{
    // { t_{k-1}, wall_now, s_effective }; step 0 has no previous step, so it gives { t_0, wall_now, s_effective }
    time_anchor anchor_on_commit(
        step_index k, simulation_duration delta_time, wall_time_point wall_now, double s_effective) noexcept;

    // { t_k, wall_now, 0 }
    time_anchor anchor_hold(step_index k, simulation_duration delta_time, wall_time_point wall_now) noexcept;

    struct render_time_result
    {
        simulation_duration t_render{};
        double alpha = 1.0; // 0 at t_previous, 1 at t_current

        friend bool operator==(const render_time_result&, const render_time_result&) = default;
    };

    // t_render = clamp(t_base + (wall_now - wall_base) x rate, t_previous, t_current) and
    // alpha = (t_render - t_previous) / (t_current - t_previous), so a late commit saturates at 1 instead of
    // extrapolating. When t_current <= t_previous, or the rate is 0 (or negative or NaN), the image shows t_current
    // with alpha = 1. An infinite rate reaches t_current as soon as any wall time has passed.
    render_time_result render_time(
        const time_anchor& anchor,
        wall_time_point wall_now,
        simulation_duration t_previous,
        simulation_duration t_current) noexcept;
} // namespace avis::simulation

#endif
