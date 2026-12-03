#ifndef AVIS_WORKBENCH_SIMULATION_LOCKSTEP_STATUS_H
#define AVIS_WORKBENCH_SIMULATION_LOCKSTEP_STATUS_H

// What the lockstep reports and the simulation bar and the banner show (docs/design/02-communication.md §8,
// 12-workbench.md §6, §7): the failures, the processes' status lights and a failed run's banner. Plain values, for
// the coordinator, the simulation loop and the GUI.

#include "avis/simulation/tick_controller.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::workbench::simulation
{
    // A host's debug layers (12 §11.2, 02 §5.9): those it publishes, or those it knows
    struct host_layers
    {
        std::string host; // the scenario's host id
        std::vector<std::string> layers;

        friend bool operator==(const host_layers&, const host_layers&) = default;
    };

    // 02 §8's failures, as the banner names them (12.21)
    enum class lockstep_failure : std::uint8_t
    {
        world_silent, // nothing from the World for communication_timeout
        stream_incomplete, // the reply is in, messages are missing, and nothing for communication_timeout
        host_unresponsive, // the World's verdict on a host
        host_fault, // a model fault
        host_lost, // a host's session token went
        world_lost, // the World's liveliness went
        protocol_error, // a reply that can't be read, or that doesn't fit the request
        data_error,
        world_fault,
        request_failed, // the query itself failed: no queryable, an error reply
        load_failed // the World or a host refused the load
    };

    std::string_view to_string(lockstep_failure failure) noexcept;

    // Whether a retry can mend it (failure), or the run needs a new start (fault)
    avis::simulation::step_failure_kind kind_of(lockstep_failure failure) noexcept;

    // The status light of a process (12.21's simulation bar)
    enum class process_status : std::uint8_t
    {
        connected, // bound and idle, or done with what was asked
        loading,
        busy, // the request in flight has taken longer than long_step_notice; detail says on what
        waiting, // a host the World waits for; detail says on what
        unresponsive,
        faulted,
        disconnected, // its liveliness went
        suspended, // in debug mode, its liveliness went: probably a breakpoint (§8.1)
        stale // it came back after it was lost: reconnect and restart the scenario (A-16)
    };

    std::string_view to_string(process_status status) noexcept;

    struct process_state
    {
        std::string id; // the World's id, or the host's scenario id
        process_status status = process_status::connected;
        std::string detail; // "advance, 12 s", the fault's text
        bool debug_mode = false;

        bool operator==(const process_state&) const = default;
    };

    // What the banner over the viewport says about a failed run (12 §7): a failure or fault of a step, a load that
    // failed, or a Start that was refused
    struct run_failure
    {
        std::optional<lockstep_failure> failure; // none: Start was refused before anything was sent
        std::string process; // the World's or the host's id; empty when it's no one's
        std::string message;
        std::optional<std::uint64_t> step; // the step it happened at
        bool can_retry = false; // Retry Step: paused by a failure that a retry can mend
        bool can_reload = false; // Reload Run: the run can start again from step 0
        bool can_stop = false; // Stop: the clock isn't stopped yet

        bool operator==(const run_failure&) const = default;
    };

    // "host-a: host_fault at step 42: <message>"
    std::string describe(const run_failure& failure);

} // namespace avis::workbench::simulation

#endif
