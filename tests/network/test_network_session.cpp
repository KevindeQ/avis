// Session configuration parsing ([network][unit]) and loopback sessions ([network]): peer mode, multicast scouting off,
// explicit tcp/127.0.0.1 endpoints on free ports (docs/tasks/13-network.md §13.2).

#include "avis/network/error.h"
#include "avis/network/session.h"
#include "avis/network/session_configuration.h"

// White-box: the session's state and the Zenoh log helpers
#include "helpers/network_ports.h"
#include "helpers/recorded_assertions.h"

#include "avis/network/session_state.h"
#include "avis/network/zenoh_configuration.h"
#include "avis/network/zenoh_log.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace
{
    using avis::network::network_error_kind;
    using avis::network::parse_session_configuration;
    using avis::network::session;
    using avis::network::session_configuration;
    using avis::network::session_mode;

    session_configuration parsed(const std::string_view yaml)
    {
        auto configuration = parse_session_configuration(yaml);
        if (!configuration)
        {
            FAIL(configuration.error().message);
        }
        return *std::move(configuration);
    }

    std::string parse_failure(const std::string_view yaml)
    {
        const auto configuration = parse_session_configuration(yaml);
        REQUIRE_FALSE(configuration.has_value());
        CHECK(configuration.error().domain == avis::error_domain::parse);
        return configuration.error().message;
    }

    // A loopback peer that listens on `listen` (if any) and connects to `connect` (if any), with no scouting
    session_configuration loopback(std::vector<std::string> listen, std::vector<std::string> connect = {})
    {
        session_configuration configuration;
        configuration.listen = std::move(listen);
        configuration.connect = std::move(connect);
        configuration.scouting.multicast_enabled = false;
        return configuration;
    }

    session open(const session_configuration& configuration)
    {
        auto opened = session::open(configuration);
        if (!opened)
        {
            FAIL(opened.error().message);
        }
        return *std::move(opened);
    }

    bool wait_for(const std::function<bool()>& predicate, const std::chrono::milliseconds timeout = 5s)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (!predicate())
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                return false;
            }
            std::this_thread::sleep_for(10ms);
        }
        return true;
    }

    bool contains(const std::vector<std::string>& ids, const std::string& id)
    {
        return std::ranges::find(ids, id) != ids.end();
    }
} // namespace

TEST_CASE("parse_session_configuration keeps Zenoh's defaults when there's no zenoh section", "[network][unit]")
{
    const session_configuration defaults;
    CHECK(parsed("") == defaults);
    CHECK(parsed("runtime: { io_threads: 2 }\n") == defaults);
    CHECK(parsed("zenoh:\n") == defaults);
    CHECK(parsed("zenoh: {}\n") == defaults);

    CHECK(defaults.mode == session_mode::peer);
    CHECK(defaults.connect.empty());
    CHECK(defaults.listen.empty());
    CHECK(defaults.scouting.multicast_enabled);
    CHECK(defaults.scouting.multicast_address.empty());
    CHECK(defaults.scouting.multicast_interface.empty());
    CHECK_FALSE(defaults.scouting.autoconnect.has_value());
    CHECK(defaults.scouting.timeout == 1s);
    CHECK_FALSE(defaults.shared_memory.enabled);
    CHECK(defaults.shared_memory.provider_size == std::size_t{ 256 } << 20);
    CHECK_FALSE(defaults.lease.has_value());
    CHECK(defaults.extra_json5.empty());
}

TEST_CASE("parse_session_configuration reads world.yaml's and driver_host.yaml's zenoh blocks", "[network][unit]")
{
    // 01 §7's examples
    const session_configuration world = parsed(R"(
world_id: world-0
zenoh:
  mode: peer
  connect: []
  listen: []
  scouting:
    multicast:
      enabled: true
      autoconnect: []
  shared_memory:
    enabled: false
lockstep:
  host_communication_timeout: 5s
)");
    CHECK(world.mode == session_mode::peer);
    CHECK(world.scouting.multicast_enabled);
    REQUIRE(world.scouting.autoconnect.has_value());
    CHECK(world.scouting.autoconnect->empty());
    CHECK_FALSE(world.shared_memory.enabled);

    const session_configuration host = parsed(R"(
host_id: host-a
zenoh:
  mode: peer
  scouting: { multicast: { enabled: true, autoconnect: [] } }
  shared_memory: { enabled: false }
)");
    CHECK(host == world);
}

TEST_CASE("parse_session_configuration reads both modes, endpoints and scouting settings", "[network][unit]")
{
    const session_configuration client = parsed(R"(
zenoh:
  mode: client
  connect: ["tcp/192.168.1.10:7447", "tcp/[::1]:7447", "tls/router.local:7447?prio=1#iface=eth0"]
  listen: ["udp/0.0.0.0:7447"]
  scouting:
    timeout: 2s
    multicast:
      enabled: false
      address: 224.0.0.224:7446
      interface: auto
      autoconnect: [router, peer, router]
)");
    CHECK(client.mode == session_mode::client);
    CHECK(
        client.connect == std::vector<std::string>{
                              "tcp/192.168.1.10:7447", "tcp/[::1]:7447", "tls/router.local:7447?prio=1#iface=eth0" });
    CHECK(client.listen == std::vector<std::string>{ "udp/0.0.0.0:7447" });
    CHECK(client.scouting.timeout == 2s);
    CHECK_FALSE(client.scouting.multicast_enabled);
    CHECK(client.scouting.multicast_address == "224.0.0.224:7446");
    CHECK(client.scouting.multicast_interface == "auto");
    // Duplicates collapse
    CHECK(client.scouting.autoconnect == std::vector<std::string>{ "router", "peer" });

    CHECK(parsed("zenoh: { mode: peer }").mode == session_mode::peer);
    CHECK(avis::network::to_string(session_mode::peer) == "peer");
    CHECK(avis::network::to_string(session_mode::client) == "client");
}

TEST_CASE("parse_session_configuration reads shared memory, the lease and extra JSON5 settings", "[network][unit]")
{
    const session_configuration configuration = parsed(R"(
zenoh:
  shared_memory: { enabled: true }
  lease: 1h
  extra_json5:
    transport/link/tls/root_ca_certificate: '"ca.pem"'
    access_control/enabled: 'true'
)");
    CHECK(configuration.shared_memory.enabled);
    CHECK(configuration.lease == std::chrono::milliseconds{ 1h });
    // In file order
    REQUIRE(configuration.extra_json5.size() == 2);
    CHECK(
        configuration.extra_json5[0] ==
        std::pair<std::string, std::string>{ "transport/link/tls/root_ca_certificate", "\"ca.pem\"" });
    CHECK(configuration.extra_json5[1] == std::pair<std::string, std::string>{ "access_control/enabled", "true" });

    const auto provider_size = [](const std::string_view size)
    {
        return parsed(std::format("zenoh: {{ shared_memory: {{ provider_size: {} }} }}", size))
            .shared_memory.provider_size;
    };
    CHECK(provider_size("4096") == 4096);
    CHECK(provider_size("4096B") == 4096);
    CHECK(provider_size("64KiB") == std::size_t{ 64 } << 10);
    CHECK(provider_size("256MiB") == std::size_t{ 256 } << 20);
    CHECK(provider_size("2GiB") == std::size_t{ 2 } << 30);

    CHECK(parsed("zenoh: { lease: 500ms }").lease == 500ms);
    CHECK(parsed("zenoh: { lease: 10s }").lease == 10s);
    CHECK(parsed("zenoh: { lease: 5min }").lease == 5min);
    CHECK(parsed("zenoh: { lease: 2m }").lease == 2min);
}

TEST_CASE("parse_session_configuration names the key path of a bad value", "[network][unit]")
{
    struct bad_value
    {
        std::string_view yaml;
        std::string_view path;
    };
    const bad_value cases[]{
        { "zenoh: 5", "zenoh: expected a mapping" },
        { "zenoh: { mode: router }", "zenoh.mode: expected peer or client" },
        { "zenoh: { connect: 'tcp/127.0.0.1:7447' }", "zenoh.connect: expected a list" },
        { "zenoh: { connect: ['tcp/127.0.0.1:7447', bogus] }", "zenoh.connect[1]: expected an endpoint" },
        { "zenoh: { listen: ['/127.0.0.1:7447'] }", "zenoh.listen[0]: expected an endpoint" },
        { "zenoh: { listen: ['tcp/'] }", "zenoh.listen[0]: expected an endpoint" },
        { "zenoh: { listen: ['tcp/?x=1'] }", "zenoh.listen[0]: expected an endpoint" },
        { "zenoh: { listen: ['t cp/1.2.3.4:5'] }", "zenoh.listen[0]: expected an endpoint" },
        { "zenoh: { scouting: { multicast: { autoconnect: [world] } } }",
          "zenoh.scouting.multicast.autoconnect[0]: expected router, peer or client" },
        { "zenoh: { scouting: { multicast: { autoconnect: peer } } }",
          "zenoh.scouting.multicast.autoconnect: expected a list" },
        { "zenoh: { scouting: { multicast: { enabled: maybe } } }",
          "zenoh.scouting.multicast.enabled: expected true or false" },
        { "zenoh: { scouting: { multicast: { address: '' } } }",
          "zenoh.scouting.multicast.address: expected a non-empty string" },
        { "zenoh: { scouting: { multicast: true } }", "zenoh.scouting.multicast: expected a mapping" },
        { "zenoh: { scouting: { timeout: 1 } }", "zenoh.scouting.timeout: expected a positive duration" },
        { "zenoh: { shared_memory: { enabled: 1x } }", "zenoh.shared_memory.enabled: expected true or false" },
        { "zenoh: { shared_memory: { provider_size: 0 } }",
          "zenoh.shared_memory.provider_size: expected a positive size" },
        { "zenoh: { shared_memory: { provider_size: 256MB } }",
          "zenoh.shared_memory.provider_size: expected a positive size" },
        { "zenoh: { shared_memory: { provider_size: -1 } }",
          "zenoh.shared_memory.provider_size: expected a positive size" },
        { "zenoh: { shared_memory: { provider_size: 99999999999GiB } }",
          "zenoh.shared_memory.provider_size: expected a positive size" },
        { "zenoh: { lease: 0s }", "zenoh.lease: expected a positive duration" },
        { "zenoh: { lease: -5s }", "zenoh.lease: expected a positive duration" },
        { "zenoh: { lease: 10 days }", "zenoh.lease: expected a positive duration" },
        { "zenoh: { lease: 99999999999999999h }", "zenoh.lease: expected a positive duration" },
        { "zenoh: { extra_json5: [a] }", "zenoh.extra_json5: expected a mapping" },
        { "zenoh: { extra_json5: { mode: [peer] } }", "zenoh.extra_json5.mode: expected a JSON5 value" },
        // Typos are rejected, not ignored
        { "zenoh: { scoutng: {} }", "zenoh.scoutng: unknown key" },
        { "zenoh: { scouting: { multicast: { autoconect: [] } } }",
          "zenoh.scouting.multicast.autoconect: unknown key" },
        { "zenoh: { shared_memory: { enable: true } }", "zenoh.shared_memory.enable: unknown key" },
    };

    for (const auto& [yaml, path] : cases)
    {
        CAPTURE(yaml);
        const std::string message = parse_failure(yaml);
        CAPTURE(message);
        CHECK(message.contains(path));
    }

    // Positions are 1-based "line:column"
    CHECK(parse_failure("zenoh:\n  mode: router\n").starts_with("2:9: zenoh.mode"));
    // YAML syntax errors have a position but no key path
    CHECK_FALSE(parse_failure("zenoh: [unclosed\n").contains("zenoh."));
    CHECK(parse_failure("- a\n- b\n").contains("the configuration must be a mapping"));
}

TEST_CASE("Zenoh's source locations are dropped from its messages", "[network][unit]")
{
    using avis::network::detail::strip_source_locations;

    CHECK(
        strip_source_locations(
            "Error opening session: No such host is known. (os error 11001) at "
            "C:\\Users\\runner\\.cargo\\git\\zenoh\\io\\src\\lib.rs:62.") ==
        "Error opening session: No such host is known. (os error 11001)");
    // Nested inside a quoted inner message, and at the end
    CHECK(
        strip_source_locations(
            "Json5Err(Message { msg: \"Endpoints must be of the form x: bogus at "
            "C:\\a\\endpoint.rs:615.\", location: None }) at C:\\b\\config.rs:86.") ==
        "Json5Err(Message { msg: \"Endpoints must be of the form x: bogus\", location: None })");
    // " at " that isn't a location stays
    CHECK(strip_source_locations("listening at tcp/127.0.0.1:7447") == "listening at tcp/127.0.0.1:7447");
    CHECK(strip_source_locations("failed at boot time.rs:12 later") == "failed at boot time.rs:12 later");
    CHECK(strip_source_locations("") == "");
}

TEST_CASE("two loopback peers open, see each other and close cleanly", "[network]")
{
    const std::string first_endpoint = avis::tests::free_loopback_endpoint();
    const std::string second_endpoint = avis::tests::free_loopback_endpoint();

    session first = open(loopback({ first_endpoint }));
    session second = open(loopback({ second_endpoint }, { first_endpoint }));
    REQUIRE(first.is_open());
    REQUIRE(second.is_open());

    const std::string first_id = first.zenoh_id();
    const std::string second_id = second.zenoh_id();
    CHECK_FALSE(first_id.empty());
    CHECK(first_id.size() <= 32);
    CHECK(std::ranges::all_of(first_id, [](const char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }));
    CHECK(first_id != second_id);
    CHECK(first.configuration().listen == std::vector<std::string>{ first_endpoint });

    REQUIRE(wait_for([&] { return contains(first.connected_nodes(), second_id); }));
    REQUIRE(wait_for([&] { return contains(second.connected_nodes(), first_id); }));

    // Both ends of a loopback link are on this machine
    CHECK(first.is_local_peer(second_id));
    CHECK(second.is_local_peer(first_id));
    CHECK_FALSE(first.is_local_peer("0123456789abcdef0123456789abcdef"));
    CHECK_FALSE(first.is_local_peer(""));

    // connect confirms the link to a node's locators, and fails for a locator with no link
    const std::vector<std::string> first_locators{ "tcp/127.0.0.1:1", first_endpoint };
    CHECK(second.connect(first_locators).has_value());
    CHECK(second.connect({}).has_value());
    const auto unreachable = second.connect(std::vector<std::string>{ avis::tests::free_loopback_endpoint() }, 50ms);
    REQUIRE_FALSE(unreachable.has_value());
    CHECK(avis::network::is_error(unreachable.error(), network_error_kind::connect_failed));

    second.close();
    CHECK_FALSE(second.is_open());
    CHECK(second.zenoh_id().empty());
    CHECK(second.connected_nodes().empty());
    CHECK_FALSE(second.is_local_peer(first_id));
    const auto closed = second.connect(first_locators);
    REQUIRE_FALSE(closed.has_value());
    CHECK(avis::network::is_error(closed.error(), network_error_kind::declaration_failed));
    second.close(); // idempotent

    // The other side notices the peer has gone
    CHECK(wait_for([&] { return !contains(first.connected_nodes(), second_id); }));
    first.close();
    CHECK_FALSE(first.is_open());
}

TEST_CASE("a session moves, and a moved-from session is closed", "[network]")
{
    session original = open(loopback({ avis::tests::free_loopback_endpoint() }));
    const std::string id = original.zenoh_id();

    session moved = std::move(original);
    CHECK(moved.is_open());
    CHECK(moved.zenoh_id() == id);
    CHECK_FALSE(original.is_open()); // NOLINT(bugprone-use-after-move): moved-from is closed by contract
    CHECK(original.zenoh_id().empty());
    CHECK(original.configuration() == session_configuration{});
    original.close();

    session other = open(loopback({ avis::tests::free_loopback_endpoint() }));
    moved = std::move(other);
    CHECK(moved.is_open());
    CHECK(moved.zenoh_id() != id);
}

TEST_CASE("Zenoh accepts every setting a session_configuration maps", "[network]")
{
    session_configuration configuration = loopback({ avis::tests::free_loopback_endpoint() });
    configuration.scouting.autoconnect = std::vector<std::string>{};
    configuration.scouting.multicast_address = "224.0.0.224:7446";
    configuration.scouting.multicast_interface = "auto";
    configuration.scouting.timeout = 2s;
    configuration.shared_memory.enabled = true;
    configuration.shared_memory.provider_size = std::size_t{ 1 } << 20;
    configuration.lease = 1h;
    configuration.extra_json5 = { { "scouting/gossip/enabled", "false" } };
    CHECK(open(configuration).is_open());

    // Client mode isn't opened (with no router to reach it would retry), but Zenoh accepts its settings
    configuration.scouting.autoconnect = std::vector<std::string>{ "router", "peer" };
    configuration.mode = session_mode::client;
    configuration.listen.clear();
    configuration.connect = { avis::tests::free_loopback_endpoint() };
    CHECK(avis::network::detail::make_zenoh_config(configuration).has_value());
}

TEST_CASE("an endpoint Zenoh can't listen on is session_open_failed with Zenoh's message", "[network]")
{
    const auto opened = session::open(loopback({ "tcp/999.1.1.1:0" }));
    REQUIRE_FALSE(opened.has_value());
    const avis::error& error = opened.error();
    CAPTURE(error.message);
    CHECK(avis::network::is_error(error, network_error_kind::session_open_failed));
    CHECK(error.message.starts_with("Zenoh couldn't open the session: "));
    CHECK_FALSE(error.message.contains("gave no reason"));
    CHECK_FALSE(error.message.contains(".rs:"));
}

TEST_CASE("a value Zenoh rejects is invalid_configuration with Zenoh's message", "[network]")
{
    session_configuration configuration = loopback({});
    configuration.extra_json5 = { { "mode", "\"bogus\"" } };
    const auto opened = session::open(configuration);
    REQUIRE_FALSE(opened.has_value());
    CAPTURE(opened.error().message);
    CHECK(avis::network::is_error(opened.error(), network_error_kind::invalid_configuration));
    CHECK(opened.error().message.contains("Zenoh rejected mode = \"bogus\""));
    CHECK(opened.error().message.contains("unknown variant"));

    configuration.extra_json5 = { { "no/such/key", "1" } };
    const auto unknown = session::open(configuration);
    REQUIRE_FALSE(unknown.has_value());
    CHECK(avis::network::is_error(unknown.error(), network_error_kind::invalid_configuration));
    CHECK(unknown.error().message.contains("unknown key"));

    // Endpoints with Zenoh's syntax but a scheme it doesn't know are Zenoh's to reject too
    configuration.extra_json5.clear();
    configuration.listen = { "nosuchprotocol/127.0.0.1:7447" };
    const auto scheme = session::open(configuration);
    REQUIRE_FALSE(scheme.has_value());
    CHECK(
        (avis::network::is_error(scheme.error(), network_error_kind::invalid_configuration) ||
         avis::network::is_error(scheme.error(), network_error_kind::session_open_failed)));
}

TEST_CASE("close undeclares what is still declared, and refuses to run from a handler", "[network]")
{
    using avis::network::detail::handler_scope;
    using avis::network::detail::session_access;

    session opened = open(loopback({ avis::tests::free_loopback_endpoint() }));
    const auto state = session_access::state(opened);
    REQUIRE(state != nullptr);

    int undeclared = 0;
    const auto kept = avis::network::detail::register_declaration(*state, [&] { ++undeclared; });
    const auto removed = avis::network::detail::register_declaration(*state, [&] { undeclared += 100; });
    REQUIRE(kept.has_value());
    REQUIRE(removed.has_value());
    CHECK(avis::network::detail::unregister_declaration(*state, *removed));
    CHECK_FALSE(avis::network::detail::unregister_declaration(*state, *removed));

    {
        const avis::tests::recorded_assertions assertions;
        const handler_scope scope{ *state };
        CHECK(handler_scope::inside(*state));
        opened.close();
        CHECK(opened.is_open());
        CHECK(undeclared == 0);
#ifndef NDEBUG
        CHECK(assertions.contains("called from one of the session's own handlers"));
#endif
    }
    CHECK_FALSE(handler_scope::inside(*state));

    opened.close();
    CHECK_FALSE(opened.is_open());
    CHECK(undeclared == 1);
    CHECK_FALSE(avis::network::detail::unregister_declaration(*state, *kept));
    // A declaration after close is refused
    CHECK_FALSE(avis::network::detail::register_declaration(*state, [] {}).has_value());
}
