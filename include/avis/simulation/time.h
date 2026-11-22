#ifndef AVIS_SIMULATION_TIME_H
#define AVIS_SIMULATION_TIME_H

// Simulation time (docs/design/03-simulation-core.md §2, §5.2): the types, the delta-time limits and the step helpers.
// Simulation time is always t_k = k * delta_time in integer nanoseconds; nothing accumulates floating-point time.

#include "avis/error.h"
#include "avis/virtual_clock.h"

#include <chrono>
#include <cstdint>
#include <limits>
#include <string>
#include <type_traits>

namespace avis::simulation
{
    // The std::chrono facade over the simulation thread's virtual_clock_state (03 §2): now() is the time of the current
    // committed tick
    using simulation_clock = basic_virtual_clock<tls_state_policy>;

    using simulation_duration = std::chrono::nanoseconds; // int64
    using simulation_time_point = std::chrono::time_point<simulation_clock, simulation_duration>;
    using step_index = std::uint64_t;

    static_assert(std::is_same_v<simulation_clock::duration, simulation_duration>);

    // The scenario's timestep range and default (03 §2, 04 §2: `simulation.timestep`, 1ms..100ms)
    inline constexpr simulation_duration minimum_delta_time = std::chrono::milliseconds{ 1 };
    inline constexpr simulation_duration maximum_delta_time = std::chrono::milliseconds{ 100 };
    inline constexpr simulation_duration default_delta_time = std::chrono::milliseconds{ 20 };

    namespace detail
    {
        // The failure path of time_of_step's overflow check: an AVIS_CHECK on the "simulation" logger
        void time_of_step_overflowed(step_index k, simulation_duration delta_time) noexcept;

        // Whether k * delta_time fits in int64 nanoseconds (about 292 years at any delta_time)
        constexpr bool time_of_step_fits(const step_index k, const simulation_duration delta_time) noexcept
        {
            const auto count = delta_time.count();
            const auto magnitude =
                count < 0 ? std::uint64_t{ 0 } - static_cast<std::uint64_t>(count) : static_cast<std::uint64_t>(count);
            constexpr auto limit = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
            return magnitude == 0 || k <= limit / magnitude;
        }
    } // namespace detail

    // t_k = k * delta_time, exactly; never accumulated. k * delta_time must fit in int64 nanoseconds: an overflow is
    // a debug check (and a compile error in constant evaluation), and yields simulation_duration::max() in release.
    constexpr simulation_duration time_of_step(const step_index k, const simulation_duration delta_time) noexcept
    {
        if (!detail::time_of_step_fits(k, delta_time))
        {
            // Not constexpr, so an overflow in constant evaluation doesn't compile
            detail::time_of_step_overflowed(k, delta_time);
            return simulation_duration::max();
        }
        return delta_time * static_cast<std::int64_t>(k);
    }

    // Checks a timestep: between minimum_delta_time and maximum_delta_time. Fails with
    // generic_error_kind::invalid_configuration and a message naming the value and the range.
    result<simulation_duration> validate_delta_time(simulation_duration delta_time);

    // The same for the scenario parser's duration literals (04 §2: ns|us|ms|s, possibly fractional): the value must
    // also be a whole number of nanoseconds.
    result<simulation_duration> validate_parsed_delta_time(std::chrono::duration<double, std::nano> delta_time);

    // The largest k with t_k <= t, for t >= 0 and delta_time > 0 (a negative t gives 0)
    constexpr step_index step_at_or_before(const simulation_duration t, const simulation_duration delta_time) noexcept
    {
        if (t.count() <= 0)
        {
            return 0;
        }
        return static_cast<step_index>(t / delta_time);
    }

    // The number of steps of a run of the given duration, steps 0 to ceil(duration / delta_time) inclusive
    // (02 §5.5: the World's step_count). For duration >= 0 and delta_time > 0.
    constexpr step_index
        step_count_for(const simulation_duration duration, const simulation_duration delta_time) noexcept
    {
        if (duration.count() <= 0)
        {
            return 1;
        }
        const auto whole = duration / delta_time;
        const auto rounded_up = duration % delta_time == simulation_duration::zero() ? whole : whole + 1;
        return static_cast<step_index>(rounded_up) + 1;
    }

    // "12.340 s": seconds with three decimals (milliseconds, truncated toward zero), for the simulation bar
    std::string format_simulation_time(simulation_duration t);

    // Presentation time anchor published with each snapshot (03 §5.2):
    // t_render = t_base + (wall_now - wall_base) * rate. Presentation only; never feeds back into simulation state.
    struct time_anchor
    {
        simulation_duration t_base{};
        std::chrono::steady_clock::time_point wall_base{};
        double rate = 0.0;

        bool operator==(const time_anchor&) const = default;
    };
} // namespace avis::simulation

#endif
