#ifndef AVIS_NETWORK_ERROR_H
#define AVIS_NETWORK_ERROR_H

// Errors of the network layer (docs/tasks/13-network.md, conventions): transport failures (open, declare, timeout) in
// error_domain::network, framing and decoding failures (magic, version, size, truncated payload) in
// error_domain::protocol. Messages carry Zenoh's own text where Zenoh gave one.

#include "avis/error.h"

#include <cstdint>
#include <format>
#include <source_location>
#include <string>
#include <string_view>

namespace avis::network
{
    // Codes of errors in error_domain::network
    enum class network_error_kind : std::int32_t
    {
        ok = 0,
        session_open_failed, // Zenoh refused to open the session (an endpoint it can't listen on or resolve)
        declaration_failed, // a declaration Zenoh refused, or any call on a closed session
        invalid_key_expression, // a key expression Zenoh rejects, or an id with a reserved character
        invalid_configuration, // a session_configuration value Zenoh rejects
        query_timeout, // no reply before the query's timeout
        query_failed, // the queryable answered with an error reply
        no_reply, // the query finished without any reply
        publish_failed, // a put or a query reply Zenoh refused
        shared_memory_unavailable, // the shared-memory provider couldn't be created or allocate
        connect_failed // session::connect found no link to the given locators within its timeout
    };

    // Codes of errors in error_domain::protocol
    enum class protocol_error_kind : std::int32_t
    {
        ok = 0,
        bad_magic, // the frame doesn't start with the Avis magic
        unsupported_major_version, // a catalogue major version this build doesn't speak
        unknown_message_type, // a message type outside every catalogue, or not the one expected
        payload_size_mismatch, // the header's payload size differs from the bytes received
        payload_too_large, // above the limit of the message's class
        truncated_payload, // the payload ended inside a field
        invalid_value // a field value outside its range, such as an unknown enum value or a reserved flag
    };

    std::string_view to_string(network_error_kind kind) noexcept;
    std::string_view to_string(protocol_error_kind kind) noexcept;

    avis::error make_error(
        network_error_kind kind, std::string message, std::source_location location = std::source_location::current());
    avis::error make_error(
        protocol_error_kind kind, std::string message, std::source_location location = std::source_location::current());

    // True when error is in error_domain::network (or error_domain::protocol) with the given kind
    bool is_error(const avis::error& error, network_error_kind kind) noexcept;
    bool is_error(const avis::error& error, protocol_error_kind kind) noexcept;
} // namespace avis::network

// Formats an error kind by name, for example "query_timeout"
template<>
struct std::formatter<avis::network::network_error_kind> : std::formatter<std::string_view>
{
    template<typename FormatContext>
    auto format(const avis::network::network_error_kind kind, FormatContext& context) const
    {
        return std::formatter<std::string_view>::format(avis::network::to_string(kind), context);
    }
};

template<>
struct std::formatter<avis::network::protocol_error_kind> : std::formatter<std::string_view>
{
    template<typename FormatContext>
    auto format(const avis::network::protocol_error_kind kind, FormatContext& context) const
    {
        return std::formatter<std::string_view>::format(avis::network::to_string(kind), context);
    }
};

#endif
