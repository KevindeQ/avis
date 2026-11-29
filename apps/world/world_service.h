#ifndef AVIS_WORLD_WORLD_SERVICE_H
#define AVIS_WORLD_WORLD_SERVICE_H

// The World's service (docs/design/05-world.md §2.1, 02 §2, §5.2, §5.4, §5.11, §7.1): its presence and discovery on
// Zenoh, the binding to one Workbench session, and 02 §7.1's state machine over the Workbench's control requests.
// It contains no run logic: load and step go to the run_executor, and the service decides only when, in which state
// and with which reply, as 02 §7.1's table says:
// - requests that arrive while a load or a step runs are **deferred**, queued and applied in order once it returns;
// - a retry of the step in progress is **held**, and answered once with the same result;
// - the result of next_step − 1 is cached, so a retry of the last committed step gets it again (and the executor
//   re-publishes, 02 §7.2 rule 2); any other step is out_of_order.
//
// While a load or a step runs, it publishes world_status every heartbeat interval (500 ms), and once when it ends.
//
// Threads: everything runs on the service thread, a long-running thread of the runtime's pool. The Zenoh handlers and
// the executor's completions only post to it. state(), bound_session() and hosts_changed() may be called from any
// thread.

#include "application/work_queue.h"
#include "world/run_executor.h"

#include "avis/error.h"
#include "avis/network/protocol/diagnostics.h"
#include "avis/network/protocol/world/discovery.h"
#include "avis/network/session.h"
#include "avis/threading/thread_pool.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world
{
    // What describe reports besides the binding (02 §5.2). world_id and the protocol versions are filled in by the
    // service.
    struct world_description
    {
        std::string world_id;
        std::string world_version;
        std::string host_name;
        std::vector<network::protocol::world::world_entry> worlds; // world_catalogue.h
        std::vector<network::protocol::world_host::sensor_model_info> sensor_models; // the registry (19.11)
        std::vector<std::string> world_services; // 02a §6, as their handlers exist (19.14)
        std::vector<std::string> privileged_requests;
        network::protocol::world::gpu_info gpu; // world_root's gpu_report
        network::protocol::debug_mode_info debug_mode; // 05 §10
    };

    // What comes and goes with the binding, besides the service's own: the hosts' and the Workbench's requests
    // (requests/request_server.h), the logs and the telemetry (diagnostics_publisher.h). Called on the service thread.
    class session_endpoints
    {
    public:
        virtual ~session_endpoints() = default;

        virtual result<void> bind(std::string_view session_id) = 0;
        virtual void unbind() = 0;

        // Around a step, its resume or its replay
        virtual void step_started(std::uint64_t /*step*/) {}
        virtual void step_ended() {}
    };

    struct world_service_options
    {
        std::vector<session_endpoints*> endpoints; // bound in this order, unbound in reverse; they outlive the service
        std::chrono::milliseconds heartbeat_interval{ 500 }; // world_status while a load or a step runs (02 §5.11)
    };

    class world_service
    {
    public:
        // Starts the service thread on `pool`, then declares avis/world/{world_id} liveliness and the describe and
        // connect queryables; the World is unbound. `session` and `executor` outlive the service. Fails with the pool's
        // errors, or the session's (an invalid world id is invalid_key_expression).
        static result<std::unique_ptr<world_service>> start(
            network::session& session,
            run_executor& executor,
            threading::thread_pool& pool,
            world_description description,
            world_service_options options = {});

        // Undeclares everything (the World disappears), drops the run (executor.unload, unless an operation is still
        // running: the executor stops after the service, 05 §2.1), and stops the service thread. A completion that
        // arrives later is dropped.
        ~world_service();

        world_service(const world_service&) = delete;
        world_service& operator=(const world_service&) = delete;

        // The executor's notice that run_executor::hosts_ready() may have changed. Any thread.
        void hosts_changed();

        // Any thread
        network::protocol::world_state state() const;
        std::string bound_session() const; // empty when unbound

    private:
        struct impl;
        explicit world_service(std::unique_ptr<impl> state) noexcept;

        std::unique_ptr<impl> impl_;
    };
} // namespace avis::world

#endif
