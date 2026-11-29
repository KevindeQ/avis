#ifndef AVIS_DRIVER_HOST_RUN_EXECUTOR_H
#define AVIS_DRIVER_HOST_RUN_EXECUTOR_H

// What the service asks of the run (docs/design/05a-driver-host.md §5, 02a §3): the interface host_service calls and
// the step executor implements (tasks 20.4, 20.6), so the state machine is tested against a scripted executor without
// a model or a World.
//
// Threads: the service calls every member on its own thread, and starts at most one operation (load, advance, observe,
// replay, unload) at a time; the next comes only after the previous one's completion. An operation runs on the
// executor's own thread, and its completion may be called from any thread, exactly once (the service posts it back to
// its thread). set_layers and progress return at once, also while an operation runs.

#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/world_host/lockstep.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace avis::driver_host
{
    // Whose run it is: the session and the host's id in it, the scenario's (A-96)
    struct run_binding
    {
        std::string session_id;
        std::string host_id;

        friend bool operator==(const run_binding&, const run_binding&) = default;
    };

    // What host_status reports about the operation in progress, or the last one (02a §3.4)
    struct run_progress
    {
        network::protocol::world_host::host_phase phase = network::protocol::world_host::host_phase::loading;
        std::uint32_t phase_elapsed_ms = 0;
    };

    class run_executor
    {
    public:
        using load_completion = std::move_only_function<void(network::protocol::host::load_reply)>;
        using advance_completion = std::move_only_function<void(network::protocol::world_host::advance_reply)>;
        using observe_completion = std::move_only_function<void(network::protocol::world_host::observe_reply)>;
        using completion = std::move_only_function<void()>;

        virtual ~run_executor() = default;

        // Loads a run (02 §5.8, 02a §3.1), replacing any run there is: a fresh model instance at step 0, an empty scene
        // and a stream sequence from 0. Any status but ok leaves no run. The request's enabled_layers are set before
        // load returns, so a set_layers during the load isn't undone.
        virtual void load(run_binding binding, network::protocol::host::load_request request, load_completion done) = 0;

        // The phases of a step (02a §3.2, §3.3), in order: the service has checked the step index. Any status but ok
        // is a fault, which only load or unload leaves.
        virtual void advance(network::protocol::world_host::advance_request request, advance_completion done) = 0;
        virtual void observe(network::protocol::world_host::observe_request request, observe_completion done) = 0;

        // A repeat of the phase last answered for `step` (02a §3.5): re-publishes the stream messages it published,
        // with their original sequences, without calling the model. The service then answers with the cached reply.
        virtual void replay(network::protocol::world_host::host_phase phase, std::uint64_t step, completion done) = 0;

        // Destroys the model instance and drops the run (02 §5.8). An operation, since a model's destructor runs on the
        // step executor. Without a run, only the completion.
        virtual void unload(completion done) = 0;

        // Sets the debug layers to publish, from the next step the executor starts (02 §5.9). Returns every layer name
        // the model has used so far in this run.
        virtual std::vector<std::string> set_layers(std::vector<std::string> enabled) = 0;

        virtual run_progress progress() const = 0;
    };
} // namespace avis::driver_host

#endif
