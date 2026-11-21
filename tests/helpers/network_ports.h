#ifndef AVIS_TESTS_HELPERS_NETWORK_PORTS_H
#define AVIS_TESTS_HELPERS_NETWORK_PORTS_H

// Free loopback ports for network tests (docs/tasks/13-network.md, conventions: never fixed ports). The port is free
// when this returns; another process could take it before the test binds it, which is unlikely enough on a test
// machine. Task 13.13's network_fixture builds on it.

#include <asio/io_context.hpp>
#include <asio/ip/tcp.hpp>

#include <cstdint>
#include <format>
#include <string>

namespace avis::tests
{
    inline std::uint16_t free_loopback_port()
    {
        asio::io_context context;
        asio::ip::tcp::acceptor acceptor{ context,
                                          asio::ip::tcp::endpoint{ asio::ip::make_address_v4("127.0.0.1"), 0 } };
        return acceptor.local_endpoint().port();
    }

    // "tcp/127.0.0.1:<port>" on a free port
    inline std::string free_loopback_endpoint()
    {
        return std::format("tcp/127.0.0.1:{}", free_loopback_port());
    }
} // namespace avis::tests

#endif
