#ifndef AVIS_WORKBENCH_SIMULATION_CONNECTION_THREAD_H
#define AVIS_WORKBENCH_SIMULATION_CONNECTION_THREAD_H

// The Workbench's connections (docs/design/12-workbench.md §6.2) on a thread of their own, since scouting and requests
// block: the network session, the Workbench's liveliness token, discovery, and session_binding. The GUI posts commands
// and reads the state; the lockstep coordinator takes the bound endpoints from it.
//
// The network session opens with the first command that needs it, so a Workbench without a last used World (or with
// the demo scene) stays off the network until Connect is opened.

#include "simulation/command_queue.h"
#include "simulation/session_binding.h"
#include "simulation/zenoh_endpoints.h"

#include "avis/error.h"
#include "avis/network/liveliness.h"
#include "avis/network/session.h"
#include "avis/threading/thread_handle.h"

#include <stdexec/execution.hpp>

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace avis::threading
{
    class thread_pool;
} // namespace avis::threading

namespace avis::workbench::simulation
{
    struct connection_settings
    {
        network::session_configuration network; // workbench.yaml's `zenoh`
        std::string workbench_version;
        last_binding last_used; // workbench.yaml's ui.last_world and ui.last_hosts
        bool bind_at_start = true; // look for the last used World right away, when there is one
        discovery_options discovery;
        std::chrono::milliseconds exit_timeout{ 2000 }; // the disconnects at exit
    };

    // What the Connect dialog shows, and the coordinator binds to
    struct connection_state
    {
        std::string session_id;
        bool busy = false; // a command runs
        bool searched = false; // a discovery has finished
        discovery_result peers;
        std::vector<std::string> scenario_hosts; // the open scenario's host ids
        std::optional<bound_world> world;
        std::vector<bound_host> hosts; // in slot order
        last_binding last_used;
        std::vector<std::string> messages; // what the last command couldn't do, a line each
    };

    class connection_thread
    {
    public:
        // Called after each change of state(), on the connection thread. It must not block.
        using changed_callback = std::function<void()>;

        // Fails when the pool has no room. The runtime outlives the object.
        static result<std::unique_ptr<connection_thread>>
            start(threading::thread_pool& pool, connection_settings settings, changed_callback changed);

        // Ends what runs, disconnects everything bound, and closes the network session
        ~connection_thread();

        connection_thread(const connection_thread&) = delete;
        connection_thread& operator=(const connection_thread&) = delete;

        // ---- Any thread: run in order. What can't be done is in state().messages.

        // Scouts and describes; binds nothing
        void refresh();

        // The open scenario's hosts (12 §6.2): reconnects those whose slot changed, and binds the last used hosts in
        // the slots left. Only while the simulation is stopped, as the calls below.
        void set_scenario_hosts(std::vector<std::string> host_ids);

        // The Connect dialog's Connect: the World, and the host per slot; an empty id disconnects
        void connect(std::string world_id, std::map<std::string, std::string> hosts_by_slot);

        // Local processes (12 §13): searches until the World `world_id` (empty: none) and the host `host_id` (empty:
        // none) are found, at most `timeout`, then binds them, the host in `slot`, like the Connect dialog. One already
        // bound under the same id but another Zenoh id (a restarted process) is unbound first. `done` gets whether
        // everything asked was bound, on the connection thread.
        void bind_local(
            std::string world_id,
            std::string slot,
            std::string host_id,
            std::chrono::milliseconds timeout,
            std::function<void(bool bound)> done = {});

        // Whether connections may change
        void set_simulation_stopped(bool stopped);

        connection_state state() const;

        // The network session once it's open, null before and when it couldn't be opened: for the scene stream (12.21).
        // Closed by the destructor.
        std::shared_ptr<network::session> session() const;

    private:
        connection_thread(connection_settings settings, changed_callback changed);

        using command = std::move_only_function<void()>;

        void run(const std::stop_token& stop);
        void post(command work);

        // ---- The connection thread
        result<void> open_session();
        bool search(); // false: it failed, and the messages say why
        void publish(bool busy);

        connection_settings settings_;
        changed_callback changed_;
        stdexec::inplace_stop_source stop_;

        std::shared_ptr<network::session> session_;
        std::optional<network::liveliness_token> token_;
        std::optional<session_binding> binding_;
        bool searched_ = false;
        std::vector<std::string> messages_;

        mutable std::mutex mutex_; // guards the two below
        connection_state state_;
        std::shared_ptr<network::session> shared_session_;

        command_queue<command> commands_;
        threading::thread_handle thread_; // last: its body uses the rest
    };
} // namespace avis::workbench::simulation

#endif
