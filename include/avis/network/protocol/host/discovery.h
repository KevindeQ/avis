#ifndef AVIS_NETWORK_PROTOCOL_HOST_DISCOVERY_H
#define AVIS_NETWORK_PROTOCOL_HOST_DISCOVERY_H

// Workbench ↔ host discovery and binding (docs/design/02-communication.md §5.3, §5.4;
// docs/tasks/13-network.md §13.11): host_describe, connect, disconnect.

#include "avis/network/protocol/connection.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/serializer.h"

#include <cstdint>
#include <string>
#include <vector>

namespace avis::network::protocol::host
{
    using describe_request = basic_describe_request<message_type::host_describe_request>;

    // A model of the host's built-in registry (05a §3)
    struct model_info
    {
        std::string name;
        std::string version;
        std::string description;
        std::string parameters_schema; // YAML text

        template<typename View>
        void serialize(View& view)
        {
            view.field(name);
            view.field(version);
            view.field(description);
            view.field(parameters_schema);
        }
    };

    struct describe_reply
    {
        static constexpr message_type type = message_type::host_describe_reply;

        std::string host_id; // the process's own id, for discovery
        std::string host_version;
        std::string host_name;
        std::string build_id; // identifies the binary
        std::uint16_t protocol_major = 0; // Workbench ↔ host
        std::uint16_t protocol_minor = 0;
        std::uint16_t world_host_api_major = 0; // bound only to a World with the same major
        std::uint16_t world_host_api_minor = 0;
        protocol::binding binding;
        std::vector<model_info> models;
        debug_mode_info debug_mode;

        template<typename View>
        void serialize(View& view)
        {
            view.field(host_id);
            view.field(host_version);
            view.field(host_name);
            view.field(build_id);
            view.field(protocol_major);
            view.field(protocol_minor);
            view.field(world_host_api_major);
            view.field(world_host_api_minor);
            view.field(binding);
            view.field(models);
            view.field(debug_mode);
        }
    };

    using connect_request = basic_connect_request<message_type::host_connect_request>;
    using connect_reply = basic_connect_reply<message_type::host_connect_reply>;
    using disconnect_request = basic_empty_request<message_type::host_disconnect_request>;
    using disconnect_reply = basic_status_reply<message_type::host_disconnect_reply>;
} // namespace avis::network::protocol::host

#endif
