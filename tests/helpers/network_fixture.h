#ifndef AVIS_TESTS_HELPERS_NETWORK_FIXTURE_H
#define AVIS_TESTS_HELPERS_NETWORK_FIXTURE_H

// Loopback sessions for the protocol tests (docs/tasks/13-network.md §13.13): a Workbench, Worlds and hosts, each on
// its own free port and linked to every other, with multicast scouting off. With the runtime fixture, since queries
// complete on the runtime's IO context. wait_for comes from network_sessions.h.

#include "helpers/network_ports.h"
#include "helpers/network_sessions.h"
#include "helpers/runtime_fixture.h"

#include "avis/network/session.h"
#include "avis/network/session_configuration.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace avis::tests
{
    enum class loopback_role
    {
        workbench,
        world,
        host
    };

    // Changes a session's configuration before it opens (shared memory, a lease)
    using configure_session =
        std::function<void(loopback_role role, std::size_t index, network::session_configuration&)>;

    // Opens one session per configuration. Session i listens on a free loopback endpoint and connects to the endpoints
    // of sessions 0 … i−1, so every pair is linked directly; returns once every session sees every other.
    inline std::vector<network::session> open_loopback_mesh(std::vector<network::session_configuration> configurations)
    {
        std::vector<std::string> endpoints;
        std::vector<network::session> sessions;
        for (network::session_configuration& configuration : configurations)
        {
            const std::string endpoint = free_loopback_endpoint();
            configuration.listen = { endpoint };
            configuration.connect = endpoints;
            configuration.scouting.multicast_enabled = false;
            configuration.scouting.autoconnect = std::vector<std::string>{};
            sessions.push_back(open_session(configuration));
            endpoints.push_back(endpoint);
        }
        for (const network::session& observer : sessions)
        {
            for (const network::session& other : sessions)
            {
                if (&observer == &other)
                {
                    continue;
                }
                const std::string id = other.zenoh_id();
                REQUIRE(wait_for(
                    [&]
                    {
                        const auto nodes = observer.connected_nodes();
                        return std::ranges::find(nodes, id) != nodes.end();
                    }));
            }
        }
        return sessions;
    }

    // TEST_CASE_METHOD fixture: a runtime and, after open_sessions, the Workbench's, Worlds' and hosts' sessions
    class network_fixture : public runtime_fixture
    {
    protected:
        network_fixture() = default;
        explicit network_fixture(avis::runtime_configuration configuration) :
            runtime_fixture{ std::move(configuration) }
        {}

        void open_sessions(
            const std::size_t worlds = 1, const std::size_t hosts = 1, const configure_session& configure = {})
        {
            std::vector<network::session_configuration> configurations;
            const auto add = [&](const loopback_role role, const std::size_t index)
            {
                network::session_configuration configuration;
                if (configure)
                {
                    configure(role, index, configuration);
                }
                configurations.push_back(std::move(configuration));
            };
            add(loopback_role::workbench, 0);
            for (std::size_t index = 0; index < worlds; ++index)
            {
                add(loopback_role::world, index);
            }
            for (std::size_t index = 0; index < hosts; ++index)
            {
                add(loopback_role::host, index);
            }
            sessions_ = open_loopback_mesh(std::move(configurations));
            world_count_ = worlds;
        }

        // Waits until the Workbench knows every declaration the Worlds and hosts have made so far: call it once the
        // fakes are constructed, before the first query
        void settle()
        {
            for (std::size_t index = 1; index < sessions_.size(); ++index)
            {
                wait_until_declarations_arrive(sessions_[index], sessions_[0]);
            }
        }

        network::session& workbench()
        {
            return sessions_.at(0);
        }

        network::session& world(const std::size_t index = 0)
        {
            REQUIRE(index < world_count_);
            return sessions_.at(1 + index);
        }

        network::session& host(const std::size_t index = 0)
        {
            return sessions_.at(1 + world_count_ + index);
        }

    private:
        std::vector<network::session> sessions_;
        std::size_t world_count_ = 0;
    };
} // namespace avis::tests

#endif
