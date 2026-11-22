// Simulation time helpers (docs/tasks/14-simulation-core.md §14.1)

#include "avis/simulation/time.h"

#include "helpers/recorded_assertions.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <limits>

using namespace avis::simulation;
using namespace std::chrono_literals;

TEST_CASE("simulation time: delta-time limits", "[simulation][unit]")
{
    STATIC_REQUIRE(minimum_delta_time == 1ms);
    STATIC_REQUIRE(maximum_delta_time == 100ms);
    STATIC_REQUIRE(default_delta_time == 20ms);
}

TEST_CASE("simulation time: time_of_step is k times delta time, exactly", "[simulation][unit]")
{
    STATIC_REQUIRE(time_of_step(617, 20ms) == 12'340ms);
    STATIC_REQUIRE(time_of_step(0, 20ms) == 0ns);
    REQUIRE(time_of_step(617, 20ms) == 12.34s);

    // Exact for a delta time that isn't a whole number of milliseconds, where accumulating doubles would drift
    constexpr simulation_duration delta_time = 16'666'667ns;
    REQUIRE(time_of_step(3'000'000, delta_time).count() == 3'000'000LL * 16'666'667LL);
}

TEST_CASE("simulation time: time_of_step checks for int64 overflow", "[simulation][unit]")
{
    constexpr auto limit = static_cast<step_index>(std::numeric_limits<std::int64_t>::max());

    // The largest k that fits at 100 ms, and the first one that doesn't
    constexpr step_index last = limit / 100'000'000;
    STATIC_REQUIRE(detail::time_of_step_fits(last, 100ms));
    STATIC_REQUIRE(!detail::time_of_step_fits(last + 1, 100ms));
    STATIC_REQUIRE(detail::time_of_step_fits(std::numeric_limits<step_index>::max(), 0ns));
    REQUIRE(time_of_step(last, 100ms).count() == static_cast<std::int64_t>(last) * 100'000'000);

    const avis::tests::recorded_assertions assertions;
    const auto overflowed = time_of_step(last + 1, 100ms);
    CHECK(overflowed == simulation_duration::max());
#ifndef NDEBUG
    CHECK(assertions.count() == 1);
    CHECK(assertions.contains("time_of_step"));
#endif
}

TEST_CASE("simulation time: validate_delta_time", "[simulation][unit]")
{
    SECTION("accepts the range, inclusive")
    {
        for (const simulation_duration value : { simulation_duration{ 1ms }, simulation_duration{ 20ms },
                 simulation_duration{ 100ms }, simulation_duration{ 1'500'001ns } })
        {
            const auto validated = validate_delta_time(value);
            REQUIRE(validated.has_value());
            CHECK(*validated == value);
        }
    }

    SECTION("rejects values outside the range")
    {
        for (const simulation_duration value : { simulation_duration{ 500us }, simulation_duration{ 101ms },
                 simulation_duration{ -20ms }, simulation_duration{ 0ns }, simulation_duration{ 999'999ns } })
        {
            const auto validated = validate_delta_time(value);
            REQUIRE_FALSE(validated.has_value());
            CHECK(validated.error().domain == avis::error_domain::generic);
            CHECK(validated.error().code == static_cast<std::int32_t>(avis::generic_error_kind::invalid_configuration));
            CHECK(validated.error().message.contains("outside the allowed range"));
        }

        CHECK(validate_delta_time(500us).error().message.contains("500 us"));
        CHECK(validate_delta_time(101ms).error().message.contains("101 ms"));
    }

    SECTION("validate_parsed_delta_time: a parsed literal must be a whole number of nanoseconds")
    {
        using fractional = std::chrono::duration<double, std::nano>;
        using fractional_ms = std::chrono::duration<double, std::milli>;

        const auto whole = validate_parsed_delta_time(fractional_ms{ 2.5 });
        REQUIRE(whole.has_value());
        CHECK(*whole == 2'500us);

        const auto partial = validate_parsed_delta_time(fractional{ 2'000'000.5 });
        REQUIRE_FALSE(partial.has_value());
        CHECK(partial.error().message.contains("whole number of nanoseconds"));

        CHECK_FALSE(validate_parsed_delta_time(fractional_ms{ 0.5 }).has_value());
        CHECK_FALSE(validate_parsed_delta_time(fractional{ std::numeric_limits<double>::quiet_NaN() }).has_value());
        CHECK_FALSE(validate_parsed_delta_time(fractional{ std::numeric_limits<double>::infinity() }).has_value());
    }
}

TEST_CASE("simulation time: step_at_or_before", "[simulation][unit]")
{
    STATIC_REQUIRE(step_at_or_before(0ns, 20ms) == 0);
    STATIC_REQUIRE(step_at_or_before(19'999'999ns, 20ms) == 0);
    STATIC_REQUIRE(step_at_or_before(20ms, 20ms) == 1);
    STATIC_REQUIRE(step_at_or_before(12'345ms, 20ms) == 617);
    STATIC_REQUIRE(step_at_or_before(-5ms, 20ms) == 0);

    // The largest k with t_k <= t, for every t around a few step boundaries
    for (std::int64_t ms = 0; ms <= 200; ++ms)
    {
        const simulation_duration t = std::chrono::milliseconds{ ms };
        const step_index k = step_at_or_before(t, 20ms);
        CHECK(time_of_step(k, 20ms) <= t);
        CHECK(time_of_step(k + 1, 20ms) > t);
    }
}

TEST_CASE("simulation time: step_count_for", "[simulation][unit]")
{
    STATIC_REQUIRE(step_count_for(1200 * 100ms, 20ms) == 6001);
    STATIC_REQUIRE(step_count_for(20ms, 20ms) == 2);
    STATIC_REQUIRE(step_count_for(0ns, 20ms) == 1);

    // A duration that isn't a multiple of delta time rounds up: the last step reaches or passes the end
    STATIC_REQUIRE(step_count_for(1ms, 20ms) == 2);
    STATIC_REQUIRE(step_count_for(120'001ms, 20ms) == 6002);
    STATIC_REQUIRE(step_count_for(119'999ms, 20ms) == 6001);

    for (std::int64_t ms = 1; ms <= 200; ++ms)
    {
        const simulation_duration duration = std::chrono::milliseconds{ ms };
        const step_index count = step_count_for(duration, 20ms);
        CHECK(time_of_step(count - 1, 20ms) >= duration);
        CHECK(time_of_step(count - 2, 20ms) < duration);
    }
}

TEST_CASE("simulation time: format_simulation_time", "[simulation][unit]")
{
    CHECK(format_simulation_time(12'340ms) == "12.340 s");
    CHECK(format_simulation_time(0ns) == "0.000 s");
    CHECK(format_simulation_time(5ms) == "0.005 s");
    CHECK(format_simulation_time(3'600s) == "3600.000 s");

    // Milliseconds, truncated toward zero
    CHECK(format_simulation_time(12'340'999'999ns) == "12.340 s");
    CHECK(format_simulation_time(-1'500ms) == "-1.500 s");
    CHECK(format_simulation_time(-500us) == "0.000 s");
}
