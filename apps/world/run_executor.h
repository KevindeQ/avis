#ifndef AVIS_WORLD_RUN_EXECUTOR_H
#define AVIS_WORLD_RUN_EXECUTOR_H

// What the service asks of the run (docs/design/05-world.md §2.1, §3, §4): the interface world_service owns and the
// step executor implements (tasks 19.6, 19.9), so the state machine is tested against a scripted executor without
// hosts, tiles or a GPU (05 §2.2, dependency inversion).
//
// Threads: the service calls every member on its own thread, and starts at most one operation (load, step, resume,
// replay) at a time; the next comes only after the previous one's completion. An operation runs on the executor's
// own thread, and its completion may be called from any thread, exactly once (the service posts it back to its
// thread). progress() and hosts_ready() may be called from any thread.

#include "avis/network/protocol/diagnostics.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world_host/registration.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace avis::world
{
    // What world_status reports about the operation in progress (02 §5.11)
    struct run_progress
    {
        network::protocol::world_phase phase = network::protocol::world_phase::loading;
        std::uint32_t phase_elapsed_ms = 0;
        std::vector<network::protocol::waiting_host> waiting_for; // hosts the World waits for, in host-index order
        std::uint32_t stream_published = 0; // this step's scene stream messages so far
        std::uint64_t bytes_published = 0;
    };

    class run_executor
    {
    public:
        using load_completion = std::move_only_function<void(network::protocol::world::load_reply)>;
        using step_completion = std::move_only_function<void(network::protocol::world::step_result)>;

        virtual ~run_executor() = default;

        // Loads a run (02 §5.5, 05 §4) for the bound session (its id names the run's sensor keys), replacing any
        // run there is (a restart begins at step 0 with an empty scene; the resident tiles stay). On ok the service
        // waits for hosts_ready(); any other status leaves no run.
        virtual void
            load(std::string session_id, network::protocol::world::load_request request, load_completion done) = 0;

        // A host's registration (02a §3.1, §4.5), while the service is in waiting_for_hosts: synchronous, and short
        // (a contact mesh of at most contact_mesh_budget triangles, a subscription's validation). The service checks
        // hosts_ready() after each. Refused once step 0 has run.
        virtual network::protocol::world_host::register_vehicle_reply
            register_vehicle(network::protocol::world_host::register_vehicle_request request) = 0;
        virtual network::protocol::world_host::subscribe_reply
            subscribe(network::protocol::world_host::subscribe_request request) = 0;

        // Executes step k == next_step (05 §3). A completion with ok or end_of_data commits it; any other status is a
        // fault and the step stays half done.
        virtual void step(network::protocol::world::step_request request, step_completion done) = 0;

        // Completes the faulted step after host_unresponsive: re-sends the pending phase to the silent hosts only
        // (02a §3.5); the hosts that answered keep their cached results
        virtual void resume(network::protocol::world::step_request request, step_completion done) = 0;

        // The Workbench's retry of the last committed step (02 §7.2 rule 2): re-publishes the World's cached stream
        // messages with their original sequences and has the hosts re-publish theirs. The service answers with the
        // step's cached result; the completion's result is ignored.
        virtual void replay(network::protocol::world::step_request request, step_completion done) = 0;

        // Drops the run: subscriptions, registrations and the run's GPU resources; the tiles stay cached (02 §5.7).
        // Synchronous and short, never while an operation runs.
        virtual void unload() = 0;

        // After a load with ok: every listed host has registered its vehicle and subscribed (02a §3.1). The executor
        // calls world_service::hosts_changed() when this may have become true.
        virtual bool hosts_ready() const = 0;

        // For world_status, while an operation runs
        virtual run_progress progress() const = 0;
    };
} // namespace avis::world

#endif
