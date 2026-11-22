// Simulation time helpers (docs/design/03-simulation-core.md §2)

#include "avis/simulation/time.h"

#include "avis/detail/check.h"

#include <cmath>
#include <format>

namespace avis::simulation
{
    namespace
    {
        // "20 ms", or "1500 us" / "250 ns" when the value isn't a whole number of milliseconds
        std::string format_delta_time(const std::chrono::duration<double, std::nano> delta_time)
        {
            const double ns = delta_time.count();
            if (std::fmod(ns, 1'000'000.0) == 0.0)
            {
                return std::format("{} ms", ns / 1'000'000.0);
            }
            if (std::fmod(ns, 1'000.0) == 0.0)
            {
                return std::format("{} us", ns / 1'000.0);
            }
            return std::format("{} ns", ns);
        }
    } // namespace

    namespace detail
    {
        void time_of_step_overflowed(step_index, simulation_duration) noexcept
        {
            ::avis::detail::check_failed("simulation",
                "time_of_step: k * delta_time overflows int64 nanoseconds (the limit is about 292 years)",
                std::source_location::current());
        }
    } // namespace detail

    result<simulation_duration> validate_delta_time(const simulation_duration delta_time)
    {
        return validate_parsed_delta_time(std::chrono::duration<double, std::nano>{ delta_time });
    }

    result<simulation_duration> validate_parsed_delta_time(const std::chrono::duration<double, std::nano> delta_time)
    {
        const double ns = delta_time.count();
        constexpr double minimum = static_cast<double>(minimum_delta_time.count());
        constexpr double maximum = static_cast<double>(maximum_delta_time.count());

        // Also rejects NaN
        if (!(ns >= minimum && ns <= maximum))
        {
            return std::unexpected{ make_error(generic_error_kind::invalid_configuration,
                std::format("timestep {} is outside the allowed range of 1 ms to 100 ms", format_delta_time(delta_time))) };
        }
        if (std::trunc(ns) != ns)
        {
            return std::unexpected{ make_error(generic_error_kind::invalid_configuration,
                std::format("timestep {} isn't a whole number of nanoseconds", format_delta_time(delta_time))) };
        }
        return simulation_duration{ static_cast<simulation_duration::rep>(ns) };
    }

    std::string format_simulation_time(const simulation_duration t)
    {
        const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(t).count(); // toward zero
        const auto magnitude = milliseconds < 0 ? 0ULL - static_cast<unsigned long long>(milliseconds)
                                                : static_cast<unsigned long long>(milliseconds);
        const bool negative = t < simulation_duration::zero() && milliseconds != 0;
        return std::format("{}{}.{:03} s", negative ? "-" : "", magnitude / 1000, magnitude % 1000);
    }
} // namespace avis::simulation
