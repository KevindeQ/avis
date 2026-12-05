#ifndef AVIS_STEPPER_STEPPER_SESSION_H
#define AVIS_STEPPER_STEPPER_SESSION_H

// The stepper's session (docs/tasks/21-stepper-and-milestone-1.md §21.1): the Workbench's connection thread
// (docs/design/12-workbench.md §6.2), so the stepper binds exactly as the Workbench does, through the world_endpoint
// and host_endpoint interfaces and their Zenoh implementations, with no binding logic of its own.
//
// bind() scouts until the World and every scenario host's process are found, then binds them: the World by its id, or
// the only one found; each scenario host to the process of the same id unless the command line names another.
//
// Threads: the stepper's main thread; the connection thread is a pool thread of its own.

#include "simulation/connection_thread.h"

#include "avis/error.h"
#include "avis/network/session.h"
#include "avis/network/session_configuration.h"

#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace avis::stepper
{
    // What bind() looks for
    struct binding_request
    {
        std::optional<std::string> world; // none: the only World found
        std::vector<std::string> scenario_hosts; // in scenario order
        std::map<std::string, std::string> processes; // a scenario host's process id, when not its own
        std::chrono::milliseconds timeout{ 30000 };
    };

    class stepper_session
    {
    public:
        // Starts the connection thread; the session opens with bind(). The runtime outlives the object.
        static result<std::unique_ptr<stepper_session>> open(network::session_configuration network);

        // Disconnects what's bound and closes the session
        ~stepper_session();

        stepper_session(const stepper_session&) = delete;
        stepper_session& operator=(const stepper_session&) = delete;

        // The bound World and hosts. Fails, naming what's missing, when they aren't all found in time, when several
        // Worlds are found and none was named, or when binding fails.
        result<workbench::simulation::connection_state> bind(const binding_request& request);

        // The network session once bind() opened it
        std::shared_ptr<network::session> session() const;

    private:
        stepper_session() = default;

        // Waits until the connection thread is idle after `changes` changes of state, at most until `deadline`
        bool wait_idle(std::uint64_t changes, std::chrono::steady_clock::time_point deadline);

        mutable std::mutex mutex_;
        std::condition_variable changed_;
        std::uint64_t changes_ = 0; // guarded by mutex_
        std::unique_ptr<workbench::simulation::connection_thread> connections_;
    };
} // namespace avis::stepper

#endif
