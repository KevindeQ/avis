#include "avis/network/error.h"

#include <utility>

namespace avis::network
{
    std::string_view to_string(const network_error_kind kind) noexcept
    {
        switch (kind)
        {
        case network_error_kind::ok:
            return "ok";
        case network_error_kind::session_open_failed:
            return "session_open_failed";
        case network_error_kind::declaration_failed:
            return "declaration_failed";
        case network_error_kind::invalid_key_expression:
            return "invalid_key_expression";
        case network_error_kind::invalid_configuration:
            return "invalid_configuration";
        case network_error_kind::query_timeout:
            return "query_timeout";
        case network_error_kind::query_failed:
            return "query_failed";
        case network_error_kind::no_reply:
            return "no_reply";
        case network_error_kind::publish_failed:
            return "publish_failed";
        case network_error_kind::shared_memory_unavailable:
            return "shared_memory_unavailable";
        case network_error_kind::connect_failed:
            return "connect_failed";
        }
        return "unknown";
    }

    std::string_view to_string(const protocol_error_kind kind) noexcept
    {
        switch (kind)
        {
        case protocol_error_kind::ok:
            return "ok";
        case protocol_error_kind::bad_magic:
            return "bad_magic";
        case protocol_error_kind::unsupported_major_version:
            return "unsupported_major_version";
        case protocol_error_kind::unknown_message_type:
            return "unknown_message_type";
        case protocol_error_kind::payload_size_mismatch:
            return "payload_size_mismatch";
        case protocol_error_kind::payload_too_large:
            return "payload_too_large";
        case protocol_error_kind::truncated_payload:
            return "truncated_payload";
        case protocol_error_kind::invalid_value:
            return "invalid_value";
        }
        return "unknown";
    }

    avis::error make_error(const network_error_kind kind, std::string message, const std::source_location location)
    {
        return avis::error{
            .domain = error_domain::network,
            .code = static_cast<std::int32_t>(kind),
            .message = std::move(message),
            .location = location,
        };
    }

    avis::error make_error(const protocol_error_kind kind, std::string message, const std::source_location location)
    {
        return avis::error{
            .domain = error_domain::protocol,
            .code = static_cast<std::int32_t>(kind),
            .message = std::move(message),
            .location = location,
        };
    }

    bool is_error(const avis::error& error, const network_error_kind kind) noexcept
    {
        return error.domain == error_domain::network && error.code == static_cast<std::int32_t>(kind);
    }

    bool is_error(const avis::error& error, const protocol_error_kind kind) noexcept
    {
        return error.domain == error_domain::protocol && error.code == static_cast<std::int32_t>(kind);
    }
} // namespace avis::network
