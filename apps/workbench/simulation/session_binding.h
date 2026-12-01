#ifndef AVIS_WORKBENCH_SIMULATION_SESSION_BINDING_H
#define AVIS_WORKBENCH_SIMULATION_SESSION_BINDING_H

// What this Workbench has bound (docs/design/02-communication.md §2, §5.4, 12-workbench.md §6.2; A-96 to A-98): one
// World and, for each host id the open scenario names (a slot), one host. Nothing of Zenoh: the endpoints come from a
// factory.
//
// Binding is an edit: it's refused unless the simulation is stopped. A host's slot is fixed while it's bound, so a
// changed scenario disconnects the host and connects it again under its new id.
//
// One thread's at a time (connection_thread's); the requests block it.

#include "simulation/discovery.h"
#include "simulation/last_binding.h"
#include "simulation/simulation_endpoint.h"

#include "avis/error.h"

#include <stdexec/execution.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::workbench::simulation
{
    struct bound_world
    {
        std::string zenoh_id;
        network::protocol::world::describe_reply description;
        std::shared_ptr<world_endpoint> endpoint;
    };

    struct bound_host
    {
        std::string slot; // the scenario's id for it
        std::string zenoh_id;
        network::protocol::host::describe_reply description;
        std::shared_ptr<host_endpoint> endpoint;
    };

    class session_binding
    {
    public:
        struct endpoint_factory
        {
            std::function<result<std::unique_ptr<world_endpoint>>(const std::string& world_id)> world;
            std::function<result<std::unique_ptr<host_endpoint>>(
                const std::string& host_id, const std::string& as_host_id)>
                host;
        };

        session_binding(std::string session_id, endpoint_factory endpoints, last_binding last = {});

        // Ends the requests that run or come after it, but not disconnect_all()'s
        void set_stop_token(stdexec::inplace_stop_token stop) noexcept
        {
            stop_ = stop;
        }

        // The result of a discovery. What's bound follows it: a bound process that's there but no longer bound to this
        // session (it restarted) is dropped; one that didn't answer stays bound. Returns what was dropped, a line each.
        std::vector<std::string> set_peers(discovery_result peers);

        const discovery_result& peers() const noexcept
        {
            return peers_;
        }

        // The simulation's state: the calls below that bind or unbind fail unless it's stopped
        void set_simulation_stopped(const bool stopped) noexcept
        {
            simulation_stopped_ = stopped;
        }

        // Binds the World, unbinding another one first. Refused: one that wasn't found, isn't compatible, is in
        // conflict, or answers busy. Bound hosts that speak another World–host API major are disconnected, and named
        // in `notes`.
        result<void> bind_world(std::string_view world_id, std::vector<std::string>* notes = nullptr);
        result<void> unbind_world();

        // Binds the host in a slot, unbinding the one that was in it. A host bound in another slot moves. Refused also
        // for an API major other than the bound World's.
        result<void> bind_host(std::string_view slot, std::string_view host_id);
        result<void> unbind_host(std::string_view slot);

        // The open scenario's host ids, in its order; empty without one. A bound host whose slot is gone is reconnected
        // in a free slot: the one it was in last, else the one at the same position, else the first. Without a free
        // slot it's disconnected. Returns what didn't work, a line each.
        result<std::vector<std::string>> set_scenario_hosts(std::vector<std::string> host_ids);

        const std::vector<std::string>& scenario_hosts() const noexcept
        {
            return scenario_hosts_;
        }

        // Binds the World and the hosts used last where nothing is bound: those that were found, are available and
        // unbound. Returns what didn't work, a line each; what isn't available isn't an error.
        std::vector<std::string> bind_last_used();

        // Whether bind_last_used might bind something if it were found
        bool wants_last_used() const noexcept;

        // At exit: disconnects everything, each within `timeout`, whatever the simulation's state
        void disconnect_all(std::chrono::milliseconds timeout);

        const std::optional<bound_world>& world() const noexcept
        {
            return world_;
        }

        // In slot order
        const std::vector<bound_host>& hosts() const noexcept
        {
            return hosts_;
        }

        const last_binding& last_used() const noexcept
        {
            return last_;
        }

        const std::string& session_id() const noexcept
        {
            return session_id_;
        }

    private:
        std::vector<bound_host>::iterator find_slot(std::string_view slot);
        result<void> check_stopped() const;
        result<void> connect_host(std::string_view slot, std::string_view host_id);
        void disconnect_world();
        void disconnect_host(std::vector<bound_host>::iterator bound);
        void sort_hosts();

        // What the peers list says about a process after it was bound or unbound
        template<typename Peers>
        void set_peer_binding(Peers& peers, std::string_view id, std::string_view zenoh_id, bool bound);

        std::string session_id_;
        endpoint_factory endpoints_;
        last_binding last_;
        stdexec::inplace_stop_token stop_;
        bool simulation_stopped_ = true;

        discovery_result peers_;
        std::vector<std::string> scenario_hosts_;
        std::optional<bound_world> world_;
        std::vector<bound_host> hosts_;
    };
} // namespace avis::workbench::simulation

#endif
