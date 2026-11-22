#ifndef AVIS_NETWORK_PROTOCOL_CONNECTION_H
#define AVIS_NETWORK_PROTOCOL_CONNECTION_H

// The discovery and binding messages that the Workbench ↔ World and Workbench ↔ host catalogues share
// (docs/design/02-communication.md §5.2–§5.4, §5.7, §5.8; docs/tasks/13-network.md §13.11).
//
// The frame header's version comes from the message type's range (framing.h), so each catalogue has its own message
// types for them. The structs here are templates over that type; protocol/world/ and protocol/host/ name their
// instances (world::connect_request, host::connect_request, ...).

#include "avis/network/protocol/message_type.h"
#include "avis/network/serializer.h"

#include <cstdint>
#include <string>

namespace avis::network::protocol
{
    // Whether a World or host is bound to a session (02 §2), and to which
    enum class binding_state : std::uint8_t
    {
        unbound,
        bound
    };

    constexpr enum_range<binding_state> enum_values(binding_state) noexcept
    {
        return { binding_state::unbound, binding_state::bound };
    }

    struct binding
    {
        binding_state state = binding_state::unbound;
        std::string session_id; // the owning session when bound; empty otherwise

        template<typename View>
        void serialize(View& view)
        {
            view.field(state);
            view.field(session_id);
        }
    };

    // A process started in debug mode (05 §10, 05a §9): Zenoh runs with a long lease and the Workbench relaxes its
    // timeouts
    struct debug_mode_info
    {
        bool enabled = false;
        std::uint32_t lease_ms = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(enabled);
            view.field(lease_ms);
        }
    };

    // ---- describe (02 §5.2, §5.3): the request; the replies differ per catalogue

    template<message_type Type>
    struct basic_describe_request
    {
        static constexpr message_type type = Type;

        std::uint16_t protocol_major = 0;
        std::uint16_t protocol_minor = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(protocol_major);
            view.field(protocol_minor);
        }
    };

    // ---- connect / disconnect (02 §5.4)

    template<message_type Type>
    struct basic_connect_request
    {
        static constexpr message_type type = Type;

        std::uint16_t protocol_major = 0;
        std::uint16_t protocol_minor = 0;
        std::string workbench_version;
        std::string session_id;
        std::string as_host_id; // hosts: the scenario's id for the host in the session (A-96); empty for a World

        template<typename View>
        void serialize(View& view)
        {
            view.field(protocol_major);
            view.field(protocol_minor);
            view.field(workbench_version);
            view.field(session_id);
            view.field(as_host_id);
        }
    };

    enum class connect_status : std::uint8_t
    {
        ok,
        busy, // bound to another session
        version_mismatch
    };

    constexpr enum_range<connect_status> enum_values(connect_status) noexcept
    {
        return { connect_status::ok, connect_status::version_mismatch };
    }

    template<message_type Type>
    struct basic_connect_reply
    {
        static constexpr message_type type = Type;

        connect_status status = connect_status::ok;
        std::string id; // the World's or the host's id (for a host: its session id, as_host_id, on ok)

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(id);
        }
    };

    // ---- Empty requests and status-only replies: disconnect, and the unloads (02 §5.4, §5.7, §5.8)

    template<message_type Type>
    struct basic_empty_request
    {
        static constexpr message_type type = Type;

        template<typename View>
        void serialize(View&)
        {}
    };

    // The status of disconnect and unload: 02 gives no values, so ok or failed, with a message
    enum class reply_status : std::uint8_t
    {
        ok,
        failed
    };

    constexpr enum_range<reply_status> enum_values(reply_status) noexcept
    {
        return { reply_status::ok, reply_status::failed };
    }

    template<message_type Type>
    struct basic_status_reply
    {
        static constexpr message_type type = Type;

        reply_status status = reply_status::ok;
        std::string message;

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(message);
        }
    };
} // namespace avis::network::protocol

#endif
