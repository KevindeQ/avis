// The virtual clock's state machine (docs/tasks/14-simulation-core.md §14.2)

#include "avis/simulation/clock.h"

#include "helpers/recorded_assertions.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

using namespace avis::simulation;

namespace
{
    constexpr std::array all_states{ clock_state::stopped, clock_state::loading, clock_state::running, clock_state::paused };

    enum class clock_event
    {
        start,
        run_ready,
        load_failed,
        pause,
        marker,
        failure,
        fault,
        resume,
        retry_succeeded,
        stop,
        end_of_data,
        single_step
    };

    constexpr std::array all_events{ clock_event::start,
        clock_event::run_ready,
        clock_event::load_failed,
        clock_event::pause,
        clock_event::marker,
        clock_event::failure,
        clock_event::fault,
        clock_event::resume,
        clock_event::retry_succeeded,
        clock_event::stop,
        clock_event::end_of_data,
        clock_event::single_step };

    std::string_view name_of(const clock_event event)
    {
        constexpr std::array<std::string_view, 12> names{ "start",
            "run_ready",
            "load_failed",
            "pause",
            "marker",
            "failure",
            "fault",
            "resume",
            "retry_succeeded",
            "stop",
            "end_of_data",
            "single_step" };
        return names[static_cast<std::size_t>(event)];
    }

    avis::result<void> send(simulation_clock_state& clock, const clock_event event)
    {
        switch (event)
        {
        case clock_event::start:
            return clock.start({});
        case clock_event::run_ready:
            return clock.run_ready();
        case clock_event::load_failed:
            return clock.load_failed();
        case clock_event::pause:
            return clock.pause();
        case clock_event::marker:
            return clock.marker("contact_start", 42);
        case clock_event::failure:
            return clock.failure("world: step 42 timed out");
        case clock_event::fault:
            return clock.fault("host ego: the model faulted");
        case clock_event::resume:
            return clock.resume();
        case clock_event::retry_succeeded:
            return clock.retry_succeeded();
        case clock_event::stop:
            return clock.stop();
        case clock_event::end_of_data:
            return clock.end_of_data();
        case clock_event::single_step:
            return clock.single_step();
        }
        return {};
    }

    // A clock brought to the given state through accepted events
    simulation_clock_state clock_in(const clock_state state)
    {
        simulation_clock_state clock;
        if (state == clock_state::stopped)
        {
            return clock;
        }
        REQUIRE(clock.start({}).has_value());
        if (state == clock_state::loading)
        {
            return clock;
        }
        REQUIRE(clock.run_ready().has_value());
        if (state == clock_state::running)
        {
            return clock;
        }
        REQUIRE(clock.pause().has_value());
        return clock;
    }

    // 03 §3's diagram, plus single_step in paused (which stays paused)
    const std::map<std::pair<clock_state, clock_event>, clock_state>& accepted()
    {
        static const std::map<std::pair<clock_state, clock_event>, clock_state> table{
            { { clock_state::stopped, clock_event::start }, clock_state::loading },
            { { clock_state::loading, clock_event::run_ready }, clock_state::running },
            { { clock_state::loading, clock_event::load_failed }, clock_state::stopped },
            { { clock_state::running, clock_event::pause }, clock_state::paused },
            { { clock_state::running, clock_event::marker }, clock_state::paused },
            { { clock_state::running, clock_event::failure }, clock_state::paused },
            { { clock_state::running, clock_event::fault }, clock_state::paused },
            { { clock_state::paused, clock_event::resume }, clock_state::running },
            { { clock_state::paused, clock_event::retry_succeeded }, clock_state::running },
            { { clock_state::running, clock_event::stop }, clock_state::stopped },
            { { clock_state::paused, clock_event::stop }, clock_state::stopped },
            { { clock_state::running, clock_event::end_of_data }, clock_state::stopped },
            { { clock_state::paused, clock_event::single_step }, clock_state::paused },
        };
        return table;
    }
} // namespace

TEST_CASE("simulation clock: starts stopped", "[simulation][unit]")
{
    const simulation_clock_state clock;
    CHECK(clock.state() == clock_state::stopped);
    CHECK_FALSE(clock.ticks());
    CHECK(clock.editing_allowed());
    CHECK_FALSE(clock.pause_reason().has_value());
    CHECK_FALSE(clock.single_step_pending());
}

TEST_CASE("simulation clock: every (state, event) pair, exhaustively", "[simulation][unit]")
{
    for (const clock_state state : all_states)
    {
        for (const clock_event event : all_events)
        {
            CAPTURE(to_string(state), name_of(event));

            simulation_clock_state clock = clock_in(state);
            std::vector<std::pair<clock_state, clock_state>> changes;
            clock.on_state_changed([&](const clock_state previous, const clock_state next)
                { changes.emplace_back(previous, next); });

            const auto outcome = send(clock, event);
            const auto found = accepted().find({ state, event });
            if (found != accepted().end())
            {
                REQUIRE(outcome.has_value());
                CHECK(clock.state() == found->second);
                if (found->second != state)
                {
                    REQUIRE(changes.size() == 1);
                    CHECK(changes[0] == std::pair{ state, found->second });
                }
                else
                {
                    CHECK(changes.empty());
                }
            }
            else
            {
                REQUIRE_FALSE(outcome.has_value());
                CHECK(outcome.error().domain == avis::error_domain::generic);
                CHECK(outcome.error().code == static_cast<std::int32_t>(avis::generic_error_kind::logic_error));
                CHECK(outcome.error().message ==
                      std::format("{} isn't allowed while {}", name_of(event), to_string(state)));
                CHECK(clock.state() == state);
                CHECK(changes.empty());
            }
        }
    }
}

TEST_CASE("simulation clock: a failed validation keeps the clock stopped", "[simulation][unit]")
{
    simulation_clock_state clock;
    const avis::result<void> invalid =
        std::unexpected{ avis::make_error(avis::generic_error_kind::invalid_configuration, "spawn 'north' is missing") };

    const auto outcome = clock.start(invalid);
    REQUIRE_FALSE(outcome.has_value());
    CHECK(outcome.error().code == static_cast<std::int32_t>(avis::generic_error_kind::invalid_configuration));
    CHECK(outcome.error().message == "spawn 'north' is missing");
    CHECK(clock.state() == clock_state::stopped);

    // A start in another state is a logic error, whatever the validation says
    REQUIRE(clock.start({}).has_value());
    const auto again = clock.start(invalid);
    REQUIRE_FALSE(again.has_value());
    CHECK(again.error().code == static_cast<std::int32_t>(avis::generic_error_kind::logic_error));
    CHECK(clock.state() == clock_state::loading);
}

TEST_CASE("simulation clock: single step", "[simulation][unit]")
{
    simulation_clock_state clock = clock_in(clock_state::paused);
    CHECK_FALSE(clock.ticks());
    CHECK_FALSE(clock.consume_single_step());

    REQUIRE(clock.single_step().has_value());
    CHECK(clock.state() == clock_state::paused);
    CHECK(clock.single_step_pending());
    CHECK(clock.ticks());

    SECTION("a second request while one is pending is rejected")
    {
        const auto again = clock.single_step();
        REQUIRE_FALSE(again.has_value());
        CHECK(again.error().code == static_cast<std::int32_t>(avis::generic_error_kind::logic_error));
        CHECK(clock.single_step_pending());
    }

    SECTION("ticks() is true until it's consumed")
    {
        CHECK(clock.ticks());
        CHECK(clock.consume_single_step());
        CHECK_FALSE(clock.ticks());
        CHECK_FALSE(clock.consume_single_step());

        // And another one can follow
        REQUIRE(clock.single_step().has_value());
        CHECK(clock.ticks());
    }

    SECTION("leaving paused drops a pending single step")
    {
        REQUIRE(clock.resume().has_value());
        CHECK_FALSE(clock.single_step_pending());
        REQUIRE(clock.pause().has_value());
        CHECK_FALSE(clock.ticks());
    }

    SECTION("stop drops it too")
    {
        REQUIRE(clock.stop().has_value());
        CHECK_FALSE(clock.single_step_pending());
        CHECK_FALSE(clock.ticks());
    }
}

TEST_CASE("simulation clock: ticks() and editing_allowed() per state", "[simulation][unit]")
{
    for (const clock_state state : all_states)
    {
        CAPTURE(to_string(state));
        const simulation_clock_state clock = clock_in(state);
        CHECK(clock.ticks() == (state == clock_state::running));
        CHECK(clock.editing_allowed() == (state == clock_state::stopped));
    }
}

TEST_CASE("simulation clock: pause reasons", "[simulation][unit]")
{
    simulation_clock_state clock = clock_in(clock_state::running);

    SECTION("user")
    {
        REQUIRE(clock.pause().has_value());
        REQUIRE(clock.pause_reason().has_value());
        CHECK(*clock.pause_reason() == pause_reason{ .cause = pause_cause::user });
    }

    SECTION("marker, with its kind and step")
    {
        REQUIRE(clock.marker("model_event", 617, "lane_change").has_value());
        REQUIRE(clock.pause_reason().has_value());
        CHECK(clock.pause_reason()->cause == pause_cause::marker);
        CHECK(clock.pause_reason()->marker_kind == "model_event");
        CHECK(clock.pause_reason()->step == 617);
        CHECK(clock.pause_reason()->message == "lane_change");
    }

    SECTION("a failure keeps its message until resume")
    {
        REQUIRE(clock.failure("world: step 42 timed out").has_value());
        REQUIRE(clock.pause_reason().has_value());
        CHECK(clock.pause_reason()->cause == pause_cause::failure);
        CHECK(clock.pause_reason()->message == "world: step 42 timed out");

        // Rejected events and single steps don't touch it
        CHECK_FALSE(clock.pause().has_value());
        CHECK_FALSE(clock.failure("another").has_value());
        REQUIRE(clock.single_step().has_value());
        CHECK(clock.consume_single_step());
        REQUIRE(clock.pause_reason().has_value());
        CHECK(clock.pause_reason()->message == "world: step 42 timed out");

        REQUIRE(clock.retry_succeeded().has_value());
        CHECK_FALSE(clock.pause_reason().has_value());
    }

    SECTION("fault")
    {
        REQUIRE(clock.fault("host ego: the model faulted").has_value());
        REQUIRE(clock.pause_reason().has_value());
        CHECK(clock.pause_reason()->cause == pause_cause::fault);
        CHECK(clock.pause_reason()->message == "host ego: the model faulted");
        REQUIRE(clock.resume().has_value());
        CHECK_FALSE(clock.pause_reason().has_value());
    }

    SECTION("stop clears it")
    {
        REQUIRE(clock.pause().has_value());
        REQUIRE(clock.stop().has_value());
        CHECK_FALSE(clock.pause_reason().has_value());
    }
}

TEST_CASE("simulation clock: listeners see every change once, in order", "[simulation][unit]")
{
    simulation_clock_state clock;
    std::vector<std::pair<clock_state, clock_state>> first;
    std::vector<std::pair<clock_state, clock_state>> second;
    std::vector<int> order;
    clock.on_state_changed(
        [&](const clock_state previous, const clock_state next)
        {
            first.emplace_back(previous, next);
            order.push_back(1);
        });
    clock.on_state_changed(
        [&](const clock_state previous, const clock_state next)
        {
            second.emplace_back(previous, next);
            order.push_back(2);
        });

    // Seen inside the event call, with the new state already set
    std::optional<clock_state> seen_inside;
    clock.on_state_changed([&](clock_state, clock_state) { seen_inside = clock.state(); });

    REQUIRE(clock.start({}).has_value());
    CHECK(seen_inside == clock_state::loading);
    REQUIRE(clock.run_ready().has_value());
    REQUIRE(clock.pause().has_value());
    CHECK(seen_inside == clock_state::paused);
    REQUIRE(clock.single_step().has_value()); // no change
    REQUIRE(clock.resume().has_value());
    CHECK_FALSE(clock.run_ready().has_value()); // rejected: no change
    REQUIRE(clock.end_of_data().has_value());

    const std::vector<std::pair<clock_state, clock_state>> expected{
        { clock_state::stopped, clock_state::loading },
        { clock_state::loading, clock_state::running },
        { clock_state::running, clock_state::paused },
        { clock_state::paused, clock_state::running },
        { clock_state::running, clock_state::stopped },
    };
    CHECK(first == expected);
    CHECK(second == expected);
    CHECK(order == std::vector<int>{ 1, 2, 1, 2, 1, 2, 1, 2, 1, 2 });
}

TEST_CASE("simulation clock: a listener can't send an event", "[simulation][unit]")
{
    simulation_clock_state clock;
    std::optional<avis::result<void>> nested;
    clock.on_state_changed(
        [&](clock_state, const clock_state next)
        {
            if (next == clock_state::loading)
            {
                nested = clock.load_failed();
            }
        });

    const avis::tests::recorded_assertions assertions;
    REQUIRE(clock.start({}).has_value());
    REQUIRE(nested.has_value());
    CHECK_FALSE(nested->has_value());
    CHECK(clock.state() == clock_state::loading);
#ifndef NDEBUG
    CHECK(assertions.contains("a state listener sent an event"));
#endif
}

TEST_CASE("simulation clock: a moved clock keeps its state and listeners", "[simulation][unit]")
{
    simulation_clock_state source;
    int changes = 0;
    source.on_state_changed([&](clock_state, clock_state) { ++changes; });
    REQUIRE(source.start({}).has_value());

    simulation_clock_state moved = std::move(source);
    CHECK(moved.state() == clock_state::loading);
    REQUIRE(moved.run_ready().has_value());
    CHECK(changes == 2);
}

TEST_CASE("simulation clock: names", "[simulation][unit]")
{
    CHECK(to_string(clock_state::stopped) == "stopped");
    CHECK(to_string(clock_state::loading) == "loading");
    CHECK(to_string(clock_state::running) == "running");
    CHECK(to_string(clock_state::paused) == "paused");
    CHECK(to_string(pause_cause::user) == "user");
    CHECK(to_string(pause_cause::marker) == "marker");
    CHECK(to_string(pause_cause::failure) == "failure");
    CHECK(to_string(pause_cause::fault) == "fault");
}
