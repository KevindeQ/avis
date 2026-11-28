#include "world/sensors/capture_schedule.h"

#include <cmath>

namespace avis::world::sensors
{
    capture_schedule::capture_schedule(
        const double rate_hz, const std::int64_t phase_ns, const std::int64_t step_ns) noexcept :
        phase_ns_{ phase_ns },
        step_ns_{ step_ns }
    {
        const double step_rate_hz = 1e9 / static_cast<double>(step_ns);
        if (rate_hz > step_rate_hz)
        {
            rate_hz_ = step_rate_hz;
            clamped_ = true;
            period_ns_ = static_cast<double>(step_ns);
        }
        else
        {
            rate_hz_ = rate_hz;
            period_ns_ = 1e9 / rate_hz;
        }
    }

    double capture_schedule::instant(const double n) const noexcept
    {
        return static_cast<double>(phase_ns_) + n * period_ns_;
    }

    bool capture_schedule::captures(const std::uint64_t step) const noexcept
    {
        // Step k owns the instants in ((k − ½)·Δt, (k + ½)·Δt]: a tie at the upper end is k's, the earlier step.
        // (2k ± 1)·Δt is an exact integer, and halving it is exact in f64.
        const auto k = static_cast<double>(step);
        const double lower = (2.0 * k - 1.0) * static_cast<double>(step_ns_) / 2.0;
        const double upper = (2.0 * k + 1.0) * static_cast<double>(step_ns_) / 2.0;

        // The first instant above lower: n from the division, then corrected for its rounding
        double n = std::floor((lower - static_cast<double>(phase_ns_)) / period_ns_) + 1.0;
        while (instant(n) <= lower)
        {
            n += 1.0;
        }
        while (instant(n - 1.0) > lower)
        {
            n -= 1.0;
        }
        return instant(n) <= upper;
    }
} // namespace avis::world::sensors
