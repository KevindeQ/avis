// The pacing of step requests (docs/design/03-simulation-core.md §4.2)

#include "avis/simulation/step_pacer.h"

#include "avis/detail/check.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

namespace avis::simulation
{
    namespace
    {
        // A finite scale's ratio must be positive; its terms stay well below 2^31 so the pacer's products can't
        // overflow (the listed scales use at most 10)
        constexpr std::int64_t maximum_ratio_term = std::int64_t{ 1 } << 31;

        bool valid_ratio(const time_scale scale) noexcept
        {
            return scale.is_max() || (scale.numerator > 0 && scale.denominator > 0 &&
                                      scale.numerator < maximum_ratio_term && scale.denominator < maximum_ratio_term);
        }

        time_scale checked_scale(const time_scale scale) noexcept
        {
            if (!AVIS_CHECK(
                    "simulation",
                    valid_ratio(scale),
                    "step_pacer: a finite time scale needs a positive ratio with terms below 2^31"))
            {
                return time_scale::ratio(1, 1);
            }
            return scale;
        }

        simulation_duration checked_delta_time(const simulation_duration delta_time) noexcept
        {
            if (!AVIS_CHECK(
                    "simulation", delta_time > simulation_duration::zero(), "step_pacer: delta_time must be > 0"))
            {
                return default_delta_time;
            }
            return delta_time;
        }

        std::int64_t nanoseconds_between(const wall_time_point from, const wall_time_point to) noexcept
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(to - from).count();
        }
    } // namespace

    double time_scale::to_double() const noexcept
    {
        if (unlimited)
        {
            return std::numeric_limits<double>::infinity();
        }
        return static_cast<double>(numerator) / static_cast<double>(denominator);
    }

    result<time_scale> time_scale::from_double(const double scale)
    {
        if (std::isinf(scale) && scale > 0.0)
        {
            return time_scale::max();
        }

        // A little tolerance for values that went through text or a slider
        constexpr double tolerance = 1e-9;
        const double lowest = finite_time_scales.front().to_double();
        const double highest = finite_time_scales.back().to_double();
        if (!(scale >= lowest * (1.0 - tolerance) && scale <= highest * (1.0 + tolerance)))
        {
            return std::unexpected{ make_error(
                generic_error_kind::invalid_configuration,
                std::format("time scale {} is outside 0.1x to 10x", scale)) };
        }

        // The nearest by ratio: compare logarithms, so 0.3 is nearer 0.25 than 0.5
        const time_scale* nearest = &finite_time_scales.front();
        double nearest_distance = std::numeric_limits<double>::infinity();
        for (const time_scale& candidate : finite_time_scales)
        {
            const double distance = std::abs(std::log(scale / candidate.to_double()));
            if (distance < nearest_distance)
            {
                nearest = &candidate;
                nearest_distance = distance;
            }
        }
        return *nearest;
    }

    step_pacer::step_pacer(const simulation_duration delta_time, const time_scale scale) :
        delta_time_{ checked_delta_time(delta_time) },
        scale_{ checked_scale(scale) }
    {}

    simulation_duration step_pacer::next_step_time() const noexcept
    {
        return time_of_step(next_step(), delta_time_);
    }

    simulation_duration step_pacer::clamp_time() const noexcept
    {
        return time_of_step(next_step() + (in_flight_ ? 1 : 0), delta_time_);
    }

    void step_pacer::advance(const wall_time_point wall_now) noexcept
    {
        const std::int64_t elapsed = nanoseconds_between(wall_previous_, wall_now);
        if (elapsed <= 0)
        {
            return;
        }
        wall_previous_ = wall_now;
        if (paused_ || scale_.is_max())
        {
            return;
        }

        const simulation_duration target = clamp_time();
        const std::int64_t gap = (target - target_).count();
        if (gap <= 0)
        {
            target_ = target;
            remainder_ = 0;
            return;
        }

        // floor((elapsed x numerator + remainder) / denominator) without overflow: split elapsed by the denominator.
        // q x numerator is only formed when it's at most the gap; beyond that T clamps anyway.
        const std::int64_t numerator = scale_.numerator;
        const std::int64_t denominator = scale_.denominator;
        const std::int64_t quotient = elapsed / denominator;
        if (quotient > gap / numerator)
        {
            target_ = target;
            remainder_ = 0;
            return;
        }
        const std::int64_t partial = (elapsed % denominator) * numerator + remainder_; // < 2 x denominator x numerator
        const std::int64_t step = quotient * numerator + partial / denominator;
        if (step >= gap)
        {
            target_ = target;
            remainder_ = 0;
            return;
        }
        target_ += simulation_duration{ step };
        remainder_ = partial % denominator;
    }

    bool step_pacer::due() const noexcept
    {
        if (in_flight_)
        {
            return false;
        }
        if (single_step_pending_)
        {
            return true;
        }
        if (paused_)
        {
            return false;
        }
        return scale_.is_max() || target_ >= next_step_time();
    }

    step_index step_pacer::next_step() const noexcept
    {
        return committed_ ? *committed_ + 1 : 0;
    }

    void step_pacer::on_step_sent() noexcept
    {
        in_flight_ = true;
        single_step_pending_ = false;
    }

    void step_pacer::on_step_committed(const step_index k) noexcept
    {
        committed_ = k;
        in_flight_ = false;
        const simulation_duration committed_time = time_of_step(k, delta_time_);
        if (target_ < committed_time)
        {
            target_ = committed_time;
            remainder_ = 0;
        }
    }

    void step_pacer::on_step_failed() noexcept
    {
        in_flight_ = false;
        const simulation_duration target = next_step_time();
        if (target_ > target)
        {
            target_ = target;
            remainder_ = 0;
        }
    }

    std::optional<wall_time_point> step_pacer::next_due_wall_time(const wall_time_point wall_now) const noexcept
    {
        if (in_flight_)
        {
            return std::nullopt;
        }
        if (single_step_pending_)
        {
            return wall_now;
        }
        if (paused_)
        {
            return std::nullopt;
        }
        if (scale_.is_max())
        {
            return wall_now;
        }

        const std::int64_t gap = (next_step_time() - target_).count();
        if (gap <= 0)
        {
            return wall_now;
        }

        // The least elapsed e with floor((e x numerator + remainder) / denominator) >= gap, counted from the last
        // advance: e = ceil((gap x denominator - remainder) / numerator). The gap is at most one delta time (T never
        // trails the committed time), so the product fits.
        const std::int64_t needed = gap * scale_.denominator - remainder_;
        const std::int64_t elapsed = (needed + scale_.numerator - 1) / scale_.numerator;
        const wall_time_point due_at = wall_previous_ + std::chrono::nanoseconds{ elapsed };
        return std::max(due_at, wall_now);
    }

    void step_pacer::pause() noexcept
    {
        paused_ = true;
    }

    void step_pacer::resume(const wall_time_point wall_now) noexcept
    {
        paused_ = false;
        wall_previous_ = wall_now;
        remainder_ = 0;
    }

    void step_pacer::request_single_step() noexcept
    {
        single_step_pending_ = true;
    }

    void step_pacer::cancel_single_step() noexcept
    {
        single_step_pending_ = false;
    }

    void step_pacer::set_scale(const time_scale scale) noexcept
    {
        scale_ = checked_scale(scale);
        remainder_ = 0; // in the old denominator's units
    }

    time_scale step_pacer::scale() const noexcept
    {
        return scale_;
    }

    simulation_duration step_pacer::delta_time() const noexcept
    {
        return delta_time_;
    }

    simulation_duration step_pacer::target_time() const noexcept
    {
        return target_;
    }

    std::optional<step_index> step_pacer::committed_step() const noexcept
    {
        return committed_;
    }

    bool step_pacer::in_flight() const noexcept
    {
        return in_flight_;
    }

    bool step_pacer::paused() const noexcept
    {
        return paused_;
    }

    bool step_pacer::single_step_pending() const noexcept
    {
        return single_step_pending_;
    }
} // namespace avis::simulation
