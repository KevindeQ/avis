// Discovery, the endpoints and binding (docs/tasks/12-workbench.md §12.18): against the fake World and fake hosts over
// loopback sessions, and session_binding's rules with scripted endpoints

#include "helpers/fake_host.h"
#include "helpers/fake_support.h"
#include "helpers/fake_world.h"
#include "helpers/network_fixture.h"
#include "helpers/network_ports.h"
#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"
#include "simulation/connection_thread.h"
#include "simulation/discovery.h"
#include "simulation/session_binding.h"
#include "simulation/zenoh_endpoints.h"

#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/runtime.h"
#include "avis/threading/parallel_helpers.h"

#include <stdexec/execution.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace keys = avis::network::keys;
namespace protocol = avis::network::protocol;
namespace world = avis::network::protocol::world;
namespace host = avis::network::protocol::host;
namespace wh = avis::network::protocol::world_host;

using namespace avis::workbench::simulation;
using avis::network::network_error_kind;
using avis::tests::fake_host;
using avis::tests::fake_host_options;
using avis::tests::fake_world;
using avis::tests::fake_world_options;
using avis::threading::sync_wait_result;
using namespace std::chrono_literals;

namespace
{
    constexpr std::string_view session_id = "0123456789abcdef";

    fake_world_options world_options(std::string id = "world-0")
    {
        fake_world_options options{ .world_id = std::move(id) };
        options.catalogue.world_version = "1.2.3";
        options.catalogue.host_name = "machine-w";
        options.catalogue.worlds = { { .world_id = "town", .name = "Town" } };
        options.catalogue.debug_mode = { .enabled = true, .lease_ms = 60000 };
        return options;
    }

    fake_host_options host_options(std::string id)
    {
        fake_host_options options{ .host_id = std::move(id) };
        options.catalogue.host_version = "2.0.0";
        options.catalogue.host_name = "machine-h";
        options.catalogue.models = { { .name = "lane_follower", .version = "1" } };
        return options;
    }

    session_binding::endpoint_factory
        zenoh_factory(const avis::network::session& session, const std::string_view id = session_id)
    {
        const endpoint_options options{ .session_id = std::string{ id }, .workbench_version = "test" };
        return { .world = [&session, options](const std::string& world_id)
                 { return make_world_endpoint(session, options, world_id); },
                 .host = [&session, options](const std::string& host_id, const std::string& as_host_id)
                 { return make_host_endpoint(session, options, host_id, as_host_id); } };
    }

    discovery_result found_by(avis::network::session& session)
    {
        auto found = discover(session, {});
        REQUIRE(found);
        return std::move(*found);
    }

    void check_refused(const avis::result<void>& outcome, const std::string_view text)
    {
        REQUIRE_FALSE(outcome);
        CAPTURE(outcome.error().message);
        CHECK(outcome.error().message.contains(text));
    }
} // namespace

// ---- Discovery

TEST_CASE_METHOD(
    avis::tests::network_fixture, "discovery: a World and hosts are found and described", "[workbench][network]")
{
    open_sessions(1, 2);
    fake_world the_world{ world(), world_options() };
    fake_host first{ host(0), host_options("dh-1") };
    fake_host second{ host(1), host_options("dh-0") };

    // No settle(): what hasn't arrived yet is asked again
    const discovery_result found = found_by(workbench());
    REQUIRE(found.worlds.size() == 1);
    const discovered_world& described = found.worlds[0];
    CHECK(described.id() == "world-0");
    CHECK(described.zenoh_id == world().zenoh_id());
    CHECK(described.compatible);
    CHECK_FALSE(described.conflict);
    CHECK(described.description.world_version == "1.2.3");
    CHECK(described.description.host_name == "machine-w");
    REQUIRE(described.description.worlds.size() == 1);
    CHECK(described.description.worlds[0].name == "Town");
    CHECK(described.description.debug_mode.enabled);
    CHECK(described.description.world_host_api_major == avis::network::world_host_api.major);
    CHECK(described.description.binding.state == protocol::binding_state::unbound);

    REQUIRE(found.hosts.size() == 2);
    CHECK(found.hosts[0].id() == "dh-0"); // sorted
    CHECK(found.hosts[1].id() == "dh-1");
    CHECK(found.hosts[1].zenoh_id == host(0).zenoh_id());
    REQUIRE(found.hosts[1].description.models.size() == 1);
    CHECK(found.hosts[1].description.models[0].name == "lane_follower");
    CHECK(found.problems.empty());
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "discovery: two processes with one id are a conflict and can't be bound",
    "[workbench][network]")
{
    open_sessions(2, 2);
    fake_world first{ world(0), world_options() };
    fake_world second{ world(1), world_options() };
    fake_host dh_first{ host(0), host_options("dh-0") };
    fake_host dh_second{ host(1), host_options("dh-0") };
    settle();

    session_binding binding{ std::string{ session_id }, zenoh_factory(workbench()) };
    CHECK(binding.set_peers(found_by(workbench())).empty());
    REQUIRE(binding.peers().worlds.size() == 2);
    CHECK(binding.peers().worlds[0].conflict);
    CHECK(binding.peers().worlds[1].conflict);
    CHECK(binding.peers().worlds[0].zenoh_id != binding.peers().worlds[1].zenoh_id);
    REQUIRE(binding.peers().hosts.size() == 2);
    CHECK(binding.peers().hosts[0].conflict);

    check_refused(binding.bind_world("world-0"), "several Worlds");
    REQUIRE(binding.set_scenario_hosts({ "host-a" }));
    check_refused(binding.bind_host("host-a", "dh-0"), "several hosts");
    CHECK(first.bound_session().empty());
    CHECK(second.bound_session().empty());
}

TEST_CASE("discovery: a reply that can't be read is a problem, another protocol major is marked", "[workbench][unit]")
{
    discovery_result found;
    SECTION("damaged")
    {
        auto frame = avis::tests::encode_frame(0, world::describe_reply{ .world_id = "world-0" });
        add_world(found, "avis/world/world-0/rpc/describe", "1", frame.span().first(30));
        add_world(found, "avis/world/world-0/rpc/describe", "1", frame.span().first(30)); // a repeated describe
        CHECK(found.worlds.empty());
        REQUIRE(found.problems.size() == 1);
        CHECK(found.problems[0].contains("avis/world/world-0/rpc/describe"));
    }

    SECTION("another major")
    {
        host::describe_reply reply{ .host_id = "dh-0" };
        reply.protocol_major = avis::network::workbench_host_protocol.major + 1;
        auto frame = avis::tests::encode_frame(0, reply);
        add_host(found, "avis/host/dh-0/rpc/describe", "1", frame.span());
        finish_discovery(found);
        REQUIRE(found.hosts.size() == 1);
        CHECK_FALSE(found.hosts[0].compatible);

        session_binding binding{ std::string{ session_id }, {} };
        binding.set_peers(found);
        REQUIRE(binding.set_scenario_hosts({ "host-a" }));
        check_refused(binding.bind_host("host-a", "dh-0"), "another major version");
    }

    SECTION("a repeated describe replaces the earlier one")
    {
        for (const std::string version : { "1", "2" })
        {
            world::describe_reply reply{ .world_id = "world-0", .world_version = version };
            reply.protocol_major = avis::network::workbench_world_protocol.major;
            add_world(found, "avis/world/world-0/rpc/describe", "1", avis::tests::encode_frame(0, reply).span());
        }
        finish_discovery(found);
        REQUIRE(found.worlds.size() == 1);
        CHECK(found.worlds[0].description.world_version == "2");
        CHECK_FALSE(found.worlds[0].conflict);
    }
}

TEST_CASE_METHOD(avis::tests::network_fixture, "discovery: stops on request", "[workbench][network]")
{
    open_sessions(1, 0); // a linked node that never describes itself
    stdexec::inplace_stop_source source;
    source.request_stop();
    const auto found = discover(workbench(), { .settle_for = 1h }, source.get_token());
    REQUIRE_FALSE(found);
    CHECK(found.error().code == static_cast<std::int32_t>(avis::generic_error_kind::cancelled));
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture,
    "discovery: scouting links a World and describes it",
    "[workbench][network][scouting]")
{
    const std::string address = std::format("224.0.0.224:{}", avis::tests::free_loopback_port());
    avis::network::session_configuration configuration;
    configuration.listen = { avis::tests::free_loopback_endpoint() };
    configuration.scouting.multicast_address = address;
    avis::network::session_configuration world_configuration = configuration;
    world_configuration.listen = { avis::tests::free_loopback_endpoint() };
    world_configuration.scouting.autoconnect = std::vector<std::string>{};

    auto world_session = avis::tests::open_session(world_configuration);
    fake_world the_world{ world_session, world_options() };
    auto workbench = avis::tests::open_session(configuration);
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        const discovery_result found = found_by(workbench);
        if (!found.worlds.empty())
        {
            CHECK(found.worlds[0].zenoh_id == world_session.zenoh_id());
            return;
        }
    }
    SKIP("multicast scouting isn't available here: the test's own World was never heard");
}

// ---- The endpoints

TEST_CASE_METHOD(
    avis::tests::network_fixture, "endpoints: a World is loaded, stepped and unloaded", "[workbench][network]")
{
    open_sessions(1, 0);
    fake_world_options options = world_options();
    options.simulated_hosts = { "host-a" };
    const avis::tests::temporary_directory assets;
    std::ofstream{ assets.file("00000000000000ab"), std::ios::binary } << "glTF";
    options.asset_directory = assets.path();
    fake_world the_world{ world(), options };
    settle();

    auto endpoint = make_world_endpoint(workbench(), { .session_id = std::string{ session_id } }, "world-0");
    REQUIRE(endpoint);
    CHECK((*endpoint)->id() == "world-0");
    const auto described = sync_wait_result((*endpoint)->describe());
    REQUIRE(described);
    CHECK(described->world_version == "1.2.3");
    const auto connected = sync_wait_result((*endpoint)->connect());
    REQUIRE(connected);
    CHECK(connected->status == protocol::connect_status::ok);

    // Right after connect, when the World has just declared its session's queryables
    const auto loaded = sync_wait_result((*endpoint)->load({ .scenario_name = "test", .timestep_ns = 100'000'000 }));
    REQUIRE(loaded);
    CHECK(loaded->status == world::load_status::ok);
    CHECK(loaded->step_count == 10);

    const auto stepped =
        sync_wait_result((*endpoint)->step({ .step_index = 0, .simulation_time_ns = 0, .delta_time_ns = 100'000'000 }));
    REQUIRE(stepped);
    CHECK(stepped->step_index == 0);
    CHECK(stepped->status == world::step_status::ok);

    const auto tile = sync_wait_result((*endpoint)->asset(7, 20, 0xab));
    REQUIRE(tile);
    CHECK(tile->contents.size() == 4);
    const auto no_tile = sync_wait_result((*endpoint)->asset(7, 20, 0xac));
    REQUIRE_FALSE(no_tile);
    CHECK(avis::network::is_error(no_tile.error(), network_error_kind::query_failed));

    const auto unloaded = sync_wait_result((*endpoint)->unload());
    REQUIRE(unloaded);
    CHECK(unloaded->status == protocol::reply_status::ok);
    const auto disconnected = sync_wait_result((*endpoint)->disconnect());
    REQUIRE(disconnected);
    CHECK(disconnected->status == protocol::reply_status::ok);
    CHECK(the_world.bound_session().empty());
}

TEST_CASE_METHOD(
    avis::tests::network_fixture, "endpoints: a host is connected under the scenario's id", "[workbench][network]")
{
    open_sessions(0, 1);
    fake_host the_host{ host(), host_options("dh-0") };
    settle();

    auto endpoint = make_host_endpoint(workbench(), { .session_id = std::string{ session_id } }, "dh-0", "host-a");
    REQUIRE(endpoint);
    CHECK((*endpoint)->id() == "dh-0");
    CHECK((*endpoint)->as_host_id() == "host-a");
    const auto described = sync_wait_result((*endpoint)->describe());
    REQUIRE(described);
    CHECK(described->host_version == "2.0.0");
    const auto connected = sync_wait_result((*endpoint)->connect());
    REQUIRE(connected);
    CHECK(connected->status == protocol::connect_status::ok);
    CHECK(connected->id == "host-a");
    const auto layers = sync_wait_result((*endpoint)->layers({ .enabled_layers = { "debug/plan" } }));
    REQUIRE(layers);
    CHECK(the_host.enabled_layers() == std::vector<std::string>{ "debug/plan" });
    REQUIRE(sync_wait_result((*endpoint)->unload()));
    REQUIRE(sync_wait_result((*endpoint)->disconnect()));
    CHECK(the_host.bound_session().empty());
}

TEST_CASE_METHOD(
    avis::tests::network_fixture, "endpoints: a request is sent again until it's answered", "[workbench][network]")
{
    open_sessions(1, 0);
    auto endpoint = make_world_endpoint(
        workbench(), { .session_id = std::string{ session_id }, .retry_interval = 20ms, .retry_for = 5s }, "world-0");
    REQUIRE(endpoint);

    SECTION("the World's queryables come later")
    {
        std::optional<fake_world> the_world;
        std::jthread later{ [&]
                            {
                                std::this_thread::sleep_for(300ms);
                                the_world.emplace(world(), world_options());
                            } };
        const auto connected = sync_wait_result((*endpoint)->connect());
        later.join();
        REQUIRE(connected);
        CHECK(the_world->bound_session() == session_id);
    }

    SECTION("nothing answers")
    {
        auto brief = make_world_endpoint(
            workbench(),
            { .session_id = std::string{ session_id }, .retry_interval = 20ms, .retry_for = 200ms },
            "world-0");
        REQUIRE(brief);
        const auto begin = std::chrono::steady_clock::now();
        const auto connected = sync_wait_result((*brief)->connect());
        REQUIRE_FALSE(connected);
        CHECK(avis::network::is_error(connected.error(), network_error_kind::no_reply));
        CHECK(std::chrono::steady_clock::now() - begin >= 100ms);
        // A step isn't sent again
        const auto stepped = sync_wait_result((*brief)->step({}));
        REQUIRE_FALSE(stepped);
        CHECK(avis::network::is_error(stepped.error(), network_error_kind::no_reply));
    }

    SECTION("a stop ends it")
    {
        stdexec::inplace_stop_source source;
        std::jthread later{ [&]
                            {
                                std::this_thread::sleep_for(200ms);
                                source.request_stop();
                            } };
        const auto begin = std::chrono::steady_clock::now();
        const auto connected = sync_wait_result(
            stdexec::write_env((*endpoint)->connect(), stdexec::prop{ stdexec::get_stop_token, source.get_token() }));
        REQUIRE_FALSE(connected);
        CHECK(connected.error().code == static_cast<std::int32_t>(avis::generic_error_kind::cancelled));
        CHECK(std::chrono::steady_clock::now() - begin < 4s);
    }
}

TEST_CASE_METHOD(avis::tests::network_fixture, "endpoints: an id that makes no key is refused", "[workbench][network]")
{
    open_sessions(0, 0);
    CHECK_FALSE(make_world_endpoint(workbench(), { .session_id = std::string{ session_id } }, "world/0"));
    CHECK_FALSE(make_world_endpoint(workbench(), { .session_id = "" }, "world-0"));
    CHECK_FALSE(make_host_endpoint(workbench(), { .session_id = std::string{ session_id } }, "dh 0", "host-a"));
    CHECK_FALSE(make_host_endpoint(workbench(), { .session_id = std::string{ session_id } }, "dh-0", "*"));
}

// ---- Binding, over loopback

TEST_CASE_METHOD(
    avis::tests::network_fixture, "binding: a World and a host are bound to the session", "[workbench][network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), world_options() };
    fake_host the_host{ host(), host_options("dh-0") };
    settle();

    session_binding binding{ std::string{ session_id }, zenoh_factory(workbench()) };
    binding.set_peers(found_by(workbench()));
    REQUIRE(binding.bind_world("world-0"));
    CHECK(the_world.bound_session() == session_id);
    REQUIRE(binding.world());
    CHECK(binding.world()->endpoint->id() == "world-0");

    check_refused(binding.bind_host("host-a", "dh-0"), "no host 'host-a'"); // the scenario names none yet
    REQUIRE(binding.set_scenario_hosts({ "host-a" }));
    REQUIRE(binding.bind_host("host-a", "dh-0"));
    CHECK(the_host.bound_session() == session_id);
    CHECK(the_host.session_host_id() == "host-a");
    CHECK(binding.last_used() == last_binding{ .world = "world-0", .hosts = { { "host-a", "dh-0" } } });

    // The peers list knows it at once, and the processes say the same
    CHECK(binding.peers().worlds[0].description.binding.session_id == session_id);
    const discovery_result found = found_by(workbench());
    CHECK(found.worlds[0].description.binding.state == protocol::binding_state::bound);
    CHECK(found.worlds[0].description.binding.session_id == session_id);
    CHECK(found.hosts[0].description.binding.session_id == session_id);
    CHECK(binding.set_peers(found).empty());
    CHECK(binding.world());
    CHECK(binding.hosts().size() == 1);

    // Another Workbench gets busy
    session_binding other{ "fedcba9876543210", zenoh_factory(workbench(), "fedcba9876543210") };
    other.set_peers(found);
    check_refused(other.bind_world("world-0"), "busy");
    REQUIRE(other.set_scenario_hosts({ "host-a" }));
    check_refused(other.bind_host("host-a", "dh-0"), "busy");
    CHECK(other.bind_last_used().empty());

    REQUIRE(binding.unbind_host("host-a"));
    CHECK(the_host.bound_session().empty());
    REQUIRE(binding.unbind_world());
    CHECK(the_world.bound_session().empty());
    CHECK(binding.peers().worlds[0].description.binding.state == protocol::binding_state::unbound);
}

TEST_CASE_METHOD(
    avis::tests::network_fixture, "binding: a host whose slot changes is reconnected", "[workbench][network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), world_options() };
    fake_host the_host{ host(), host_options("dh-0") };
    settle();
    session_binding binding{ std::string{ session_id }, zenoh_factory(workbench()) };
    binding.set_peers(found_by(workbench()));
    REQUIRE(binding.bind_world("world-0"));
    REQUIRE(binding.set_scenario_hosts({ "host-a" }));
    REQUIRE(binding.bind_host("host-a", "dh-0"));

    // Not while it runs
    binding.set_simulation_stopped(false);
    CHECK_FALSE(binding.set_scenario_hosts({ "host-b" }));
    check_refused(binding.unbind_world(), "stopped");
    CHECK(the_host.session_host_id() == "host-a");

    // The id edited in the run document
    binding.set_simulation_stopped(true);
    const auto problems = binding.set_scenario_hosts({ "host-b" });
    REQUIRE(problems);
    CHECK(problems->empty());
    CHECK(the_host.session_host_id() == "host-b");
    CHECK(the_host.bound_session() == session_id);
    REQUIRE(binding.hosts().size() == 1);
    CHECK(binding.hosts()[0].slot == "host-b");
    CHECK(binding.hosts()[0].endpoint->as_host_id() == "host-b");

    // No scenario
    REQUIRE(binding.set_scenario_hosts({}));
    CHECK(the_host.bound_session().empty());
    CHECK(binding.hosts().empty());
    CHECK(the_world.bound_session() == session_id); // the World stays
}

// ---- Binding's rules, with scripted endpoints

namespace
{
    // Worlds and hosts that answer at once; what was asked is in `calls`
    struct scripted_processes
    {
        std::vector<std::string> calls;
        std::map<std::string, protocol::connect_status> refusals; // by id

        protocol::connect_status status_of(const std::string& id) const
        {
            const auto found = refusals.find(id);
            return found == refusals.end() ? protocol::connect_status::ok : found->second;
        }

        session_binding::endpoint_factory factory();
        std::vector<std::string> take_calls()
        {
            return std::exchange(calls, {});
        }
    };

    class scripted_world final : public world_endpoint
    {
    public:
        scripted_world(scripted_processes& processes, std::string id) : processes_{ processes }, id_{ std::move(id) } {}

        const std::string& id() const noexcept override
        {
            return id_;
        }

        avis::any_sender_of<world::describe_reply> describe() override
        {
            return stdexec::just(world::describe_reply{});
        }

        avis::any_sender_of<world::connect_reply> connect() override
        {
            processes_.calls.push_back("connect " + id_);
            return stdexec::just(world::connect_reply{ .status = processes_.status_of(id_), .id = id_ });
        }

        avis::any_sender_of<world::disconnect_reply> disconnect(std::chrono::milliseconds) override
        {
            processes_.calls.push_back("disconnect " + id_);
            return stdexec::just(world::disconnect_reply{});
        }

        avis::any_sender_of<world::load_reply> load(const world::load_request&) override
        {
            return stdexec::just(world::load_reply{});
        }

        avis::any_sender_of<world::step_result> step(const world::step_request&) override
        {
            return stdexec::just(world::step_result{});
        }

        avis::any_sender_of<world::unload_reply> unload() override
        {
            return stdexec::just(world::unload_reply{});
        }

        avis::any_sender_of<world::asset_reply> asset(std::uint64_t, std::uint8_t, std::uint64_t) override
        {
            return stdexec::just(world::asset_reply{});
        }

    private:
        scripted_processes& processes_;
        std::string id_;
    };

    class scripted_host final : public host_endpoint
    {
    public:
        scripted_host(scripted_processes& processes, std::string id, std::string as_host_id) :
            processes_{ processes },
            id_{ std::move(id) },
            as_host_id_{ std::move(as_host_id) }
        {}

        const std::string& id() const noexcept override
        {
            return id_;
        }

        const std::string& as_host_id() const noexcept override
        {
            return as_host_id_;
        }

        avis::any_sender_of<host::describe_reply> describe() override
        {
            return stdexec::just(host::describe_reply{});
        }

        avis::any_sender_of<host::connect_reply> connect() override
        {
            processes_.calls.push_back("connect " + id_ + " as " + as_host_id_);
            return stdexec::just(host::connect_reply{ .status = processes_.status_of(id_), .id = as_host_id_ });
        }

        avis::any_sender_of<host::disconnect_reply> disconnect(std::chrono::milliseconds) override
        {
            processes_.calls.push_back("disconnect " + id_ + " as " + as_host_id_);
            return stdexec::just(host::disconnect_reply{});
        }

        avis::any_sender_of<host::load_reply> load(const host::load_request&) override
        {
            return stdexec::just(host::load_reply{});
        }

        avis::any_sender_of<host::unload_reply> unload() override
        {
            return stdexec::just(host::unload_reply{});
        }

        avis::any_sender_of<host::layers_reply> layers(const host::layers_request&) override
        {
            return stdexec::just(host::layers_reply{});
        }

    private:
        scripted_processes& processes_;
        std::string id_;
        std::string as_host_id_;
    };

    session_binding::endpoint_factory scripted_processes::factory()
    {
        return { .world = [this](const std::string& id) -> avis::result<std::unique_ptr<world_endpoint>>
                 { return std::make_unique<scripted_world>(*this, id); },
                 .host = [this](const std::string& id, const std::string& as_host_id)
                     -> avis::result<std::unique_ptr<host_endpoint>>
                 { return std::make_unique<scripted_host>(*this, id, as_host_id); } };
    }

    discovered_world a_world(std::string id, const std::uint16_t api_major = 1)
    {
        discovered_world peer{ .zenoh_id = "z-" + id };
        peer.description.world_id = std::move(id);
        peer.description.world_host_api_major = api_major;
        return peer;
    }

    discovered_host a_host(std::string id, const std::uint16_t api_major = 1)
    {
        discovered_host peer{ .zenoh_id = "z-" + id };
        peer.description.host_id = std::move(id);
        peer.description.world_host_api_major = api_major;
        return peer;
    }

    using calls = std::vector<std::string>;
} // namespace

TEST_CASE("binding: a host of another World–host API major is refused", "[workbench][unit]")
{
    scripted_processes processes;
    session_binding binding{ std::string{ session_id }, processes.factory() };
    binding.set_peers(
        { .worlds = { a_world("old", 1), a_world("new", 2) }, .hosts = { a_host("dh-1", 1), a_host("dh-2", 2) } });
    REQUIRE(binding.set_scenario_hosts({ "host-a", "host-b" }));
    REQUIRE(binding.bind_world("old"));
    REQUIRE(binding.bind_host("host-a", "dh-1"));
    check_refused(binding.bind_host("host-b", "dh-2"), "World–host API 2.0");
    CHECK(processes.take_calls() == calls{ "connect old", "connect dh-1 as host-a" });

    // Another World: the hosts that don't match it go, and it's said
    std::vector<std::string> notes;
    REQUIRE(binding.bind_world("new", &notes));
    CHECK(processes.take_calls() == calls{ "disconnect old", "connect new", "disconnect dh-1 as host-a" });
    REQUIRE(notes.size() == 1);
    CHECK(notes[0].contains("dh-1"));
    CHECK(binding.hosts().empty());
    REQUIRE(binding.bind_host("host-b", "dh-2"));
}

TEST_CASE("binding: changed slots keep, move or disconnect the hosts", "[workbench][unit]")
{
    scripted_processes processes;
    session_binding binding{ std::string{ session_id }, processes.factory(), { .hosts = { { "x", "dh-2" } } } };
    binding.set_peers({ .hosts = { a_host("dh-1"), a_host("dh-2"), a_host("dh-3") } });
    REQUIRE(binding.set_scenario_hosts({ "a", "b", "c" }));
    REQUIRE(binding.bind_host("c", "dh-3"));
    REQUIRE(binding.bind_host("a", "dh-1"));
    REQUIRE(binding.bind_host("b", "dh-2"));
    processes.take_calls();
    REQUIRE(binding.hosts().size() == 3);
    CHECK(binding.hosts()[0].slot == "a"); // the scenario's order
    CHECK(binding.hosts()[2].slot == "c");

    const auto slot_of = [&](const std::string& id)
    {
        const auto found =
            std::ranges::find_if(binding.hosts(), [&](const bound_host& bound) { return bound.endpoint->id() == id; });
        return found == binding.hosts().end() ? std::string{} : found->slot;
    };

    SECTION("a renamed one is reconnected, the others aren't touched")
    {
        REQUIRE(binding.set_scenario_hosts({ "a", "new", "c" }));
        CHECK(processes.take_calls() == calls{ "disconnect dh-2 as b", "connect dh-2 as new" });
        CHECK(binding.last_used().hosts.at("new") == "dh-2");
    }

    SECTION("reordered: nothing changes but the order")
    {
        REQUIRE(binding.set_scenario_hosts({ "c", "b", "a" }));
        CHECK(processes.take_calls().empty());
        CHECK(binding.hosts()[0].slot == "c");
    }

    SECTION("another scenario: the last used place first, then the position, then any")
    {
        REQUIRE(binding.set_scenario_hosts({ "x", "y", "z" }));
        CHECK(slot_of("dh-2") == "x");
        CHECK(slot_of("dh-3") == "z");
        CHECK(slot_of("dh-1") == "y");
    }

    SECTION("fewer places")
    {
        REQUIRE(binding.set_scenario_hosts({ "only" }));
        CHECK(slot_of("dh-1") == "only");
        CHECK(binding.hosts().size() == 1);
    }

    SECTION("one that refuses is reported and left out")
    {
        processes.refusals["dh-2"] = protocol::connect_status::busy;
        const auto problems = binding.set_scenario_hosts({ "a", "new", "c" });
        REQUIRE(problems);
        REQUIRE(problems->size() == 1);
        CHECK((*problems)[0].contains("busy"));
        CHECK(slot_of("dh-2").empty());
    }

    SECTION("a host takes one place, and a place one host")
    {
        REQUIRE(binding.bind_host("a", "dh-2"));
        CHECK(processes.take_calls() == calls{ "disconnect dh-1 as a", "disconnect dh-2 as b", "connect dh-2 as a" });
        CHECK(slot_of("dh-2") == "a");
        CHECK(binding.hosts().size() == 2);
        REQUIRE(binding.bind_host("a", "dh-2")); // again: nothing to do
        CHECK(processes.take_calls().empty());
    }

    SECTION("at exit everything is disconnected, whatever the state")
    {
        binding.set_simulation_stopped(false);
        binding.disconnect_all(100ms);
        CHECK(processes.take_calls().size() == 3);
        CHECK(binding.hosts().empty());
    }
}

TEST_CASE("binding: the last used World and hosts are bound when they're available", "[workbench][unit]")
{
    scripted_processes processes;
    session_binding binding{ std::string{ session_id },
                             processes.factory(),
                             { .world = "world-0", .hosts = { { "host-a", "dh-1" }, { "other", "dh-2" } } } };
    CHECK(binding.wants_last_used());
    CHECK(binding.bind_last_used().empty()); // nothing found
    CHECK(processes.calls.empty());

    binding.set_peers({ .worlds = { a_world("world-0") }, .hosts = { a_host("dh-1"), a_host("dh-2") } });

    SECTION("the World at startup, the hosts once a scenario names them")
    {
        CHECK(binding.bind_last_used().empty());
        CHECK(processes.take_calls() == calls{ "connect world-0" });
        CHECK_FALSE(binding.wants_last_used());
        REQUIRE(binding.set_scenario_hosts({ "host-a", "host-b" }));
        CHECK(binding.wants_last_used());
        CHECK(binding.bind_last_used().empty());
        CHECK(processes.take_calls() == calls{ "connect dh-1 as host-a" });
    }

    SECTION("not one that's bound, in conflict or of another protocol")
    {
        auto peers = binding.peers();
        const int which = GENERATE(0, 1, 2);
        if (which == 0)
        {
            peers.worlds[0].description.binding = { .state = protocol::binding_state::bound, .session_id = "other" };
        }
        peers.worlds[0].conflict = which == 1;
        peers.worlds[0].compatible = which != 2;
        binding.set_peers(peers);
        CHECK(binding.bind_last_used().empty());
        CHECK(processes.calls.empty());
    }

    SECTION("one that refuses is reported")
    {
        processes.refusals["world-0"] = protocol::connect_status::version_mismatch;
        const auto problems = binding.bind_last_used();
        REQUIRE(problems.size() == 1);
        CHECK(problems[0].contains("protocol version"));
        CHECK_FALSE(binding.world());
    }
}

TEST_CASE("binding: what a discovery says about the bound processes", "[workbench][unit]")
{
    scripted_processes processes;
    session_binding binding{ std::string{ session_id }, processes.factory() };
    const discovery_result peers{ .worlds = { a_world("world-0") }, .hosts = { a_host("dh-1") } };
    binding.set_peers(peers);
    REQUIRE(binding.set_scenario_hosts({ "host-a" }));
    REQUIRE(binding.bind_world("world-0"));
    REQUIRE(binding.bind_host("host-a", "dh-1"));
    const discovery_result bound = binding.peers();

    SECTION("one that doesn't answer stays bound")
    {
        CHECK(binding.set_peers({}).empty());
        CHECK(binding.world());
        CHECK(binding.hosts().size() == 1);
    }

    SECTION("one that restarted is dropped")
    {
        discovery_result restarted = peers; // unbound again
        restarted.hosts[0].zenoh_id = "another";
        const auto dropped = binding.set_peers(restarted);
        CHECK(dropped.size() == 2);
        CHECK_FALSE(binding.world());
        CHECK(binding.hosts().empty());
    }

    SECTION("a second process with its id doesn't take its place")
    {
        discovery_result twice = bound;
        twice.worlds.push_back(a_world("world-0"));
        twice.worlds.back().zenoh_id = "another";
        CHECK(binding.set_peers(twice).empty());
        CHECK(binding.world()->zenoh_id == "z-world-0");
    }
}

// ---- The connection thread

namespace
{
    class connection_fixture : public avis::tests::network_fixture
    {
    protected:
        // A Workbench of its own, linked to every World and host of the fixture
        connection_settings settings()
        {
            connection_settings made{ .workbench_version = "test" };
            made.network = avis::tests::loopback_configuration({ avis::tests::free_loopback_endpoint() });
            for (const std::string& endpoint : endpoints_)
            {
                made.network.connect.push_back(endpoint);
            }
            return made;
        }

        void open(const std::size_t worlds, const std::size_t hosts)
        {
            open_sessions(worlds, hosts);
            for (std::size_t index = 0; index < worlds; ++index)
            {
                endpoints_.push_back(world(index).configuration().listen.front());
            }
            for (std::size_t index = 0; index < hosts; ++index)
            {
                endpoints_.push_back(host(index).configuration().listen.front());
            }
        }

        std::unique_ptr<connection_thread> start(connection_settings made)
        {
            auto started = connection_thread::start(
                avis::runtime::thread_pool(), std::move(made), [this] { changes_.fetch_add(1); });
            REQUIRE(started);
            return std::move(*started);
        }

        // Until the commands posted so far are done and `holds` is true of the state
        template<typename Predicate>
        connection_state state_when(connection_thread& connections, Predicate holds)
        {
            connection_state state;
            const bool held = avis::tests::wait_for(
                [&]
                {
                    state = connections.state();
                    return !state.busy && holds(state);
                },
                20s);
            CHECK(held);
            return state;
        }

        std::vector<std::string> endpoints_;
        std::atomic<int> changes_{ 0 };
    };
} // namespace

TEST_CASE_METHOD(
    connection_fixture,
    "connections: the last used World and hosts are bound, and unbound at exit",
    "[workbench][network]")
{
    open(1, 1);
    fake_world the_world{ world(), world_options() };
    fake_host the_host{ host(), host_options("dh-0") };
    connection_settings made = settings();
    made.last_used = { .world = "world-0", .hosts = { { "host-a", "dh-0" } } };
    {
        auto connections = start(made);
        auto state = state_when(*connections, [](const connection_state& s) { return s.world.has_value(); });
        CHECK(the_world.bound_session() == state.session_id);
        CHECK(state.session_id.size() == 16);
        CHECK(the_host.bound_session().empty()); // no scenario yet
        CHECK(changes_.load() > 0);
        CHECK(connections->session() != nullptr);

        connections->set_scenario_hosts({ "host-a" });
        state = state_when(*connections, [](const connection_state& s) { return s.hosts.size() == 1; });
        CHECK(the_host.session_host_id() == "host-a");
        CHECK(state.messages.empty());

        // A run keeps what it has
        connections->set_simulation_stopped(false);
        connections->set_scenario_hosts({ "host-b" });
        state = state_when(*connections, [](const connection_state& s) { return !s.messages.empty(); });
        CHECK(the_host.session_host_id() == "host-a");
    }
    CHECK(avis::tests::wait_for([&] { return the_world.bound_session().empty(); }));
    CHECK(avis::tests::wait_for([&] { return the_host.bound_session().empty(); }));
}

TEST_CASE_METHOD(connection_fixture, "connections: what the Connect dialog picks is bound", "[workbench][network]")
{
    open(2, 1);
    fake_world first{ world(0), world_options("world-0") };
    fake_world second{ world(1), world_options("world-1") };
    fake_host the_host{ host(), host_options("dh-0") };
    auto connections = start(settings());
    CHECK(connections->session() == nullptr); // nothing to look for yet

    connections->set_scenario_hosts({ "host-a" });
    connections->refresh();
    auto state = state_when(*connections, [](const connection_state& s) { return s.searched; });
    CHECK(state.peers.worlds.size() == 2);
    CHECK(state.peers.hosts.size() == 1);
    CHECK_FALSE(state.world);

    connections->connect("world-1", { { "host-a", "dh-0" } });
    state = state_when(*connections, [](const connection_state& s) { return s.hosts.size() == 1; });
    CHECK(second.bound_session() == state.session_id);
    CHECK(first.bound_session().empty());
    CHECK(state.last_used == last_binding{ .world = "world-1", .hosts = { { "host-a", "dh-0" } } });

    connections->connect("world-0", { { "host-a", "" } });
    state = state_when(*connections, [](const connection_state& s) { return s.hosts.empty(); });
    CHECK(first.bound_session() == state.session_id);
    CHECK(second.bound_session().empty());
    CHECK(the_host.bound_session().empty());

    connections->connect("nowhere", {});
    state = state_when(*connections, [](const connection_state& s) { return !s.messages.empty(); });
    CHECK(state.messages[0].contains("nowhere"));
    CHECK(state.world); // what was bound stays
}

TEST_CASE_METHOD(
    connection_fixture, "connections: a network that can't be opened is said, not fatal", "[workbench][network]")
{
    connection_settings made;
    made.network = avis::tests::loopback_configuration({ "tcp/203.0.113.1:7447" }); // not an address of this machine
    auto connections = start(std::move(made));
    connections->refresh();
    const auto state = state_when(*connections, [](const connection_state& s) { return !s.messages.empty(); });
    CHECK(state.messages[0].contains("network"));
    CHECK_FALSE(state.searched);
    CHECK(connections->session() == nullptr);
}
