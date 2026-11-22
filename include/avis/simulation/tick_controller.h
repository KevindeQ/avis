#ifndef AVIS_SIMULATION_TICK_CONTROLLER_H
#define AVIS_SIMULATION_TICK_CONTROLLER_H

// The decisions of the simulation thread's loop (docs/design/03-simulation-core.md §4.2, §4.4, §5.2, §5.3; 02 §7.2,
// §7.4): the clock (clock.h), the pacer (step_pacer.h), the effective speed (effective_speed.h), the time anchors
// (time_anchor.h) and pause on marker (pause_on_marker.h), combined. The Workbench's simulation thread feeds it the
// commands, the lockstep coordinator's reports and the wall time, and carries out the tick_actions it returns. It
// never talks to the World itself.
//
// Pure and single-threaded, with no threads, network or scene, so the whole of 03 can be tested with a fake wall
// clock and a fake World.
//
// The rules:
// - One step in flight (02 §7.2 rule 1): send_step only when the pacer says a step is due and nothing is in flight.
// - Step 0 is sent right after a successful load (02 §7.2 rule 4); the clock runs once step 0 commits.
// - Pause on marker (03 §5.3): at commit, markers in the pause set pause with the anchor held at t_k. A host_fault
//   marker always pauses, as a fault.
// - End of data commits the last step, then stops the clock with the anchor held (02 §7.2 rule 6).
// - A failure or a fault pauses with the anchor held and a republish (03 §4.2). After a failure, retry re-sends the
//   step (or resumes, when the step committed late, 02 §8). After a fault, only stop or a new start leave the run.
// - Pause, single step and stop set their anchors and republish (03 §5.2); resume keeps the anchor.
// - Presentation changes republish at most once per 16 ms (03 §4.4); a commit's publish includes them.
// - set_scale takes effect from the call on, without resetting T.

#include "avis/error.h"
#include "avis/simulation/clock.h"
#include "avis/simulation/effective_speed.h"
#include "avis/simulation/pause_on_marker.h"
#include "avis/simulation/step_pacer.h"
#include "avis/simulation/time.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace avis::simulation
{
    // The coalescing window of presentation republishes (03 §4.4)
    inline constexpr std::chrono::milliseconds republish_interval{ 16 };

    // How a step failed (02 §8): a failure (silence, an incomplete stream, a garbled reply) can be retried; a fault
    // (a host fault, a data error, a lost process) needs a new start
    enum class step_failure_kind : std::uint8_t
    {
        failure,
        fault
    };

    struct send_step_action
    {
        step_index step = 0;
        simulation_duration simulation_time{}; // t_k: the step_request's simulation_time_ns
        simulation_duration delta_time{}; // the step_request's delta_time_ns

        bool operator==(const send_step_action&) const = default;
    };

    struct publish_snapshot_action
    {
        step_index step = 0; // the committed step
        time_anchor anchor;
    };

    // What the simulation thread does after a call, in this order: the state change, then load or unload, the
    // snapshot publish or republish, the step, and finally waiting until wake_at (or the next event)
    struct tick_actions
    {
        std::optional<clock_state> state_changed; // the new state, when it changed
        bool send_load = false;
        bool send_unload = false;
        std::optional<publish_snapshot_action> publish_snapshot; // after a commit
        std::optional<time_anchor> republish; // the same step with this anchor (03 §4.4, §5.2)
        std::optional<send_step_action> send_step;
        std::optional<wall_time_point> wake_at; // the next due step or pending republish; nullopt: wait for an event

        // No state change, load, unload, publish, republish or step (wake_at aside)
        bool none() const noexcept;
    };

    class tick_controller
    {
    public:
        // Stopped, with a 1x scale, the given pause set, and default_delta_time until a start sets the run's
        explicit tick_controller(pause_set pauses = {}, time_scale scale = time_scale::ratio(1, 1));

        // --- Simulation commands. One the clock's state doesn't accept returns its logic_error and no actions. ---

        // stopped -> loading, with the run files' validation outcome and the run's timestep: send_load
        result<tick_actions>
            start(const result<void>& validation, simulation_duration delta_time, wall_time_point wall_now);

        // running -> paused, anchor held at t_{k_c}, republished. A step in flight still commits (held too).
        result<tick_actions> pause(wall_time_point wall_now);

        // paused -> running. The anchor stays at t_{k_c} until the next commit, and no step is sent until it's due.
        // Refused after a fault and while a failed step waits for retry.
        result<tick_actions> resume(wall_time_point wall_now);

        // Paused: one step, held at its t_k when it commits. Refused after a fault, while a failed step waits for
        // retry, and while a single step is still in flight; while another step is in flight, it follows that one.
        result<tick_actions> single_step(wall_time_point wall_now);

        // Paused after a failure: re-sends the failed step (02 §7.2 rule 2), and the clock runs again when it
        // commits; when it already committed late, the clock runs again at once
        result<tick_actions> retry(wall_time_point wall_now);

        // running or paused -> stopped, anchor held at t_{k_c}, republished, send_unload. Later reports of the run
        // are refused.
        result<tick_actions> stop(wall_time_point wall_now);

        // Any state; takes effect from now on, without resetting T
        tick_actions set_scale(time_scale scale, wall_time_point wall_now);

        // Any state; applies from the next commit
        void set_pause_set(pause_set pauses);

        // --- The lockstep coordinator's reports ---

        // In loading: ok sends step 0; a failure stops the clock and sends unload. step_count is the World's (02 §5.5).
        result<tick_actions> load_completed(bool ok, step_index step_count, wall_time_point wall_now);

        // Step k committed with its markers (03 §4.3). k must be the step in flight (or the failed step, late).
        result<tick_actions>
            step_committed(step_index k, wall_time_point wall_now, std::span<const marker> markers = {});

        // The step in flight failed. In loading (step 0), the clock stops and unload is sent; otherwise the clock
        // pauses with the anchor held at t_{k_c} and a republish.
        result<tick_actions> step_failed(step_failure_kind kind, std::string message, wall_time_point wall_now);

        // The last step k (step_count - 1) committed with end_of_data: committed, then the clock stops with the anchor
        // held at t_k
        result<tick_actions> end_of_data(step_index k, wall_time_point wall_now, std::span<const marker> markers = {});

        // A presentation command changed what is shown (03 §4.4): republished within 16 ms, coalesced
        tick_actions presentation_changed(wall_time_point wall_now);

        // The loop's wake-up: sends a due step, republishes a pending presentation change
        tick_actions update(wall_time_point wall_now);

        // --- Queries, for the simulation bar and the snapshot ---

        clock_state state() const noexcept;
        const std::optional<simulation::pause_reason>& pause_reason() const noexcept;
        std::optional<step_index> committed_step() const noexcept; // k_c
        simulation_duration committed_time() const noexcept; // t_{k_c}, 0 before any commit
        std::optional<step_index> step_count() const noexcept;
        std::optional<step_index> in_flight_step() const noexcept;
        std::optional<step_index> failed_step() const noexcept; // a failed step waiting for retry or a late commit
        bool faulted() const noexcept;
        double effective_speed() const noexcept; // s_effective (03 §5.1)
        time_scale scale() const noexcept;
        simulation_duration delta_time() const noexcept;
        const time_anchor& anchor() const noexcept; // the anchor of the last publish or republish
        const pause_set& pauses() const noexcept;

        const simulation_clock_state& clock() const noexcept;
        const step_pacer& pacer() const noexcept;

    private:
        // Common to a commit and end_of_data: applies k's commit to the pacer and the speed; false when k isn't
        // the step that can commit
        bool can_commit(step_index k) const noexcept;
        void commit(step_index k, wall_time_point wall_now);
        void hold(step_index k, wall_time_point wall_now, tick_actions& actions);
        void publish(step_index k, const time_anchor& anchor, wall_time_point wall_now, tick_actions& actions);
        void republish(const time_anchor& anchor, wall_time_point wall_now, tick_actions& actions);
        void send(step_index k, wall_time_point wall_now, tick_actions& actions);
        void pause_pacing() noexcept;
        void resume_pacing(wall_time_point wall_now);

        // Sends a due step, republishes a due presentation change and sets wake_at
        void finish(wall_time_point wall_now, clock_state previous, tick_actions& actions);

        result<void> check_can_continue(std::string_view command) const;

        simulation_clock_state clock_;
        step_pacer pacer_;
        simulation::effective_speed speed_;
        pause_set pauses_;
        time_scale scale_;
        time_anchor anchor_;
        std::optional<step_index> step_count_;
        std::optional<step_index> in_flight_; // the step sent and not yet committed or failed
        std::optional<step_index> failed_; // a failed step, until it commits (late or on retry)
        bool retrying_ = false; // a retry is in flight: its commit runs the clock again
        bool single_step_in_flight_ = false; // the step in flight was sent as a single step
        bool faulted_ = false;
        wall_time_point step_0_sent_{};
        bool presentation_dirty_ = false;
        std::optional<wall_time_point> last_republish_;
    };
} // namespace avis::simulation

#endif
