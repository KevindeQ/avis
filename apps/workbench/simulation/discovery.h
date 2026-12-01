#ifndef AVIS_WORKBENCH_SIMULATION_DISCOVERY_H
#define AVIS_WORKBENCH_SIMULATION_DISCOVERY_H

// Finding the Worlds and hosts (docs/design/02-communication.md §2, 12-workbench.md §6.2): scout, wait for a link to
// every node that answered, and ask everything linked to describe itself. The Connect dialog's Refresh, and the scout
// in the background at startup.

#include "avis/error.h"
#include "avis/network/protocol/host/discovery.h"
#include "avis/network/protocol/world/discovery.h"
#include "avis/network/session.h"

#include <stdexec/execution.hpp>

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::workbench::simulation
{
    // A World or a host that described itself
    template<typename Description>
    struct discovered_peer
    {
        std::string zenoh_id;
        Description description;
        bool compatible = true; // the same protocol major as the Workbench
        bool conflict = false; // another process reported the same id (A-97): it can't be bound

        const std::string& id() const noexcept
        {
            if constexpr (requires { description.world_id; })
            {
                return description.world_id;
            }
            else
            {
                return description.host_id;
            }
        }
    };

    using discovered_world = discovered_peer<network::protocol::world::describe_reply>;
    using discovered_host = discovered_peer<network::protocol::host::describe_reply>;

    struct discovery_result
    {
        std::vector<discovered_world> worlds; // by id, then Zenoh id
        std::vector<discovered_host> hosts;
        // What couldn't be found out, a line each: scouting unavailable, a node without a link, a reply that can't be
        // read (another protocol major)
        std::vector<std::string> problems;
    };

    struct discovery_options
    {
        std::chrono::milliseconds link_timeout{ 2000 }; // for every scouted node together
        std::chrono::milliseconds describe_timeout{ 2000 };

        // While a linked node hasn't described itself, the describes are repeated this long: its queryables may not
        // have reached the Workbench yet (02 §1). A node that isn't a World or a host costs the whole of it.
        std::chrono::milliseconds settle_for{ 1000 };
        std::chrono::milliseconds settle_interval{ 100 };
    };

    // Blocks: a scout's timeout (the session configuration's), and more when something doesn't answer. Without
    // multicast scouting in the configuration, it's what the configured endpoints linked. Fails when `stop` is
    // requested (cancelled), or the session is closed.
    result<discovery_result>
        discover(network::session& session, const discovery_options& options, stdexec::inplace_stop_token stop = {});

    // Adds a describe reply to the result: decoded, replacing an earlier one of the same process. `key` is the replying
    // queryable's, which names a process whose reply can't be read.
    void add_world(
        discovery_result& result, std::string_view key, std::string zenoh_id, std::span<const std::byte> frame);
    void add_host(
        discovery_result& result, std::string_view key, std::string zenoh_id, std::span<const std::byte> frame);

    // Sorts the peers and marks the conflicts
    void finish_discovery(discovery_result& result);
} // namespace avis::workbench::simulation

#endif
