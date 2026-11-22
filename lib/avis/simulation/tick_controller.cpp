// The decisions of the simulation thread's loop (docs/design/03-simulation-core.md §4.2, §4.4, §5.2, §5.3)

#include "avis/simulation/tick_controller.h"

#include "avis/simulation/time_anchor.h"

#include <algorithm>
#include <format>
#include <ranges>

namespace avis::simulation
{
    namespace
    {
        std::unexpected<error> logic_error(std::string message)
        {
            return std::unexpected{ make_error(generic_error_kind::logic_error, std::move(message)) };
        }

        const marker* find_host_fault(const std::span<const marker> markers) noexcept
        {
            const auto found =
                std::ranges::find_if(markers, [](const marker& m) { return m.kind == marker_kind::host_fault; });
            return found == markers.end() ? nullptr : &*found;
        }

        std::string fault_message(const marker& fault)
        {
            if (!fault.message.empty())
            {
                return fault.message;
            }
            if (!fault.name.empty())
            {
                return fault.host_id.empty() ? fault.name : std::format("{}: {}", fault.host_id, fault.name);
            }
            return fault.host_id;
        }

        // A marker's detail for the pause banner: the model event's name, or the message
        std::string marker_detail(const marker& m)
        {
            return m.name.empty() ? m.message : m.name;
        }

        std::string in_flight_description(const std::optional<step_index>& in_flight)
        {
            return in_flight ? std::format("step {} is in flight", *in_flight) : std::string{ "no step is in flight" };
        }
    } // namespace

    bool tick_actions::none() const noexcept
    {
        return !state_changed && !send_load && !send_unload && !publish_snapshot && !republish && !send_step;
    }

    tick_controller::tick_controller(pause_set pauses, const time_scale scale) :
        pacer_{ default_delta_time, scale },
        speed_{ default_delta_time },
        pauses_{ std::move(pauses) },
        scale_{ pacer_.scale() }
    {}

    // --- Commands ---

    result<tick_actions> tick_controller::start(
        const result<void>& validation, const simulation_duration delta_time, const wall_time_point wall_now)
    {
        result<void> checked = validation;
        if (checked)
        {
            if (const result<simulation_duration> valid = validate_delta_time(delta_time); !valid)
            {
                checked = std::unexpected{ valid.error() };
            }
        }

        const clock_state previous = clock_.state();
        if (result<void> started = clock_.start(checked); !started)
        {
            return std::unexpected{ std::move(started).error() };
        }

        pacer_ = step_pacer{ delta_time, scale_ };
        speed_ = simulation::effective_speed{ delta_time };
        step_count_.reset();
        in_flight_.reset();
        failed_.reset();
        retrying_ = false;
        single_step_in_flight_ = false;
        faulted_ = false;
        anchor_ = anchor_hold(0, delta_time, wall_now);

        tick_actions actions;
        actions.send_load = true;
        finish(wall_now, previous, actions);
        return actions;
    }

    result<tick_actions> tick_controller::pause(const wall_time_point wall_now)
    {
        const clock_state previous = clock_.state();
        if (result<void> paused = clock_.pause(); !paused)
        {
            return std::unexpected{ std::move(paused).error() };
        }
        // The wall time until the pause still counts
        pacer_.advance(wall_now);
        pause_pacing();

        tick_actions actions;
        hold(pacer_.committed_step().value_or(0), wall_now, actions);
        finish(wall_now, previous, actions);
        return actions;
    }

    result<void> tick_controller::check_can_continue(const std::string_view command) const
    {
        if (clock_.state() != clock_state::paused)
        {
            return {}; // the clock's own error names the state
        }
        if (faulted_)
        {
            return logic_error(std::format("{}: the run faulted; stop it or start it again", command));
        }
        if (failed_)
        {
            return logic_error(std::format("{}: step {} failed; retry it or stop the run", command, *failed_));
        }
        if (retrying_)
        {
            return logic_error(std::format("{}: the retry of step {} is in flight", command, in_flight_.value_or(0)));
        }
        return {};
    }

    result<tick_actions> tick_controller::resume(const wall_time_point wall_now)
    {
        if (result<void> allowed = check_can_continue("resume"); !allowed)
        {
            return std::unexpected{ std::move(allowed).error() };
        }
        const clock_state previous = clock_.state();
        if (result<void> resumed = clock_.resume(); !resumed)
        {
            return std::unexpected{ std::move(resumed).error() };
        }
        resume_pacing(wall_now);

        // The anchor stays held at t_{k_c} until the next commit (03 §5.2): nothing to republish
        tick_actions actions;
        finish(wall_now, previous, actions);
        return actions;
    }

    result<tick_actions> tick_controller::single_step(const wall_time_point wall_now)
    {
        if (result<void> allowed = check_can_continue("single_step"); !allowed)
        {
            return std::unexpected{ std::move(allowed).error() };
        }
        if (clock_.state() == clock_state::paused && single_step_in_flight_)
        {
            return logic_error(
                std::format("single_step: the single step {} is still in flight", in_flight_.value_or(0)));
        }
        const clock_state previous = clock_.state();
        if (result<void> requested = clock_.single_step(); !requested)
        {
            return std::unexpected{ std::move(requested).error() };
        }
        pacer_.request_single_step();

        tick_actions actions;
        finish(wall_now, previous, actions);
        return actions;
    }

    result<tick_actions> tick_controller::retry(const wall_time_point wall_now)
    {
        const std::optional<simulation::pause_reason>& reason = clock_.pause_reason();
        if (clock_.state() != clock_state::paused || !reason || reason->cause != pause_cause::failure || faulted_)
        {
            return logic_error(
                std::format(
                    "retry: allowed only while paused by a failure (the clock is {}{})",
                    to_string(clock_.state()),
                    reason ? std::format(", paused by {}", to_string(reason->cause)) : std::string{}));
        }
        if (retrying_)
        {
            return logic_error(std::format("retry: the retry of step {} is in flight", in_flight_.value_or(0)));
        }

        const clock_state previous = clock_.state();
        tick_actions actions;
        if (failed_)
        {
            // Re-send the same step: the World answers from its cache or holds it while it still executes (02 §7.2)
            retrying_ = true;
            send(*failed_, wall_now, actions);
        }
        else
        {
            // The failed step committed late: nothing to re-send (02 §8)
            if (result<void> resumed = clock_.retry_succeeded(); !resumed)
            {
                return std::unexpected{ std::move(resumed).error() };
            }
            resume_pacing(wall_now);
        }
        finish(wall_now, previous, actions);
        return actions;
    }

    result<tick_actions> tick_controller::stop(const wall_time_point wall_now)
    {
        const clock_state previous = clock_.state();
        if (result<void> stopped = clock_.stop(); !stopped)
        {
            return std::unexpected{ std::move(stopped).error() };
        }
        pause_pacing();
        pacer_.cancel_single_step();
        in_flight_.reset();
        failed_.reset();
        retrying_ = false;
        single_step_in_flight_ = false;

        tick_actions actions;
        actions.send_unload = true;
        hold(pacer_.committed_step().value_or(0), wall_now, actions);
        finish(wall_now, previous, actions);
        return actions;
    }

    tick_actions tick_controller::set_scale(const time_scale scale, const wall_time_point wall_now)
    {
        const clock_state previous = clock_.state();
        // The wall time until now counts at the old scale
        pacer_.advance(wall_now);
        pacer_.set_scale(scale);
        scale_ = pacer_.scale();

        tick_actions actions;
        finish(wall_now, previous, actions);
        return actions;
    }

    void tick_controller::set_pause_set(pause_set pauses)
    {
        pauses_ = std::move(pauses);
    }

    // --- Reports ---

    result<tick_actions>
        tick_controller::load_completed(const bool ok, const step_index step_count, const wall_time_point wall_now)
    {
        if (clock_.state() != clock_state::loading || in_flight_)
        {
            return logic_error(
                std::format(
                    "load_completed in {} ({})",
                    to_string(clock_.state()),
                    in_flight_ ? in_flight_description(in_flight_) : std::string{ "step 0 not sent" }));
        }

        const clock_state previous = clock_.state();
        tick_actions actions;
        if (!ok || step_count == 0)
        {
            (void)clock_.load_failed();
            actions.send_unload = true;
        }
        else
        {
            step_count_ = step_count;
            send(0, wall_now, actions); // 02 §7.2 rule 4
        }
        finish(wall_now, previous, actions);
        return actions;
    }

    bool tick_controller::can_commit(const step_index k) const noexcept
    {
        if (clock_.state() == clock_state::stopped)
        {
            return false;
        }
        return (in_flight_ && *in_flight_ == k) || (!in_flight_ && failed_ && *failed_ == k);
    }

    void tick_controller::commit(const step_index k, const wall_time_point wall_now)
    {
        pacer_.on_step_committed(k);
        in_flight_.reset();
        failed_.reset();
        single_step_in_flight_ = false;
        if (k == 0)
        {
            speed_.on_first_commit_round_trip(
                std::chrono::duration_cast<std::chrono::nanoseconds>(wall_now - step_0_sent_));
        }
    }

    result<tick_actions> tick_controller::step_committed(
        const step_index k, const wall_time_point wall_now, const std::span<const marker> markers)
    {
        if (!can_commit(k))
        {
            return logic_error(
                std::format(
                    "step_committed({}) in {}, but {}",
                    k,
                    to_string(clock_.state()),
                    failed_ ? std::format("step {} failed", *failed_) : in_flight_description(in_flight_)));
        }

        const clock_state previous = clock_.state();
        commit(k, wall_now);

        if (clock_.state() == clock_state::loading)
        {
            // Step 0 committed: the clock runs (03 §3)
            (void)clock_.run_ready();
            resume_pacing(wall_now);
        }
        else if (clock_.state() == clock_state::paused && retrying_)
        {
            retrying_ = false;
            (void)clock_.retry_succeeded();
            resume_pacing(wall_now);
        }

        tick_actions actions;
        const simulation_duration delta_time = pacer_.delta_time();
        if (clock_.state() == clock_state::running)
        {
            speed_.on_commit(k, wall_now, scale_);
            if (const marker* fault = find_host_fault(markers))
            {
                // A fault always pauses (03 §5.3)
                faulted_ = true;
                (void)clock_.fault(fault_message(*fault));
                pause_pacing();
                publish(k, anchor_hold(k, delta_time, wall_now), wall_now, actions);
            }
            else if (const std::optional<marker> match = pauses_.matches(markers))
            {
                (void)clock_.marker(std::string{ to_string(match->kind) }, k, marker_detail(*match));
                pause_pacing();
                publish(k, anchor_hold(k, delta_time, wall_now), wall_now, actions);
            }
            else
            {
                publish(k, anchor_on_commit(k, delta_time, wall_now, speed_.value(scale_)), wall_now, actions);
            }
        }
        else
        {
            // Paused: a single step, a step that was in flight at the pause, or a failed step committing late. The
            // image holds at the new step (03 §5.2). The clock keeps its pause reason.
            if (find_host_fault(markers) != nullptr)
            {
                faulted_ = true;
            }
            publish(k, anchor_hold(k, delta_time, wall_now), wall_now, actions);
        }

        finish(wall_now, previous, actions);
        return actions;
    }

    result<tick_actions>
        tick_controller::step_failed(const step_failure_kind kind, std::string message, const wall_time_point wall_now)
    {
        if (!in_flight_ || clock_.state() == clock_state::stopped)
        {
            return logic_error(std::format("step_failed in {}, but no step is in flight", to_string(clock_.state())));
        }

        const clock_state previous = clock_.state();
        const step_index k = *in_flight_;
        pacer_.on_step_failed();
        in_flight_.reset();
        retrying_ = false;
        single_step_in_flight_ = false;

        tick_actions actions;
        if (clock_.state() == clock_state::loading)
        {
            // Step 0 failed: the load failed
            (void)clock_.load_failed();
            actions.send_unload = true;
            finish(wall_now, previous, actions);
            return actions;
        }

        if (kind == step_failure_kind::fault)
        {
            faulted_ = true;
            failed_.reset();
        }
        else
        {
            failed_ = k;
        }
        if (clock_.state() == clock_state::running)
        {
            (void)(kind == step_failure_kind::fault ? clock_.fault(std::move(message)) :
                                                      clock_.failure(std::move(message)));
            pause_pacing();
        }
        hold(pacer_.committed_step().value_or(0), wall_now, actions);
        finish(wall_now, previous, actions);
        return actions;
    }

    result<tick_actions> tick_controller::end_of_data(
        const step_index k, const wall_time_point wall_now, const std::span<const marker> markers)
    {
        (void)markers; // recorded by the run history; the run stops anyway
        if (clock_.state() == clock_state::loading || !can_commit(k))
        {
            return logic_error(
                std::format(
                    "end_of_data({}) in {}, but {}",
                    k,
                    to_string(clock_.state()),
                    failed_ ? std::format("step {} failed", *failed_) : in_flight_description(in_flight_)));
        }

        const clock_state previous = clock_.state();
        commit(k, wall_now);
        retrying_ = false;
        if (clock_.state() == clock_state::running)
        {
            speed_.on_commit(k, wall_now, scale_);
            (void)clock_.end_of_data();
        }
        else
        {
            // The clock leaves paused only by stop (a single step or a retry reached the end)
            (void)clock_.stop();
        }
        pause_pacing();
        pacer_.cancel_single_step();

        tick_actions actions;
        publish(k, anchor_hold(k, pacer_.delta_time(), wall_now), wall_now, actions);
        finish(wall_now, previous, actions);
        return actions;
    }

    tick_actions tick_controller::presentation_changed(const wall_time_point wall_now)
    {
        const clock_state previous = clock_.state();
        presentation_dirty_ = true;
        tick_actions actions;
        finish(wall_now, previous, actions);
        return actions;
    }

    tick_actions tick_controller::update(const wall_time_point wall_now)
    {
        const clock_state previous = clock_.state();
        tick_actions actions;
        finish(wall_now, previous, actions);
        return actions;
    }

    // --- Internals ---

    void tick_controller::hold(const step_index k, const wall_time_point wall_now, tick_actions& actions)
    {
        republish(anchor_hold(k, pacer_.delta_time(), wall_now), wall_now, actions);
    }

    void tick_controller::publish(
        const step_index k, const time_anchor& anchor, const wall_time_point wall_now, tick_actions& actions)
    {
        (void)wall_now;
        actions.publish_snapshot = publish_snapshot_action{ .step = k, .anchor = anchor };
        anchor_ = anchor;
        presentation_dirty_ = false; // the publish includes the change (03 §4.4)
    }

    void tick_controller::republish(const time_anchor& anchor, const wall_time_point wall_now, tick_actions& actions)
    {
        actions.republish = anchor;
        anchor_ = anchor;
        presentation_dirty_ = false;
        last_republish_ = wall_now;
    }

    void tick_controller::send(const step_index k, const wall_time_point wall_now, tick_actions& actions)
    {
        const simulation_duration delta_time = pacer_.delta_time();
        actions.send_step =
            send_step_action{ .step = k, .simulation_time = time_of_step(k, delta_time), .delta_time = delta_time };
        pacer_.on_step_sent();
        in_flight_ = k;
        if (k == 0)
        {
            step_0_sent_ = wall_now;
        }
    }

    void tick_controller::pause_pacing() noexcept
    {
        pacer_.pause();
        speed_.on_pause();
    }

    void tick_controller::resume_pacing(const wall_time_point wall_now)
    {
        pacer_.cancel_single_step();
        pacer_.resume(wall_now);
        speed_.on_resume();
    }

    void tick_controller::finish(const wall_time_point wall_now, const clock_state previous, tick_actions& actions)
    {
        pacer_.advance(wall_now);

        const bool running = clock_.state() == clock_state::running;
        const bool single_step = clock_.state() == clock_state::paused && clock_.single_step_pending();
        const bool steps_left = !step_count_ || pacer_.next_step() < *step_count_;
        const bool can_send = (running || single_step) && steps_left && !in_flight_ && !failed_ && !faulted_;
        if (can_send && !actions.send_step && pacer_.due())
        {
            if (single_step)
            {
                (void)clock_.consume_single_step();
            }
            send(pacer_.next_step(), wall_now, actions);
            single_step_in_flight_ = single_step;
        }

        if (presentation_dirty_ && (!last_republish_ || wall_now - *last_republish_ >= republish_interval))
        {
            republish(anchor_, wall_now, actions);
        }

        std::optional<wall_time_point> wake_at;
        if (can_send && !in_flight_)
        {
            wake_at = pacer_.next_due_wall_time(wall_now);
        }
        if (presentation_dirty_ && last_republish_)
        {
            const wall_time_point republish_at = *last_republish_ + republish_interval;
            wake_at = wake_at ? std::min(*wake_at, republish_at) : republish_at;
        }
        actions.wake_at = wake_at;

        if (clock_.state() != previous)
        {
            actions.state_changed = clock_.state();
        }
    }

    // --- Queries ---

    clock_state tick_controller::state() const noexcept
    {
        return clock_.state();
    }

    const std::optional<simulation::pause_reason>& tick_controller::pause_reason() const noexcept
    {
        return clock_.pause_reason();
    }

    std::optional<step_index> tick_controller::committed_step() const noexcept
    {
        return pacer_.committed_step();
    }

    simulation_duration tick_controller::committed_time() const noexcept
    {
        const std::optional<step_index> k = pacer_.committed_step();
        return k ? time_of_step(*k, pacer_.delta_time()) : simulation_duration::zero();
    }

    std::optional<step_index> tick_controller::step_count() const noexcept
    {
        return step_count_;
    }

    std::optional<step_index> tick_controller::in_flight_step() const noexcept
    {
        return in_flight_;
    }

    std::optional<step_index> tick_controller::failed_step() const noexcept
    {
        return failed_;
    }

    bool tick_controller::faulted() const noexcept
    {
        return faulted_;
    }

    double tick_controller::effective_speed() const noexcept
    {
        return speed_.value(scale_);
    }

    time_scale tick_controller::scale() const noexcept
    {
        return scale_;
    }

    simulation_duration tick_controller::delta_time() const noexcept
    {
        return pacer_.delta_time();
    }

    const time_anchor& tick_controller::anchor() const noexcept
    {
        return anchor_;
    }

    const pause_set& tick_controller::pauses() const noexcept
    {
        return pauses_;
    }

    const simulation_clock_state& tick_controller::clock() const noexcept
    {
        return clock_;
    }

    const step_pacer& tick_controller::pacer() const noexcept
    {
        return pacer_;
    }
} // namespace avis::simulation
