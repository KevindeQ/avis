#ifndef AVIS_DRIVER_HOST_HOST_SERVICE_H
#define AVIS_DRIVER_HOST_HOST_SERVICE_H

// The host's service (docs/design/05a-driver-host.md §10, 02 §2, §5.3, §5.4, §5.8, §5.9, 02a §3.4–§3.6): its presence
// and discovery on Zenoh, the binding to one Workbench session under the scenario's host id, and 02a §3.6's state
// machine over the Workbench's and the World's requests. It contains no run logic: load, the phases and unload go to
// the run_executor, and the service decides only when, in which state and with which reply:
// - load, unload and disconnect that arrive while an operation runs are **deferred**, queued and applied in order once
//   it returns; so are the Workbench's and the World's loss;
// - a repeat of the phase in progress is **held**, and answered once with the same result;
// - the last reply of each phase of the current step is cached, so a repeat gets it again (and the executor
//   re-publishes, 02a §3.5); any other step is out_of_order;
// - layers is answered at once in every bound state;
// - in debug mode, the World's or the Workbench's token that goes is given debug_peer_grace to come back before the
//   host unloads or unbinds: thawing from a breakpoint, the host's Zenoh drops their silent links (02 §8.1).
//
// While loading or in a phase, it publishes host_status every heartbeat interval (500 ms), and once when it ends.
//
// Threads: everything runs on the service thread, a long-running thread of the runtime's pool. The Zenoh handlers and
// the executor's completions only post to it. state() and binding() may be called from any thread.

#include "application/session_endpoints.h"
#include "driver_host/run_executor.h"

#include "avis/error.h"
#include "avis/network/protocol/host/discovery.h"
#include "avis/network/protocol/world_host/lockstep.h"
#include "avis/network/session.h"
#include "avis/threading/thread_pool.h"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace avis::driver_host
{
    // What describe reports besides the binding (02 §5.3). The protocol versions are filled in by the service.
    struct host_description
    {
        std::string host_id; // the process's own, for discovery
        std::string host_version;
        std::string host_name;
        std::string build_id;
        std::vector<network::protocol::host::model_info> models; // the registry (05a §3)
        network::protocol::debug_mode_info debug_mode; // 05a §9
    };

    struct host_service_options
    {
        // Bound in this order, unbound in reverse; they outlive the service
        std::vector<application::session_endpoints*> endpoints;
        std::chrono::milliseconds heartbeat_interval{ 500 }; // host_status (02a §3.4)
        // In debug mode, how long the World's or the Workbench's token may be gone before the host acts on it: a host
        // thawing from a breakpoint loses them for a moment (02 §8.1)
        std::chrono::milliseconds debug_peer_grace{ 30'000 };
    };

    class host_service
    {
    public:
        // Starts the service thread on `pool`, then declares avis/host/{host_id} liveliness and the describe and
        // connect queryables; the host is unbound. `session` and `executor` outlive the service. Fails with the pool's
        // errors, or the session's (an invalid host id is invalid_key_expression).
        static result<std::unique_ptr<host_service>> start(
            network::session& session,
            run_executor& executor,
            threading::thread_pool& pool,
            host_description description,
            host_service_options options = {});

        // Undeclares everything (the host disappears) and stops the service thread. The run is left to the executor,
        // which stops after the service and drops it. A completion that arrives later is dropped.
        ~host_service();

        host_service(const host_service&) = delete;
        host_service& operator=(const host_service&) = delete;

        // Any thread
        network::protocol::world_host::host_state state() const;
        run_binding binding() const; // empty when unbound

    private:
        struct impl;
        explicit host_service(std::unique_ptr<impl> state) noexcept;

        std::unique_ptr<impl> impl_;
    };
} // namespace avis::driver_host

#endif
