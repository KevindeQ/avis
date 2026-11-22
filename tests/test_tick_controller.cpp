// The tick controller (docs/tasks/14-simulation-core.md §14.5): scripted scenarios with a fake wall clock and a fake
// World that answers through the controller's inputs

#include "avis/simulation/tick_controller.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <random>
#include <vector>

using namespace avis::simulation;
using namespace std::chrono_literals;

namespace
{
    const wall_time_point wall_origin = wall_time_point{} + 1h;
    constexpr simulation_duration delta_time = 20ms;

    simulation_duration t(const step_index k)
    {
        return time_of_step(k, delta_time);
    }

    marker make_marker(const marker_kind kind, std::string name = {})
    {
        return { .kind = kind, .host_id = "host-a", .name = std::move(name), .message = {}, .step = 0 };
    }

    pause_set pauses_of(std::initializer_list<marker_kind> kinds)
    {
        pause_set set;
        for (const marker_kind kind : kinds)
        {
            set.add(kind);
        }
        return set;
    }

    bool is_logic_error(const avis::result<tick_actions>& outcome)
    {
        return !outcome && outcome.error().code == static_cast<std::int32_t>(avis::generic_error_kind::logic_error);
    }

    struct sent_step
    {
        send_step_action action;
        wall_time_point wall;
    };

    // A fake World: each sent step commits `latency` after it's sent (at the first tick at or after that), with the
    // markers listed for it; the last step (step_count - 1) answers end_of_data. The loop ticks the wall clock and
    // calls update, as the simulation thread would after its wait.
    struct fake_run
    {
        tick_controller controller;
        wall_time_point now = wall_origin;
        step_index step_count = 50;
        std::function<std::chrono::nanoseconds(step_index)> latency = [](step_index) { return 0ns; };
        std::function<std::chrono::nanoseconds()> tick = [] { return std::chrono::nanoseconds{ 1ms }; };
        std::map<step_index, std::vector<marker>> markers;
        bool answers = true; // false: the World stays silent

        std::optional<std::pair<step_index, wall_time_point>> pending;
        std::vector<sent_step> sent;
        std::vector<publish_snapshot_action> published;
        std::vector<time_anchor> republished;
        std::vector<clock_state> states;

        explicit fake_run(pause_set pauses = {}) : controller{ std::move(pauses) } {}

        void apply(const tick_actions& actions)
        {
            if (actions.state_changed)
            {
                states.push_back(*actions.state_changed);
            }
            if (actions.publish_snapshot)
            {
                published.push_back(*actions.publish_snapshot);
            }
            if (actions.republish)
            {
                republished.push_back(*actions.republish);
            }
            if (actions.send_step)
            {
                // One step in flight: a send while one is pending would be a protocol violation
                CHECK_FALSE(pending);
                sent.push_back({ *actions.send_step, now });
                if (answers)
                {
                    pending = { actions.send_step->step, now + latency(actions.send_step->step) };
                }
            }
        }

        void apply(const avis::result<tick_actions>& outcome)
        {
            REQUIRE(outcome);
            apply(*outcome);
        }

        void deliver()
        {
            if (!pending || now < pending->second)
            {
                return;
            }
            const step_index k = pending->first;
            pending.reset();
            const std::vector<marker>& step_markers = markers[k];
            if (k + 1 == step_count)
            {
                apply(controller.end_of_data(k, now, step_markers));
            }
            else
            {
                apply(controller.step_committed(k, now, step_markers));
            }
        }

        void start()
        {
            const avis::result<tick_actions> started = controller.start({}, delta_time, now);
            REQUIRE(started);
            CHECK(started->send_load);
            apply(started);
            apply(controller.load_completed(true, step_count, now));
        }

        // Ticks until `until`, delivering commits and calling update after each tick
        void run_until(const wall_time_point until)
        {
            while (now < until)
            {
                now = std::min(until, now + tick());
                deliver();
                apply(controller.update(now));
            }
        }

        void run_for(const std::chrono::nanoseconds duration)
        {
            run_until(now + duration);
        }

        // Runs until the clock stops, at most `limit`
        void run_to_end(const std::chrono::nanoseconds limit = 1h)
        {
            const wall_time_point until = now + limit;
            while (now < until && controller.state() != clock_state::stopped)
            {
                run_for(tick());
            }
        }
    };

    // A controller driven by hand: started, loaded and step 0 committed at wall_origin, so it's running with k_c = 0
    // and T = 0
    tick_controller running_controller(pause_set pauses = {})
    {
        tick_controller controller{ std::move(pauses) };
        REQUIRE(controller.start({}, delta_time, wall_origin));
        const avis::result<tick_actions> loaded = controller.load_completed(true, 1000, wall_origin);
        REQUIRE(loaded);
        REQUIRE(loaded->send_step);
        REQUIRE(loaded->send_step->step == 0);
        const avis::result<tick_actions> committed = controller.step_committed(0, wall_origin);
        REQUIRE(committed);
        REQUIRE(committed->state_changed == clock_state::running);
        REQUIRE(controller.state() == clock_state::running);
        return controller;
    }

    // Sends and commits step k at wall: update(wall) must send k, then k commits at the same wall time
    tick_actions send_and_commit(tick_controller& controller, const step_index k, const wall_time_point wall)
    {
        const tick_actions update = controller.update(wall);
        REQUIRE(update.send_step);
        REQUIRE(update.send_step->step == k);
        const avis::result<tick_actions> committed = controller.step_committed(k, wall);
        REQUIRE(committed);
        return *committed;
    }
} // namespace

TEST_CASE("tick_controller: start to end", "[simulation][unit]")
{
    fake_run run;
    run.step_count = 50;
    REQUIRE(run.controller.state() == clock_state::stopped);

    const avis::result<tick_actions> started = run.controller.start({}, delta_time, run.now);
    REQUIRE(started);
    CHECK(started->send_load);
    CHECK_FALSE(started->send_step); // nothing before the load completes
    CHECK(started->state_changed == clock_state::loading);
    run.apply(started);
    CHECK(run.controller.update(run.now + 1s).none());

    // Step 0 right after the load (02 §7.2 rule 4)
    const avis::result<tick_actions> loaded = run.controller.load_completed(true, run.step_count, run.now);
    REQUIRE(loaded);
    REQUIRE(loaded->send_step);
    CHECK(loaded->send_step->step == 0);
    CHECK(loaded->send_step->simulation_time == 0ns);
    CHECK(loaded->send_step->delta_time == delta_time);
    run.apply(loaded);
    CHECK(run.controller.state() == clock_state::loading);

    // The clock runs once step 0 commits
    run.run_for(1ms);
    CHECK(run.controller.state() == clock_state::running);
    CHECK(run.controller.committed_step() == 0);
    CHECK(run.controller.step_count() == 50);

    run.run_to_end();
    CHECK(run.controller.state() == clock_state::stopped);
    CHECK(run.states == std::vector{ clock_state::loading, clock_state::running, clock_state::stopped });

    // Steps 0 to 49, once each, at their times, every 20 ms after step 0
    REQUIRE(run.sent.size() == 50);
    for (step_index k = 0; k < 50; ++k)
    {
        CHECK(run.sent[k].action == send_step_action{ .step = k, .simulation_time = t(k), .delta_time = delta_time });
        if (k >= 2)
        {
            CHECK(run.sent[k].wall - run.sent[k - 1].wall == 20ms);
        }
    }

    // The end of data held the anchor at t_49
    CHECK(run.controller.committed_step() == 49);
    CHECK(run.controller.committed_time() == t(49));
    REQUIRE(run.published.size() == 50);
    CHECK(run.published.back().step == 49);
    CHECK(run.published.back().anchor.t_base == t(49));
    CHECK(run.published.back().anchor.rate == 0.0);
    CHECK_FALSE(run.controller.pause_reason());

    // Nothing more is sent
    run.run_for(1s);
    CHECK(run.sent.size() == 50);
}

TEST_CASE("tick_controller: the anchor of a commit while running", "[simulation][unit]")
{
    tick_controller controller = running_controller();
    const tick_actions committed = send_and_commit(controller, 1, wall_origin + 20ms);
    REQUIRE(committed.publish_snapshot);
    CHECK(committed.publish_snapshot->step == 1);
    CHECK(committed.publish_snapshot->anchor.t_base == t(0));
    CHECK(committed.publish_snapshot->anchor.wall_base == wall_origin + 20ms);
    CHECK(committed.publish_snapshot->anchor.rate == Catch::Approx(1.0));
    CHECK(controller.anchor().t_base == t(0));
    CHECK(controller.effective_speed() == Catch::Approx(1.0));

    // The next step is due at t_2
    REQUIRE(committed.wake_at);
    CHECK(*committed.wake_at == wall_origin + 40ms);
    CHECK_FALSE(controller.update(wall_origin + 39ms).send_step);
}

TEST_CASE("tick_controller: pause on marker", "[simulation][unit]")
{
    const pause_set pauses = pauses_of({ marker_kind::contact_start });

    const auto run_once = [&pauses]
    {
        fake_run run{ pauses };
        run.markers[3] = { make_marker(marker_kind::warning) };
        run.markers[7] = { make_marker(marker_kind::warning), make_marker(marker_kind::contact_start, "obstacle") };
        run.start();
        run.run_for(1s);
        return run;
    };

    fake_run first = run_once();
    CHECK(first.controller.state() == clock_state::paused);
    REQUIRE(first.controller.pause_reason());
    CHECK(first.controller.pause_reason()->cause == pause_cause::marker);
    CHECK(first.controller.pause_reason()->marker_kind == "contact_start");
    CHECK(first.controller.pause_reason()->step == 7);
    CHECK(first.controller.pause_reason()->message == "obstacle");

    // Step 7 is on screen: the anchor is held at t_7
    CHECK(first.controller.committed_step() == 7);
    REQUIRE_FALSE(first.published.empty());
    CHECK(first.published.back().step == 7);
    CHECK(first.published.back().anchor.t_base == t(7));
    CHECK(first.published.back().anchor.rate == 0.0);
    CHECK(first.sent.size() == 8); // nothing after step 7

    // The warning at step 3 changed nothing
    CHECK(first.published[3].anchor.t_base == t(2));
    CHECK(first.published[3].anchor.rate > 0.0);

    // Running again from step 0 with the same commits pauses at the same step
    fake_run second = run_once();
    CHECK(second.controller.committed_step() == 7);
    CHECK(second.controller.pause_reason() == first.controller.pause_reason());

    // And again on the same controller, after a stop
    REQUIRE(first.controller.stop(first.now));
    first.sent.clear();
    first.published.clear();
    first.start();
    first.run_for(1s);
    CHECK(first.controller.state() == clock_state::paused);
    CHECK(first.controller.committed_step() == 7);
    CHECK(first.sent.size() == 8);
}

TEST_CASE("tick_controller: markers that don't match change nothing", "[simulation][unit]")
{
    fake_run run{ pauses_of({ marker_kind::left_drivable }) };
    run.step_count = 20;
    for (step_index k = 1; k < 20; ++k)
    {
        run.markers[k] = { make_marker(marker_kind::contact_start), make_marker(marker_kind::model_event, "x") };
    }
    run.start();
    run.run_to_end();
    CHECK(run.sent.size() == 20);
    CHECK(run.states == std::vector{ clock_state::loading, clock_state::running, clock_state::stopped });
}

TEST_CASE("tick_controller: a host_fault marker always pauses, as a fault", "[simulation][unit]")
{
    fake_run run; // an empty pause set
    marker fault = make_marker(marker_kind::host_fault);
    fault.message = "planner threw";
    run.markers[4] = { fault };
    run.start();
    run.run_for(1s);

    CHECK(run.controller.state() == clock_state::paused);
    CHECK(run.controller.faulted());
    REQUIRE(run.controller.pause_reason());
    CHECK(run.controller.pause_reason()->cause == pause_cause::fault);
    CHECK(run.controller.pause_reason()->message == "planner threw");
    CHECK(run.published.back().anchor.t_base == t(4));
    CHECK(run.published.back().anchor.rate == 0.0);

    // After a fault, only stop or a new start leave the run
    CHECK(is_logic_error(run.controller.resume(run.now)));
    CHECK(is_logic_error(run.controller.single_step(run.now)));
    CHECK(is_logic_error(run.controller.retry(run.now)));
    const avis::result<tick_actions> stopped = run.controller.stop(run.now);
    REQUIRE(stopped);
    CHECK(stopped->send_unload);
    CHECK(run.controller.state() == clock_state::stopped);
}

TEST_CASE("tick_controller: one step in flight", "[simulation][unit]")
{
    fake_run run;
    run.step_count = 1000;
    run.latency = [](const step_index k) { return k == 0 ? 0ns : std::chrono::nanoseconds{ 100ms }; };
    run.start();
    run.run_for(5s + 1ms);

    // A slow commit never produces a second send (the fake World checks it), and steps follow the commits
    CHECK(run.controller.state() == clock_state::running);
    CHECK(run.sent.size() == 51); // step 0, then one per 100 ms
    for (std::size_t i = 2; i < run.sent.size(); ++i)
    {
        CHECK(run.sent[i].wall - run.sent[i - 1].wall == 100ms);
    }
    // s_effective follows: 20 ms of simulation per 100 ms
    CHECK(run.controller.effective_speed() == Catch::Approx(0.2).epsilon(0.05));
}

TEST_CASE("tick_controller: pause and resume", "[simulation][unit]")
{
    tick_controller controller = running_controller();
    send_and_commit(controller, 1, wall_origin + 20ms);

    // Pause at +30 ms: the anchor snaps to t_1
    const avis::result<tick_actions> paused = controller.pause(wall_origin + 30ms);
    REQUIRE(paused);
    CHECK(paused->state_changed == clock_state::paused);
    REQUIRE(paused->republish);
    CHECK(paused->republish->t_base == t(1));
    CHECK(paused->republish->wall_base == wall_origin + 30ms);
    CHECK(paused->republish->rate == 0.0);
    CHECK_FALSE(paused->send_step);
    CHECK_FALSE(paused->wake_at);
    REQUIRE(controller.pause_reason());
    CHECK(controller.pause_reason()->cause == pause_cause::user);

    // Nothing happens while paused
    CHECK(controller.update(wall_origin + 5s).none());

    // Resume at +5 s: the anchor stays, and step 2 isn't sent until it's due, 10 ms later (T was at 30 ms)
    const avis::result<tick_actions> resumed = controller.resume(wall_origin + 5s);
    REQUIRE(resumed);
    CHECK(resumed->state_changed == clock_state::running);
    CHECK_FALSE(resumed->republish);
    CHECK_FALSE(resumed->send_step);
    REQUIRE(resumed->wake_at);
    CHECK(*resumed->wake_at == wall_origin + 5s + 10ms);
    CHECK(controller.anchor().t_base == t(1));
    CHECK(controller.anchor().rate == 0.0);

    CHECK_FALSE(controller.update(wall_origin + 5s + 9ms).send_step);
    const tick_actions due = controller.update(wall_origin + 5s + 10ms);
    REQUIRE(due.send_step);
    CHECK(due.send_step->step == 2);

    // The commit after the resume interpolates t_1 -> t_2 normally
    const avis::result<tick_actions> committed = controller.step_committed(2, wall_origin + 5s + 12ms);
    REQUIRE(committed);
    REQUIRE(committed->publish_snapshot);
    CHECK(committed->publish_snapshot->anchor.t_base == t(1));
    CHECK(committed->publish_snapshot->anchor.rate > 0.0);
    // The interval spanning the pause wasn't sampled
    CHECK(controller.effective_speed() == Catch::Approx(1.0));
}

TEST_CASE("tick_controller: a step in flight at the pause commits held", "[simulation][unit]")
{
    tick_controller controller = running_controller();
    REQUIRE(controller.update(wall_origin + 20ms).send_step);
    REQUIRE(controller.pause(wall_origin + 25ms));
    const avis::result<tick_actions> committed = controller.step_committed(1, wall_origin + 30ms);
    REQUIRE(committed);
    REQUIRE(committed->publish_snapshot);
    CHECK(committed->publish_snapshot->anchor.t_base == t(1));
    CHECK(committed->publish_snapshot->anchor.rate == 0.0);
    CHECK_FALSE(committed->send_step);
    CHECK(controller.state() == clock_state::paused);
}

TEST_CASE("tick_controller: single step", "[simulation][unit]")
{
    tick_controller controller = running_controller();
    send_and_commit(controller, 1, wall_origin + 20ms);
    REQUIRE(controller.pause(wall_origin + 30ms));

    // Exactly one step, sent at once
    const avis::result<tick_actions> stepped = controller.single_step(wall_origin + 1s);
    REQUIRE(stepped);
    REQUIRE(stepped->send_step);
    CHECK(stepped->send_step->step == 2);
    CHECK_FALSE(stepped->state_changed);
    CHECK(controller.state() == clock_state::paused);

    // A second request while the first is pending is refused
    CHECK(is_logic_error(controller.single_step(wall_origin + 1s)));

    // Its commit holds at the new t_k
    const avis::result<tick_actions> committed = controller.step_committed(2, wall_origin + 1s + 5ms);
    REQUIRE(committed);
    REQUIRE(committed->publish_snapshot);
    CHECK(committed->publish_snapshot->step == 2);
    CHECK(committed->publish_snapshot->anchor.t_base == t(2));
    CHECK(committed->publish_snapshot->anchor.wall_base == wall_origin + 1s + 5ms);
    CHECK(committed->publish_snapshot->anchor.rate == 0.0);
    CHECK_FALSE(committed->send_step);
    CHECK(controller.update(wall_origin + 10s).none());
    CHECK(controller.state() == clock_state::paused);
    CHECK(controller.pause_reason()->cause == pause_cause::user);

    // And the next single step sends step 3
    const avis::result<tick_actions> again = controller.single_step(wall_origin + 11s);
    REQUIRE(again);
    REQUIRE(again->send_step);
    CHECK(again->send_step->step == 3);
}

TEST_CASE("tick_controller: a single step dropped by resume isn't sent early", "[simulation][unit]")
{
    tick_controller controller = running_controller();
    REQUIRE(controller.update(wall_origin + 20ms).send_step); // step 1 in flight
    REQUIRE(controller.pause(wall_origin + 21ms));
    REQUIRE(controller.single_step(wall_origin + 22ms)); // waits for step 1
    REQUIRE(controller.resume(wall_origin + 23ms)); // drops it
    const avis::result<tick_actions> committed = controller.step_committed(1, wall_origin + 24ms);
    REQUIRE(committed);
    CHECK_FALSE(committed->send_step); // step 2 is due at T = t_2 only
    CHECK(controller.state() == clock_state::running);
}

TEST_CASE("tick_controller: a single step reaching the end stops the clock", "[simulation][unit]")
{
    fake_run run;
    run.step_count = 4;
    run.start();
    run.run_for(42ms); // steps 0 to 2 committed
    REQUIRE(run.controller.committed_step() == 2);
    run.apply(run.controller.pause(run.now));
    run.apply(run.controller.single_step(run.now));
    run.run_for(1ms);
    CHECK(run.controller.state() == clock_state::stopped);
    CHECK(run.controller.committed_step() == 3);
    CHECK(run.published.back().anchor.t_base == t(3));
}

TEST_CASE("tick_controller: a failure pauses, and retry re-sends the step", "[simulation][unit]")
{
    tick_controller controller = running_controller();
    send_and_commit(controller, 1, wall_origin + 20ms);
    const tick_actions sent = controller.update(wall_origin + 40ms);
    REQUIRE(sent.send_step);
    const send_step_action step_2 = *sent.send_step;

    // Silence: the coordinator reports a failure
    const avis::result<tick_actions> failed =
        controller.step_failed(step_failure_kind::failure, "World silent for 5 s", wall_origin + 5s);
    REQUIRE(failed);
    CHECK(failed->state_changed == clock_state::paused);
    REQUIRE(failed->republish);
    CHECK(failed->republish->t_base == t(1));
    CHECK(failed->republish->rate == 0.0);
    REQUIRE(controller.pause_reason());
    CHECK(controller.pause_reason()->cause == pause_cause::failure);
    CHECK(controller.pause_reason()->message == "World silent for 5 s");
    CHECK(controller.failed_step() == 2);
    CHECK_FALSE(controller.faulted());

    // Resume and single step wait for the retry
    CHECK(is_logic_error(controller.resume(wall_origin + 6s)));
    CHECK(is_logic_error(controller.single_step(wall_origin + 6s)));

    // Retry re-sends the same step; the clock runs again when it commits
    const avis::result<tick_actions> retried = controller.retry(wall_origin + 6s);
    REQUIRE(retried);
    REQUIRE(retried->send_step);
    CHECK(*retried->send_step == step_2);
    CHECK(controller.state() == clock_state::paused);
    CHECK(is_logic_error(controller.retry(wall_origin + 6s)));

    const avis::result<tick_actions> committed = controller.step_committed(2, wall_origin + 6s + 3ms);
    REQUIRE(committed);
    CHECK(committed->state_changed == clock_state::running);
    CHECK_FALSE(controller.pause_reason());
    CHECK_FALSE(controller.failed_step());
    REQUIRE(committed->publish_snapshot);
    CHECK(committed->publish_snapshot->anchor.t_base == t(1));

    // And steps follow at Δt again
    REQUIRE(committed->wake_at);
    CHECK(controller.update(*committed->wake_at).send_step.value().step == 3);
}

TEST_CASE("tick_controller: a late commit of the failed step is accepted", "[simulation][unit]")
{
    tick_controller controller = running_controller();
    send_and_commit(controller, 1, wall_origin + 20ms);
    REQUIRE(controller.update(wall_origin + 40ms).send_step);
    REQUIRE(controller.step_failed(step_failure_kind::failure, "silent", wall_origin + 5s));

    // Step 2 completes before the user acts (02 §8): committed, held, still paused
    const avis::result<tick_actions> late = controller.step_committed(2, wall_origin + 5s + 500ms);
    REQUIRE(late);
    REQUIRE(late->publish_snapshot);
    CHECK(late->publish_snapshot->anchor.t_base == t(2));
    CHECK(late->publish_snapshot->anchor.rate == 0.0);
    CHECK(controller.state() == clock_state::paused);
    CHECK_FALSE(controller.failed_step());
    CHECK(controller.committed_step() == 2);

    // Retry commits nothing more: the clock runs again without re-sending
    const avis::result<tick_actions> retried = controller.retry(wall_origin + 6s);
    REQUIRE(retried);
    CHECK(retried->state_changed == clock_state::running);
    CHECK_FALSE(retried->send_step);
    REQUIRE(retried->wake_at);
    CHECK(controller.update(*retried->wake_at).send_step.value().step == 3);
}

TEST_CASE("tick_controller: a failed step fault pauses for good", "[simulation][unit]")
{
    tick_controller controller = running_controller();
    REQUIRE(controller.update(wall_origin + 20ms).send_step);
    const avis::result<tick_actions> faulted =
        controller.step_failed(step_failure_kind::fault, "host-a: data_error", wall_origin + 21ms);
    REQUIRE(faulted);
    REQUIRE(faulted->republish);
    CHECK(faulted->republish->t_base == t(0));
    CHECK(controller.pause_reason()->cause == pause_cause::fault);
    CHECK(controller.faulted());
    CHECK_FALSE(controller.failed_step());
    CHECK(is_logic_error(controller.retry(wall_origin + 1s)));
    CHECK(is_logic_error(controller.resume(wall_origin + 1s)));
    // A late report of the faulted step isn't a commit
    CHECK(is_logic_error(controller.step_committed(1, wall_origin + 1s)));
}

TEST_CASE("tick_controller: load failures stop the clock", "[simulation][unit]")
{
    SECTION("the load fails")
    {
        tick_controller controller;
        REQUIRE(controller.start({}, delta_time, wall_origin));
        const avis::result<tick_actions> failed = controller.load_completed(false, 0, wall_origin + 1s);
        REQUIRE(failed);
        CHECK(failed->send_unload);
        CHECK_FALSE(failed->send_step);
        CHECK(failed->state_changed == clock_state::stopped);
    }
    SECTION("step 0 fails")
    {
        tick_controller controller;
        REQUIRE(controller.start({}, delta_time, wall_origin));
        REQUIRE(controller.load_completed(true, 10, wall_origin));
        const avis::result<tick_actions> failed =
            controller.step_failed(step_failure_kind::failure, "silent", wall_origin + 5s);
        REQUIRE(failed);
        CHECK(failed->send_unload);
        CHECK(controller.state() == clock_state::stopped);
    }
    SECTION("a failed validation or a bad timestep doesn't start")
    {
        tick_controller controller;
        const avis::result<void> invalid =
            std::unexpected{ avis::make_error(avis::generic_error_kind::invalid_configuration, "spawn missing") };
        const avis::result<tick_actions> refused = controller.start(invalid, delta_time, wall_origin);
        REQUIRE_FALSE(refused);
        CHECK(refused.error().message == "spawn missing");
        CHECK_FALSE(controller.start({}, 500ms, wall_origin));
        CHECK(controller.state() == clock_state::stopped);
    }
}

TEST_CASE("tick_controller: stop", "[simulation][unit]")
{
    tick_controller controller = running_controller();
    send_and_commit(controller, 1, wall_origin + 20ms);
    REQUIRE(controller.update(wall_origin + 40ms).send_step);

    const avis::result<tick_actions> stopped = controller.stop(wall_origin + 45ms);
    REQUIRE(stopped);
    CHECK(stopped->state_changed == clock_state::stopped);
    CHECK(stopped->send_unload);
    REQUIRE(stopped->republish);
    CHECK(stopped->republish->t_base == t(1));
    CHECK(stopped->republish->rate == 0.0);

    // The step that was in flight is refused, and nothing is sent
    CHECK(is_logic_error(controller.step_committed(2, wall_origin + 50ms)));
    CHECK(controller.update(wall_origin + 10s).none());
}

TEST_CASE("tick_controller: presentation republishes are coalesced", "[simulation][unit]")
{
    SECTION("while paused, 50 changes within 16 ms give one republish")
    {
        tick_controller controller = running_controller();
        const wall_time_point paused_at = wall_origin + 30ms;
        REQUIRE(controller.pause(paused_at)->republish);
        const time_anchor held = controller.anchor();

        int republishes = 0;
        std::optional<wall_time_point> wake_at;
        for (int i = 0; i < 50; ++i)
        {
            const wall_time_point now = paused_at + std::chrono::microseconds{ 300 } * i; // within 15 ms
            const tick_actions changed = controller.presentation_changed(now);
            republishes += changed.republish ? 1 : 0;
            wake_at = changed.wake_at;
        }
        CHECK(republishes == 0);
        REQUIRE(wake_at);
        CHECK(*wake_at == paused_at + 16ms);

        const tick_actions due = controller.update(*wake_at);
        REQUIRE(due.republish);
        CHECK(*due.republish == held); // the same step and anchor
        CHECK_FALSE(controller.update(*wake_at + 1s).republish);
    }
    SECTION("the first change after a quiet period republishes at once")
    {
        tick_controller controller = running_controller();
        REQUIRE(controller.pause(wall_origin + 30ms));
        const tick_actions changed = controller.presentation_changed(wall_origin + 1s);
        CHECK(changed.republish);
    }
    SECTION("works when stopped")
    {
        tick_controller controller;
        CHECK(controller.presentation_changed(wall_origin).republish);
    }
    SECTION("a commit within the window gives none")
    {
        tick_controller controller = running_controller();
        REQUIRE(controller.presentation_changed(wall_origin + 10ms).republish); // starts the window
        CHECK_FALSE(controller.presentation_changed(wall_origin + 12ms).republish);

        const tick_actions committed = send_and_commit(controller, 1, wall_origin + 20ms);
        CHECK(committed.publish_snapshot);
        CHECK_FALSE(committed.republish);
        CHECK_FALSE(controller.update(wall_origin + 21ms).republish);
        CHECK_FALSE(controller.update(wall_origin + 30ms).republish);
    }
}

TEST_CASE("tick_controller: commands in the wrong state return errors and no actions", "[simulation][unit]")
{
    tick_controller controller = running_controller();
    const std::optional<step_index> committed = controller.committed_step();

    const avis::result<tick_actions> resumed = controller.resume(wall_origin + 1ms);
    CHECK(is_logic_error(resumed));
    CHECK_THAT(resumed.error().message, Catch::Matchers::ContainsSubstring("running"));
    CHECK(is_logic_error(controller.single_step(wall_origin + 1ms)));
    CHECK(is_logic_error(controller.retry(wall_origin + 1ms)));
    CHECK(is_logic_error(controller.start({}, delta_time, wall_origin + 1ms)));
    CHECK(is_logic_error(controller.load_completed(true, 10, wall_origin + 1ms)));
    CHECK(is_logic_error(controller.step_committed(5, wall_origin + 1ms))); // not in flight
    CHECK(is_logic_error(controller.step_failed(step_failure_kind::failure, "x", wall_origin + 1ms)));
    CHECK(is_logic_error(controller.end_of_data(1, wall_origin + 1ms)));
    CHECK(controller.state() == clock_state::running);
    CHECK(controller.committed_step() == committed);

    tick_controller loading;
    REQUIRE(loading.start({}, delta_time, wall_origin));
    const avis::result<tick_actions> again = loading.start({}, delta_time, wall_origin);
    CHECK(is_logic_error(again));
    CHECK_THAT(again.error().message, Catch::Matchers::ContainsSubstring("loading"));
    CHECK(is_logic_error(loading.pause(wall_origin)));
    CHECK(is_logic_error(loading.stop(wall_origin)));
    CHECK(is_logic_error(loading.step_committed(0, wall_origin))); // step 0 not sent yet
    CHECK(loading.state() == clock_state::loading);
    CHECK(loading.load_completed(true, 10, wall_origin)); // the load still completes
}

TEST_CASE("tick_controller: set_scale", "[simulation][unit]")
{
    SECTION("2x halves the interval, without resetting T")
    {
        fake_run run;
        run.step_count = 1000;
        run.start();
        run.run_for(201ms); // steps at 1x
        const std::size_t before = run.sent.size();
        run.apply(run.controller.set_scale(time_scale::ratio(2, 1), run.now));
        run.run_for(200ms);
        CHECK(run.sent.size() - before == Catch::Approx(20).margin(1));
        for (std::size_t i = before + 2; i < run.sent.size(); ++i)
        {
            CHECK(run.sent[i].wall - run.sent[i - 1].wall == 10ms);
        }
        CHECK(run.controller.scale() == time_scale::ratio(2, 1));
    }
    SECTION("max sends the next step as soon as the previous commits")
    {
        fake_run run;
        run.step_count = 1000;
        run.latency = [](step_index) { return std::chrono::nanoseconds{ 5ms }; };
        run.start();
        run.apply(run.controller.set_scale(time_scale::max(), run.now));
        run.run_for(500ms);
        CHECK(run.sent.size() == Catch::Approx(100).margin(2));
        CHECK(run.controller.effective_speed() == Catch::Approx(4.0).epsilon(0.05));
    }
}

TEST_CASE("tick_controller: determinism under wall-time jitter", "[simulation][unit]")
{
    const auto run_with = [](const std::uint32_t seed)
    {
        auto engine = std::make_shared<std::mt19937>(seed);
        fake_run run{ pauses_of({ marker_kind::left_drivable }) };
        run.step_count = 200;
        run.markers[150] = { make_marker(marker_kind::left_drivable) };
        run.tick = [engine]
        {
            return std::chrono::nanoseconds{ std::uniform_int_distribution<std::int64_t>{ 100'000,
                                                                                          3'000'000 }(*engine) };
        };
        run.latency = [engine](step_index)
        { return std::chrono::nanoseconds{ std::uniform_int_distribution<std::int64_t>{ 0, 40'000'000 }(*engine) }; };
        run.start();
        run.run_for(10s);
        return run;
    };

    const fake_run a = run_with(1);
    const fake_run b = run_with(2);
    REQUIRE(a.sent.size() == b.sent.size());
    CHECK(a.sent.size() == 151); // paused on the marker at step 150
    bool same_timing = true;
    for (std::size_t i = 0; i < a.sent.size(); ++i)
    {
        CHECK(a.sent[i].action == b.sent[i].action);
        same_timing = same_timing && a.sent[i].wall == b.sent[i].wall;
    }
    CHECK_FALSE(same_timing); // only the timing changed
    CHECK(a.controller.committed_step() == 150);
    CHECK(b.controller.committed_step() == 150);
}

TEST_CASE("tick_controller: queries for the simulation bar", "[simulation][unit]")
{
    tick_controller controller{ pauses_of({ marker_kind::warning }) };
    CHECK(controller.state() == clock_state::stopped);
    CHECK_FALSE(controller.committed_step());
    CHECK(controller.committed_time() == 0ns);
    CHECK_FALSE(controller.step_count());
    CHECK(controller.pauses().contains(marker_kind::warning));

    controller.set_pause_set(pauses_of({ marker_kind::no_ground }));
    CHECK(controller.pauses().contains(marker_kind::no_ground));
    CHECK_FALSE(controller.pauses().contains(marker_kind::warning));

    REQUIRE(controller.start({}, 10ms, wall_origin));
    CHECK(controller.delta_time() == 10ms);
    REQUIRE(controller.load_completed(true, 7, wall_origin));
    CHECK(controller.in_flight_step() == 0);
    CHECK(controller.step_count() == 7);
    REQUIRE(controller.step_committed(0, wall_origin + 1ms));
    CHECK(controller.committed_step() == 0);
    CHECK_FALSE(controller.in_flight_step());
    CHECK(controller.effective_speed() == Catch::Approx(1.0));
}
