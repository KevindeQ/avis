#ifndef AVIS_WORLD_SENSORS_CAPTURE_SCHEDULE_H
#define AVIS_WORLD_SENSORS_CAPTURE_SCHEDULE_H

// When a sensor captures (docs/design/02a-world-host-protocol.md §4.5, A-91): on the steps closest to its schedule.
// Step k (at t_k = k·Δt) has a capture when it's the step nearest to a capture instant phase_ns + n / rate_hz, n any
// integer; an instant halfway between two steps goes to the earlier one. A rate above the step rate is clamped to one
// capture per step, so a step never carries two samples of one sensor.
//
// Pure and deterministic: f64 arithmetic on integer nanoseconds, the same on every machine.

#include <cstdint>

namespace avis::world::sensors
{
    class capture_schedule
    {
    public:
        // 1 Hz at 1 s steps: a placeholder until it's assigned
        capture_schedule() noexcept : capture_schedule(1.0, 0, 1'000'000'000) {}

        // rate_hz > 0 and finite, step_ns > 0
        capture_schedule(double rate_hz, std::int64_t phase_ns, std::int64_t step_ns) noexcept;

        // Whether step k carries a capture
        bool captures(std::uint64_t step) const noexcept;

        // The rate after clamping: rate_hz, or the step rate 1e9 / step_ns when rate_hz was above it
        double rate_hz() const noexcept
        {
            return rate_hz_;
        }

        bool clamped() const noexcept
        {
            return clamped_;
        }

        std::int64_t phase_ns() const noexcept
        {
            return phase_ns_;
        }

    private:
        double instant(double n) const noexcept;

        double rate_hz_ = 0.0;
        bool clamped_ = false;
        std::int64_t phase_ns_ = 0;
        std::int64_t step_ns_ = 0;
        double period_ns_ = 0.0;
    };
} // namespace avis::world::sensors

#endif
