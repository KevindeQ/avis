#ifndef AVIS_WORKBENCH_SIMULATION_ZENOH_ENDPOINTS_H
#define AVIS_WORKBENCH_SIMULATION_ZENOH_ENDPOINTS_H

// The World and host endpoints (simulation_endpoint.h) over the network layer (docs/design/02-communication.md §3, §5).
//
// A declaration takes a moment to reach the Workbench (02 §1): a request sent right after the link came up, or right
// after `connect` made the process declare its session's queryables, gets no_reply. So every request except `step` and
// `asset`, which never come first, is sent again on no_reply for a short while.

#include "simulation/simulation_endpoint.h"

#include "avis/error.h"
#include "avis/network/session.h"

#include <chrono>
#include <memory>
#include <string>

namespace avis::workbench::simulation
{
    struct endpoint_options
    {
        std::string session_id; // the Workbench's (keys::generate_session_id)
        std::string workbench_version; // sent with connect

        std::chrono::milliseconds control_timeout = std::chrono::seconds{ 10 }; // describe, connect, unload, layers
        std::chrono::milliseconds load_timeout = std::chrono::minutes{ 10 }; // a backstop (02 §7.2)
        std::chrono::milliseconds step_timeout = std::chrono::seconds{ 60 }; // a backstop too
        std::chrono::milliseconds asset_timeout = std::chrono::seconds{ 30 };

        std::chrono::milliseconds retry_interval{ 50 };
        std::chrono::milliseconds retry_for{ 2000 };
    };

    // The session outlives the endpoints and their senders. network_error_kind::invalid_key_expression for an id that
    // can't be part of a key.
    result<std::unique_ptr<world_endpoint>>
        make_world_endpoint(const network::session& session, endpoint_options options, std::string world_id);
    result<std::unique_ptr<host_endpoint>> make_host_endpoint(
        const network::session& session, endpoint_options options, std::string host_id, std::string as_host_id);
} // namespace avis::workbench::simulation

#endif
