#ifndef AVIS_SIMULATION_CLOCK_H
#define AVIS_SIMULATION_CLOCK_H

// The virtual clock's state machine (docs/design/03-simulation-core.md §3):
//
//     stopped --start--> loading --run_ready--> running --pause/marker/failure/fault--> paused
//     loading --load_failed--> stopped           running --stop/end_of_data--> stopped
//     paused --resume/retry_succeeded--> running  paused --stop--> stopped
//
// Plus single_step, accepted only in paused: the state stays paused and one tick is pending until the tick
// controller consumes it (docs/tasks/14-simulation-core.md §14.5).
//
// Pure and single-threaded: the Workbench's simulation thread owns it. An event the current state doesn't accept
// returns generic_error_kind::logic_error naming the event and the state, and changes nothing; the UI can race with
// state changes, so it isn't a debug check.

#include "avis/error.h"
#include "avis/simulation/time.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace avis::simulation
{
    enum class clock_state : std::uint8_t
    {
        stopped,
        loading,
        running,
        paused
    };

    std::string_view to_string(clock_state state) noexcept;

    // Why the clock is paused, for the UI banner (03 §3, §5.3; 12 §7)
    enum class pause_cause : std::uint8_t
    {
        user, // the pause command
        marker, // pause on marker (03 §5.3)
        failure, // a lockstep failure (02 §8): silence, a timeout, a failed reply
        fault // a host_fault (02 §6.8)
    };

    std::string_view to_string(pause_cause cause) noexcept;

    struct pause_reason
    {
        pause_cause cause = pause_cause::user;

        // For pause_cause::marker: the marker's kind as its pause_on name (02 §6.8, e.g. "contact_start") and the
        // step it was reported at
        std::string marker_kind;
        step_index step = 0;

        // The failure's or the fault's message, or a marker's detail (for example the model event's name)
        std::string message;

        bool operator==(const pause_reason&) const = default;
    };

    class simulation_clock_state
    {
    public:
        // Called synchronously inside the event call that changed the state, after the change, in the order the
        // listeners were added. A listener must not send an event to the clock or add a listener (debug checks; the
        // event returns a logic_error and the listener isn't added).
        using state_listener = std::move_only_function<void(clock_state previous, clock_state next)>;

        // Starts in stopped
        simulation_clock_state();
        ~simulation_clock_state();

        simulation_clock_state(simulation_clock_state&&) noexcept;
        simulation_clock_state& operator=(simulation_clock_state&&) noexcept;
        simulation_clock_state(const simulation_clock_state&) = delete;
        simulation_clock_state& operator=(const simulation_clock_state&) = delete;

        // stopped -> loading. The guard is the caller's validation of the run files: a failed validation returns
        // its error unchanged and the clock stays stopped.
        result<void> start(const result<void>& validation);

        // loading -> running: the World and every host loaded, and step 0 committed (03 §3, 02 §7.2 rule 4)
        result<void> run_ready();

        // loading -> stopped
        result<void> load_failed();

        // running -> paused, with the pause reason each one records
        result<void> pause();
        result<void> marker(std::string marker_kind, step_index step, std::string message = {});
        result<void> failure(std::string message);
        result<void> fault(std::string message);

        // paused -> running. Clears the pause reason and a pending single step.
        result<void> resume();
        result<void> retry_succeeded();

        // running or paused -> stopped
        result<void> stop();

        // running -> stopped, once the last step is committed (02 §7.2 rule 6)
        result<void> end_of_data();

        // Paused only: requests one tick. The state stays paused; ticks() is true until consume_single_step.
        // A second request while one is pending is rejected.
        result<void> single_step();

        // Consumes a pending single step; false when none is pending
        bool consume_single_step() noexcept;

        clock_state state() const noexcept;

        // True in running, or in paused while a single step is pending
        bool ticks() const noexcept;

        bool single_step_pending() const noexcept;

        // Run-file editing is allowed only in stopped (03 §3)
        bool editing_allowed() const noexcept;

        // Set in paused, from the event that paused, until the clock leaves paused; nullopt in the other states
        const std::optional<simulation::pause_reason>& pause_reason() const noexcept;

        void on_state_changed(state_listener listener);

    private:
        struct impl;
        std::unique_ptr<impl> impl_;
    };
} // namespace avis::simulation

#endif
