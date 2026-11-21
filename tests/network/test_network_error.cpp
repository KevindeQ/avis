#include "avis/network/error.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <format>
#include <set>
#include <string>
#include <string_view>

namespace
{
    using avis::network::network_error_kind;
    using avis::network::protocol_error_kind;

    constexpr network_error_kind network_kinds[]{
        network_error_kind::ok,
        network_error_kind::session_open_failed,
        network_error_kind::declaration_failed,
        network_error_kind::invalid_key_expression,
        network_error_kind::invalid_configuration,
        network_error_kind::query_timeout,
        network_error_kind::query_failed,
        network_error_kind::no_reply,
        network_error_kind::publish_failed,
        network_error_kind::shared_memory_unavailable,
        network_error_kind::connect_failed,
    };

    constexpr protocol_error_kind protocol_kinds[]{
        protocol_error_kind::ok,
        protocol_error_kind::bad_magic,
        protocol_error_kind::unsupported_major_version,
        protocol_error_kind::unknown_message_type,
        protocol_error_kind::payload_size_mismatch,
        protocol_error_kind::payload_too_large,
        protocol_error_kind::truncated_payload,
        protocol_error_kind::invalid_value,
    };
} // namespace

TEST_CASE("every network and protocol error kind has a distinct name", "[network][unit]")
{
    std::set<std::string_view> network_names;
    for (const network_error_kind kind : network_kinds)
    {
        const std::string_view name = avis::network::to_string(kind);
        CAPTURE(static_cast<std::int32_t>(kind), name);
        CHECK(name != "unknown");
        CHECK(network_names.insert(name).second);
    }
    CHECK(network_names.size() == std::size(network_kinds));
    CHECK(avis::network::to_string(static_cast<network_error_kind>(999)) == "unknown");

    std::set<std::string_view> protocol_names;
    for (const protocol_error_kind kind : protocol_kinds)
    {
        const std::string_view name = avis::network::to_string(kind);
        CAPTURE(static_cast<std::int32_t>(kind), name);
        CHECK(name != "unknown");
        CHECK(protocol_names.insert(name).second);
    }
    CHECK(protocol_names.size() == std::size(protocol_kinds));
    CHECK(avis::network::to_string(static_cast<protocol_error_kind>(999)) == "unknown");

    CHECK(std::format("{}", network_error_kind::query_timeout) == "query_timeout");
    CHECK(std::format("{}", protocol_error_kind::truncated_payload) == "truncated_payload");
}

TEST_CASE("network errors are in the network domain and protocol errors in the protocol domain", "[network][unit]")
{
    const avis::error timeout = avis::network::make_error(network_error_kind::query_timeout, "no reply in 5000 ms");
    CHECK(timeout.domain == avis::error_domain::network);
    CHECK(timeout.code == static_cast<std::int32_t>(network_error_kind::query_timeout));
    CHECK(timeout.message == "no reply in 5000 ms");
    CHECK(avis::network::is_error(timeout, network_error_kind::query_timeout));
    CHECK_FALSE(avis::network::is_error(timeout, network_error_kind::no_reply));

    const avis::error magic = avis::network::make_error(protocol_error_kind::bad_magic, "got 0x00000000");
    CHECK(magic.domain == avis::error_domain::protocol);
    CHECK(avis::network::is_error(magic, protocol_error_kind::bad_magic));

    // The same code in the other domain is another error: query_timeout and payload_too_large are both 5
    const avis::error too_large = avis::network::make_error(protocol_error_kind::payload_too_large, "");
    REQUIRE(too_large.code == timeout.code);
    CHECK_FALSE(avis::network::is_error(too_large, network_error_kind::query_timeout));
    CHECK_FALSE(avis::network::is_error(timeout, protocol_error_kind::payload_too_large));
}
