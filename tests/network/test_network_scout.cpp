// Tests for multicast scouting (docs/tasks/13-network.md §13.5): World-style sessions (scouting answered, autoconnect
// []) are found with their locators, connect to the Workbench-style session that scouted them, and not to each other.
// Each test uses a multicast port of its own, so tests don't hear each other or another Zenoh on the machine. They're
// skipped, with a message, when the test's own session can't be heard (multicast blocked).

#include "helpers/network_sessions.h"
#include "helpers/runtime_fixture.h"

#include "avis/io/io_context.h"
#include "avis/network/error.h"
#include "avis/network/scout.h"
#include "avis/network/session.h"
#include "avis/runtime.h"
#include "avis/sender_of.h"
#include "avis/threading/parallel_helpers.h"

#include <stdexec/execution.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using avis::network::node_kind;
using avis::network::scouted_node;
using avis::network::session_configuration;
using avis::threading::sync_wait_result;
using namespace std::chrono_literals;

static_assert(avis::sender_of<avis::network::scout_sender, std::vector<scouted_node>>);

namespace
{
    // A multicast group address on a port of its own
    std::string private_multicast_address()
    {
        return std::format("224.0.0.224:{}", avis::tests::free_loopback_port());
    }

    // A World or a host (02 §2): listens on loopback, answers scouting, connects to nobody it hears
    session_configuration world_style(const std::string& multicast_address)
    {
        session_configuration configuration;
        configuration.listen = { avis::tests::free_loopback_endpoint() };
        configuration.scouting.multicast_enabled = true;
        configuration.scouting.multicast_address = multicast_address;
        configuration.scouting.autoconnect = std::vector<std::string>{};
        return configuration;
    }

    // The Workbench: scouts, and connects (Zenoh's default autoconnect) to the peers it hears
    session_configuration workbench_style(const std::string& multicast_address)
    {
        session_configuration configuration;
        configuration.listen = { avis::tests::free_loopback_endpoint() };
        configuration.scouting.multicast_enabled = true;
        configuration.scouting.multicast_address = multicast_address;
        return configuration;
    }

    const scouted_node* find_node(const std::vector<scouted_node>& nodes, const std::string& zenoh_id)
    {
        const auto found = std::ranges::find(nodes, zenoh_id, &scouted_node::zenoh_id);
        return found == nodes.end() ? nullptr : &*found;
    }

    // Scouts until the sessions with these ids have all answered, three times at most; empty when they never do
    std::vector<scouted_node>
        scout_for(const session_configuration& configuration, const std::vector<std::string>& zenoh_ids)
    {
        for (int attempt = 0; attempt < 3; ++attempt)
        {
            auto found = sync_wait_result(avis::network::scout(configuration, 1s));
            REQUIRE(found);
            const bool all =
                std::ranges::all_of(zenoh_ids, [&](const std::string& id) { return find_node(*found, id) != nullptr; });
            if (all)
            {
                return *found;
            }
        }
        return {};
    }

    constexpr auto multicast_unavailable =
        "multicast scouting isn't available here: the test's own session never answered";
} // namespace

TEST_CASE("network node kinds have names", "[network][unit]")
{
    CHECK(avis::network::to_string(node_kind::peer) == "peer");
    CHECK(avis::network::to_string(node_kind::router) == "router");
    CHECK(avis::network::to_string(node_kind::client) == "client");
    CHECK(std::format("{}", node_kind::router) == "router");
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture, "network scout finds a World-style session and connects to it", "[network][scouting]")
{
    const std::string address = private_multicast_address();
    const session_configuration world_configuration = world_style(address);
    auto world = avis::tests::open_session(world_configuration);

    const auto nodes = scout_for(workbench_style(address), { world.zenoh_id() });
    if (nodes.empty())
    {
        SKIP(multicast_unavailable);
    }

    const scouted_node* const node = find_node(nodes, world.zenoh_id());
    REQUIRE(node != nullptr);
    CHECK(node->kind == node_kind::peer);
    CHECK(std::ranges::find(node->locators, world_configuration.listen.front()) != node->locators.end());
    CHECK(std::ranges::is_sorted(nodes, {}, &scouted_node::zenoh_id));

    // The Workbench-style session hears the World on the same group and connects to it; connect confirms the link
    auto workbench = avis::tests::open_session(workbench_style(address));
    REQUIRE(workbench.connect(node->locators, 10s));
    CHECK(
        avis::tests::wait_for(
            [&]
            {
                const auto ids = world.connected_nodes();
                return std::ranges::find(ids, workbench.zenoh_id()) != ids.end();
            }));
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture,
    "network scout finds a session without listen endpoints, which listens where Zenoh's default says",
    "[network][scouting]")
{
    // As the shipped world.yaml and driver_host.yaml: an empty list must not mean no endpoint at all
    const std::string address = private_multicast_address();
    session_configuration world_configuration = world_style(address);
    world_configuration.listen.clear();
    auto world = avis::tests::open_session(world_configuration);

    const auto nodes = scout_for(workbench_style(address), { world.zenoh_id() });
    if (nodes.empty())
    {
        SKIP(multicast_unavailable);
    }
    CHECK_FALSE(find_node(nodes, world.zenoh_id())->locators.empty());
    auto workbench = avis::tests::open_session(workbench_style(address));
    CHECK(avis::tests::wait_for([&] { return std::ranges::contains(workbench.connected_nodes(), world.zenoh_id()); }));
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture, "network World-style sessions don't connect to each other", "[network][scouting]")
{
    const std::string address = private_multicast_address();
    auto first = avis::tests::open_session(world_style(address));
    auto second = avis::tests::open_session(world_style(address));

    // Both answer scouting, so they hear each other's scouting too...
    const auto nodes = scout_for(workbench_style(address), { first.zenoh_id(), second.zenoh_id() });
    if (nodes.empty())
    {
        SKIP(multicast_unavailable);
    }

    // ...but with autoconnect [] neither connects: give their scouting a few rounds
    std::this_thread::sleep_for(3s);
    CHECK(first.connected_nodes().empty());
    CHECK(second.connected_nodes().empty());

    // connect only confirms a link, and there is none
    const auto* const node = find_node(nodes, second.zenoh_id());
    REQUIRE(node != nullptr);
    auto refused = first.connect(node->locators, 500ms);
    REQUIRE_FALSE(refused);
    CHECK(avis::network::is_error(refused.error(), avis::network::network_error_kind::connect_failed));
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture,
    "network scout with nothing to find completes empty after the timeout",
    "[network][scouting]")
{
    const session_configuration configuration = workbench_style(private_multicast_address());

    constexpr auto timeout = 500ms;
    const auto begin = std::chrono::steady_clock::now();
    auto found = sync_wait_result(avis::network::scout(configuration, timeout));
    const auto elapsed = std::chrono::steady_clock::now() - begin;

    if (!found && avis::network::is_error(found.error(), avis::network::network_error_kind::invalid_configuration))
    {
        SKIP(std::format("Zenoh can't scout here: {}", found.error().message));
    }
    REQUIRE(found);
    CHECK(found->empty());
    CHECK(elapsed >= timeout);
    CHECK(elapsed < timeout + 2s);
}

TEST_CASE_METHOD(avis::tests::runtime_fixture, "network scout stops on request", "[network][scouting]")
{
    const session_configuration configuration = workbench_style(private_multicast_address());

    std::atomic<bool> stopped{ false };
    std::atomic<bool> on_io_thread{ false };
    std::atomic<bool> completed{ false };

    struct receiver
    {
        using receiver_concept = stdexec::receiver_tag;

        void set_value(std::vector<scouted_node>) noexcept
        {
            mark(false);
        }

        void set_error(avis::error) noexcept
        {
            mark(false);
        }

        void set_stopped() noexcept
        {
            mark(true);
        }

        void mark(const bool was_stopped) const noexcept
        {
            on_io_thread->store(avis::io::io_context::current() == &avis::runtime::io_context());
            stopped->store(was_stopped);
            completed->store(true);
        }

        auto get_env() const noexcept
        {
            return stdexec::prop{ stdexec::get_stop_token, token };
        }

        std::atomic<bool>* stopped;
        std::atomic<bool>* on_io_thread;
        std::atomic<bool>* completed;
        stdexec::inplace_stop_token token;
    };

    stdexec::inplace_stop_source source;
    auto operation = stdexec::connect(
        avis::network::scout(configuration, 3s), receiver{ &stopped, &on_io_thread, &completed, source.get_token() });
    const auto begin = std::chrono::steady_clock::now();
    stdexec::start(operation);
    std::this_thread::sleep_for(100ms);
    source.request_stop();

    REQUIRE(avis::tests::wait_for([&] { return completed.load(); }, 5s));
    CHECK(stopped.load());
    CHECK(on_io_thread.load());
    CHECK(std::chrono::steady_clock::now() - begin < 2s); // well before the 3 s timeout
}

TEST_CASE_METHOD(avis::tests::runtime_fixture, "network scout rejects a bad configuration at once", "[network]")
{
    session_configuration configuration;
    configuration.scouting.multicast_address = "not an address";

    auto found = sync_wait_result(avis::network::scout(configuration, 200ms));
    REQUIRE_FALSE(found);
    CHECK(avis::network::is_error(found.error(), avis::network::network_error_kind::invalid_configuration));
}
