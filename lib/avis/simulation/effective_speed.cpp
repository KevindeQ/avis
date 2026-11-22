// The effective speed (docs/design/03-simulation-core.md §5.1)

#include "avis/simulation/effective_speed.h"

#include "avis/detail/check.h"

#include <algorithm>

namespace avis::simulation
{
    namespace
    {
        simulation_duration checked_delta_time(const simulation_duration delta_time) noexcept
        {
            if (!AVIS_CHECK(
                    "simulation", delta_time > simulation_duration::zero(), "effective_speed: delta_time must be > 0"))
            {
                return default_delta_time;
            }
            return delta_time;
        }
    } // namespace

    effective_speed::effective_speed(const simulation_duration delta_time) :
        delta_time_{ checked_delta_time(delta_time) }
    {}

    double effective_speed::initial_value(const time_scale scale) const noexcept
    {
        if (!scale.is_max())
        {
            return scale.to_double();
        }
        return round_trip_rate_.value_or(1.0);
    }

    void effective_speed::on_commit(const step_index k, const wall_time_point wall_now, const time_scale scale) noexcept
    {
        if (paused_)
        {
            return;
        }
        if (last_ && k > last_->step && wall_now > last_->wall)
        {
            const double steps = static_cast<double>(k - last_->step);
            const double interval = static_cast<double>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(wall_now - last_->wall).count());
            const double sample = steps * static_cast<double>(delta_time_.count()) / interval;
            if (!ema_)
            {
                // For max without a round trip, the first sample is the start
                ema_ = scale.is_max() && !round_trip_rate_ ? sample : initial_value(scale);
            }
            *ema_ += (sample - *ema_) / smoothing;
        }
        last_ = recorded_commit{ .step = k, .wall = wall_now };
    }

    void effective_speed::on_first_commit_round_trip(const std::chrono::nanoseconds round_trip) noexcept
    {
        if (round_trip <= std::chrono::nanoseconds::zero())
        {
            return;
        }
        round_trip_rate_ = static_cast<double>(delta_time_.count()) / static_cast<double>(round_trip.count());
    }

    void effective_speed::on_pause() noexcept
    {
        paused_ = true;
    }

    void effective_speed::on_resume() noexcept
    {
        paused_ = false;
        last_.reset();
    }

    void effective_speed::reset() noexcept
    {
        ema_.reset();
        round_trip_rate_.reset();
        last_.reset();
        paused_ = false;
    }

    double effective_speed::value(const time_scale scale) const noexcept
    {
        const double average = ema_.value_or(initial_value(scale));
        if (scale.is_max())
        {
            return average;
        }
        return std::min(scale.to_double(), average);
    }

    std::optional<double> effective_speed::average() const noexcept
    {
        return ema_;
    }

    simulation_duration effective_speed::delta_time() const noexcept
    {
        return delta_time_;
    }

    bool effective_speed::paused() const noexcept
    {
        return paused_;
    }
} // namespace avis::simulation
