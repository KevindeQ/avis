#ifndef AVIS_TESTS_HELPERS_NETWORK_SESSIONS_H
#define AVIS_TESTS_HELPERS_NETWORK_SESSIONS_H

// Loopback Zenoh sessions for [network] tests (docs/tasks/13-network.md, conventions): peer mode, multicast scouting
// off, explicit tcp/127.0.0.1 endpoints on free ports. Task 13.13's network_fixture grows from here.

#include "helpers/network_ports.h"

#include "avis/network/session.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace avis::tests
{
    // A peer that listens on `listen` and connects to `connect`, with no scouting
    inline network::session_configuration
        loopback_configuration(std::vector<std::string> listen, std::vector<std::string> connect = {})
    {
        network::session_configuration configuration;
        configuration.listen = std::move(listen);
        configuration.connect = std::move(connect);
        configuration.scouting.multicast_enabled = false;
        return configuration;
    }

    inline network::session open_session(const network::session_configuration& configuration)
    {
        auto opened = network::session::open(configuration);
        if (!opened)
        {
            FAIL(opened.error().message);
        }
        return *std::move(opened);
    }

    // Polls predicate every 5 ms until it holds or timeout passes; returns whether it held
    template<typename Predicate>
    bool wait_for(Predicate&& predicate, const std::chrono::milliseconds timeout = std::chrono::seconds{ 10 })
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!predicate())
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds{ 5 });
        }
        return true;
    }

    // Declarations reach a linked session asynchronously. Waits until `observing` knows every declaration `declaring`
    // made so far: a liveliness token declared after them travels behind them on the link, so once it appears they
    // have arrived.
    inline void wait_until_declarations_arrive(network::session& declaring, network::session& observing)
    {
        static std::atomic<int> next_barrier{ 0 };
        const std::string key = std::format("avis/test/barrier/{}", next_barrier.fetch_add(1));

        auto token = declaring.declare_liveliness(key);
        REQUIRE(token);
        std::atomic<bool> appeared{ false };
        auto watch = observing.watch_liveliness(
            key,
            [&](std::string_view, const network::liveliness_event event)
            {
                if (event == network::liveliness_event::appeared)
                {
                    appeared.store(true);
                }
            });
        REQUIRE(watch);
        REQUIRE(wait_for([&] { return appeared.load(); }));
    }

    // Two sessions linked over loopback: `first` listens, `second` connects to it
    struct session_pair
    {
        network::session first;
        network::session second;
    };

    inline session_pair connected_sessions(
        network::session_configuration first_configuration = {},
        network::session_configuration second_configuration = {})
    {
        const std::string endpoint = free_loopback_endpoint();
        first_configuration.listen = { endpoint };
        first_configuration.scouting.multicast_enabled = false;
        second_configuration.connect = { endpoint };
        if (second_configuration.listen.empty())
        {
            second_configuration.listen = { free_loopback_endpoint() }; // not Zenoh's default, every interface
        }
        second_configuration.scouting.multicast_enabled = false;

        session_pair pair{ open_session(first_configuration), open_session(second_configuration) };
        const std::string first_id = pair.first.zenoh_id();
        const std::string second_id = pair.second.zenoh_id();
        const auto has = [](const std::vector<std::string>& ids, const std::string& id)
        { return std::ranges::find(ids, id) != ids.end(); };
        REQUIRE(wait_for([&] { return has(pair.first.connected_nodes(), second_id); }));
        REQUIRE(wait_for([&] { return has(pair.second.connected_nodes(), first_id); }));
        return pair;
    }
} // namespace avis::tests

#endif
