// The host's service (docs/tasks/20-driver-host.md §20.3) on loopback sessions, with a scripted executor: describe in
// every state, the binding under the scenario's id, every transition of 02a §3.6, the repeats and caches of 02a §3.5,
// and the host_status heartbeat; then driver_host_root.

#include "driver_host/driver_host_configuration.h"
#include "driver_host/driver_host_root.h"
#include "driver_host/host_service.h"
#include "driver_host/run_executor.h"
#include "helpers/fake_support.h"
#include "helpers/network_fixture.h"
#include "helpers/network_ports.h"
#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"

#include "avis/network/key_expressions.h"
#include "avis/network/protocol/diagnostics.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/host/discovery.h"
#include "avis/network/protocol/world_host/lockstep.h"
#include "avis/runtime.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace avis::driver_host;
using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;

namespace
{
    namespace keys = avis::network::keys;
    namespace protocol = avis::network::protocol;
    namespace control = avis::network::protocol::host;
    namespace wh = avis::network::protocol::world_host;
    using wh::host_state;

    constexpr std::string_view process_id = "host-7"; // the process's own id
    constexpr std::string_view scenario_id = "host-a"; // the scenario's
    constexpr std::string_view world_id = "world-0";
    constexpr std::chrono::milliseconds call_timeout = 10s;

    // A run that answers at once, or when the test releases it, and records what it was asked
    class scripted_executor final : public run_executor
    {
    public:
        // ---- The script, set by the test

        std::atomic<bool> hold{ false }; // operations wait for release()
        std::atomic<control::load_status> load_status{ control::load_status::ok };
        std::atomic<bool> fault_advance{ false };
        std::atomic<bool> fault_observe{ false };

        bool holding() const
        {
            const std::scoped_lock lock{ mutex_ };
            return static_cast<bool>(held_);
        }

        // Completes the operation held
        void release()
        {
            std::move_only_function<void()> operation;
            {
                const std::scoped_lock lock{ mutex_ };
                operation = std::exchange(held_, nullptr);
            }
            REQUIRE(operation);
            operation();
        }

        // ---- What happened

        // "load", "advance 0", "observe 0", "replay observe 0", "unload", in order
        std::vector<std::string> calls() const
        {
            const std::scoped_lock lock{ mutex_ };
            return calls_;
        }

        std::size_t count(const std::string_view call) const
        {
            const std::scoped_lock lock{ mutex_ };
            return static_cast<std::size_t>(std::ranges::count(calls_, call));
        }

        run_binding last_binding() const
        {
            const std::scoped_lock lock{ mutex_ };
            return binding_;
        }

        std::vector<std::string> layers() const
        {
            const std::scoped_lock lock{ mutex_ };
            return layers_;
        }

        // ---- run_executor

        void load(run_binding binding, control::load_request request, load_completion done) override
        {
            record("load");
            {
                const std::scoped_lock lock{ mutex_ };
                binding_ = std::move(binding);
                layers_ = request.enabled_layers;
                phase_ = wh::host_phase::loading;
            }
            run([status = load_status.load(), done = std::move(done)]() mutable
                { done({ .status = status, .effective_parameters = "speed: 3" }); });
        }

        void advance(const wh::advance_request request, advance_completion done) override
        {
            record("advance " + std::to_string(request.step_index));
            set_phase(wh::host_phase::advance);
            run(
                [request, fault = fault_advance.load(), number = ++replies_, done = std::move(done)]() mutable
                {
                    done(
                        { .step_index = request.step_index,
                          .status = fault ? wh::phase_status::host_fault : wh::phase_status::ok,
                          .fault_message = fault ? "scripted" : "",
                          .request_count = number });
                });
        }

        void observe(const wh::observe_request request, observe_completion done) override
        {
            record("observe " + std::to_string(request.step_index));
            set_phase(wh::host_phase::observe);
            run(
                [request, fault = fault_observe.load(), number = ++replies_, done = std::move(done)]() mutable
                {
                    done(
                        { .step_index = request.step_index,
                          .status = fault ? wh::phase_status::host_fault : wh::phase_status::ok,
                          .fault_message = fault ? "scripted" : "",
                          .request_count = number });
                });
        }

        void replay(const wh::host_phase phase, const std::uint64_t step, completion done) override
        {
            record((phase == wh::host_phase::advance ? "replay advance " : "replay observe ") + std::to_string(step));
            run([done = std::move(done)]() mutable { done(); });
        }

        void unload(completion done) override
        {
            record("unload");
            run([done = std::move(done)]() mutable { done(); });
        }

        std::vector<std::string> set_layers(std::vector<std::string> enabled) override
        {
            const std::scoped_lock lock{ mutex_ };
            layers_ = std::move(enabled);
            return { "planner/candidates" };
        }

        run_progress progress() const override
        {
            const std::scoped_lock lock{ mutex_ };
            return { .phase = phase_, .phase_elapsed_ms = 42 };
        }

    private:
        void record(std::string call)
        {
            const std::scoped_lock lock{ mutex_ };
            calls_.push_back(std::move(call));
        }

        void set_phase(const wh::host_phase phase)
        {
            const std::scoped_lock lock{ mutex_ };
            phase_ = phase;
        }

        void run(std::move_only_function<void()> operation)
        {
            if (hold)
            {
                const std::scoped_lock lock{ mutex_ };
                held_ = std::move(operation);
                return;
            }
            operation();
        }

        mutable std::mutex mutex_;
        std::move_only_function<void()> held_;
        std::vector<std::string> calls_;
        run_binding binding_;
        std::vector<std::string> layers_;
        wh::host_phase phase_ = wh::host_phase::loading;
        std::uint32_t replies_ = 0;
    };

    host_description test_description()
    {
        return { .host_id = std::string{ process_id },
                 .host_version = "1.0.0",
                 .host_name = "test",
                 .build_id = "abc",
                 .models = { { .name = "parked", .version = "1", .parameters_schema = "fields: []" } },
                 .debug_mode = { .enabled = true, .lease_ms = 3'600'000 } };
    }

    // The Workbench's and the World's side of the protocol, on the Workbench's session (any session may query the keys)
    class peer
    {
    public:
        peer(avis::network::session& session, std::string session_id) :
            session_{ session },
            session_id_{ std::move(session_id) }
        {}

        void appear()
        {
            presence_.emplace(
                avis::tests::make_liveliness(
                    session_, avis::tests::checked_key(keys::workbench_liveliness(session_id_))));
        }

        void disappear()
        {
            presence_.reset();
        }

        control::describe_reply describe() const
        {
            return avis::tests::call<control::describe_reply>(
                session_,
                avis::tests::checked_key(keys::host_rpc(process_id, keys::discovery_method::describe)),
                control::describe_request{ .protocol_major = 1 },
                call_timeout);
        }

        control::connect_reply connect(
            const std::string_view as_host_id = scenario_id,
            const std::uint16_t major = avis::network::workbench_host_protocol.major) const
        {
            return avis::tests::call<control::connect_reply>(
                session_,
                avis::tests::checked_key(keys::host_rpc(process_id, keys::discovery_method::connect)),
                control::connect_request{ .protocol_major = major,
                                          .workbench_version = "test",
                                          .session_id = session_id_,
                                          .as_host_id = std::string{ as_host_id } },
                call_timeout);
        }

        std::string rpc(const keys::host_method method, const std::string_view host = scenario_id) const
        {
            return avis::tests::checked_key(keys::session_host_rpc(session_id_, host, method));
        }

        // Any request, answered later
        template<typename Request>
        std::shared_ptr<avis::tests::pending_reply> later(const keys::host_method method, const Request& request) const
        {
            return avis::tests::pending_reply::start(
                session_, rpc(method), avis::tests::encode_frame(0, request), call_timeout);
        }

        template<typename Reply, typename Request>
        Reply ask(const keys::host_method method, const Request& request) const
        {
            return avis::tests::call<Reply>(session_, rpc(method), request, call_timeout);
        }

        control::load_reply load() const
        {
            return ask<control::load_reply>(keys::host_method::load, load_request());
        }

        wh::advance_reply advance(const std::uint64_t k) const
        {
            return ask<wh::advance_reply>(keys::host_method::advance, wh::advance_request{ .step_index = k });
        }

        wh::observe_reply observe(const std::uint64_t k) const
        {
            return ask<wh::observe_reply>(keys::host_method::observe, wh::observe_request{ .step_index = k });
        }

        control::unload_reply unload() const
        {
            return ask<control::unload_reply>(keys::host_method::unload, control::unload_request{});
        }

        control::disconnect_reply disconnect() const
        {
            return ask<control::disconnect_reply>(keys::host_method::disconnect, control::disconnect_request{});
        }

        control::layers_reply layers(std::vector<std::string> enabled) const
        {
            return ask<control::layers_reply>(
                keys::host_method::layers, control::layers_request{ .enabled_layers = std::move(enabled) });
        }

        static control::load_request load_request()
        {
            return { .world_id = std::string{ world_id }, .enabled_layers = { "from/load" } };
        }

        const std::string& session_id() const noexcept
        {
            return session_id_;
        }

    private:
        avis::network::session& session_;
        std::string session_id_;
        std::optional<avis::network::liveliness_token> presence_;
    };

    template<typename Reply>
    Reply finished(const std::shared_ptr<avis::tests::pending_reply>& pending)
    {
        REQUIRE(pending->wait_for(call_timeout + 5s));
        auto reply = pending->take();
        REQUIRE(reply);
        auto decoded = avis::tests::decode_frame<Reply>(reply->span());
        REQUIRE(decoded);
        return *decoded;
    }

    class service_fixture : public avis::tests::network_fixture
    {
    protected:
        service_fixture() : sessions_open{ (open_sessions(1, 1), true) }, bench{ workbench(), "0123456789abcdef" } {}

        ~service_fixture()
        {
            service.reset();
        }

        // Starts the service on the host's session, and the World's presence; waits until everyone knows them
        void start(host_service_options options = {})
        {
            // The test host is in debug mode: a short patience with the others' tokens, unless a test sets one
            if (options.debug_peer_grace == host_service_options{}.debug_peer_grace)
            {
                options.debug_peer_grace = 100ms;
            }
            world_presence.emplace(
                avis::tests::make_liveliness(world(), avis::tests::checked_key(keys::world_liveliness(world_id))));
            auto started = host_service::start(
                host(), executor, avis::runtime::thread_pool(), test_description(), std::move(options));
            REQUIRE(started);
            service = std::move(*started);
            settle();
            avis::tests::wait_until_declarations_arrive(world(), host());
        }

        // The Workbench appears and connects; waits until it knows the session-scoped queryables
        void bind()
        {
            bench.appear();
            avis::tests::wait_until_declarations_arrive(workbench(), host());
            REQUIRE(bench.connect().status == protocol::connect_status::ok);
            settle();
        }

        void load_ready()
        {
            REQUIRE(bench.load().status == control::load_status::ok);
            REQUIRE(service->state() == host_state::ready);
        }

        bool reaches(const host_state state) const
        {
            return avis::tests::wait_for([&] { return service->state() == state; });
        }

        bool holding() const
        {
            return avis::tests::wait_for([&] { return executor.holding(); });
        }

        // To `state`, with whatever it takes. In loading, advancing and observing the executor holds the operation,
        // and the returned query is its request.
        std::shared_ptr<avis::tests::pending_reply> reach(const host_state state)
        {
            switch (state)
            {
            case host_state::unbound:
                return {};
            case host_state::connected:
                bind();
                return {};
            case host_state::loading:
                {
                    bind();
                    executor.hold = true;
                    auto pending = bench.later(keys::host_method::load, peer::load_request());
                    REQUIRE(holding());
                    return pending;
                }
            case host_state::ready:
                bind();
                load_ready();
                return {};
            case host_state::advancing:
                {
                    reach(host_state::ready);
                    executor.hold = true;
                    auto pending = bench.later(keys::host_method::advance, wh::advance_request{ .step_index = 0 });
                    REQUIRE(holding());
                    return pending;
                }
            case host_state::advanced:
                reach(host_state::ready);
                REQUIRE(bench.advance(0).status == wh::phase_status::ok);
                return {};
            case host_state::observing:
                {
                    reach(host_state::advanced);
                    executor.hold = true;
                    auto pending = bench.later(keys::host_method::observe, wh::observe_request{ .step_index = 0 });
                    REQUIRE(holding());
                    return pending;
                }
            case host_state::faulted:
                reach(host_state::advanced);
                executor.fault_observe = true;
                REQUIRE(bench.observe(0).status == wh::phase_status::host_fault);
                return {};
            }
            return {};
        }

        // Completes the held operation; later ones aren't held
        void release()
        {
            executor.hold = false;
            executor.release();
        }

        bool sessions_open; // first: the sessions open before bench takes the Workbench's
        scripted_executor executor;
        std::optional<avis::network::liveliness_token> world_presence;
        std::unique_ptr<host_service> service;
        peer bench;
    };

    constexpr host_state every_state[] = { host_state::unbound,   host_state::connected, host_state::loading,
                                           host_state::ready,     host_state::advancing, host_state::advanced,
                                           host_state::observing, host_state::faulted };
} // namespace

TEST_CASE_METHOD(service_fixture, "the host answers describe in every state", "[driver_host]")
{
    start();
    for (const host_state state : every_state)
    {
        DYNAMIC_SECTION("state " << static_cast<int>(state))
        {
            const auto pending = reach(state);
            REQUIRE(reaches(state));
            const auto reply = bench.describe();
            CHECK(reply.host_id == process_id); // the process's, also in a session
            CHECK(reply.host_version == "1.0.0");
            CHECK(reply.host_name == "test");
            CHECK(reply.build_id == "abc");
            CHECK(reply.protocol_major == avis::network::workbench_host_protocol.major);
            CHECK(reply.world_host_api_major == avis::network::world_host_api.major);
            REQUIRE(reply.models.size() == 1);
            CHECK(reply.models[0].name == "parked");
            CHECK(reply.models[0].parameters_schema == "fields: []");
            CHECK(reply.debug_mode.enabled);
            CHECK(reply.debug_mode.lease_ms == 3'600'000);
            if (state == host_state::unbound)
            {
                CHECK(reply.binding.state == protocol::binding_state::unbound);
            }
            else
            {
                CHECK(reply.binding.state == protocol::binding_state::bound);
                CHECK(reply.binding.session_id == bench.session_id());
            }
            if (pending)
            {
                release();
                REQUIRE(pending->wait_for(call_timeout));
            }
        }
    }
}

TEST_CASE_METHOD(service_fixture, "a host takes the scenario's id in a session", "[driver_host]")
{
    // The session's hosts, as the World and the Workbench watch them
    std::mutex mutex;
    std::vector<std::pair<std::string, avis::network::liveliness_event>> events;
    const auto watch = avis::tests::make_liveliness_watch(
        world(),
        avis::tests::checked_key(keys::all_session_host_liveliness(bench.session_id())),
        [&](const std::string_view key, const avis::network::liveliness_event event)
        {
            const std::scoped_lock lock{ mutex };
            events.emplace_back(key, event);
        });
    const auto seen = [&](const avis::network::liveliness_event event)
    {
        return avis::tests::wait_for(
            [&]
            {
                const std::scoped_lock lock{ mutex };
                return !events.empty() && events.back() == std::pair{
                    avis::tests::checked_key(keys::session_host_liveliness(bench.session_id(), scenario_id)), event
                };
            });
    };
    start();
    bind();
    CHECK(service->state() == host_state::connected);
    CHECK(service->binding() == run_binding{ .session_id = bench.session_id(), .host_id = std::string{ scenario_id } });
    CHECK(seen(avis::network::liveliness_event::appeared));

    // The keys are host-a's: bench uses them, and the process's own aren't there
    load_ready();
    CHECK(executor.last_binding() == service->binding());
    CHECK(bench.advance(0).status == wh::phase_status::ok);
    const auto wrong = avis::tests::pending_reply::start(
        workbench(),
        bench.rpc(keys::host_method::advance, process_id),
        avis::tests::encode_frame(0, wh::advance_request{ .step_index = 0 }),
        2s);
    REQUIRE(wrong->wait_for(5s));
    CHECK_FALSE(wrong->take());

    CHECK(bench.disconnect().status == protocol::reply_status::ok);
    CHECK(seen(avis::network::liveliness_event::disappeared));
}

TEST_CASE_METHOD(service_fixture, "a host is bound to one session at a time", "[driver_host]")
{
    start();
    CHECK(service->state() == host_state::unbound);
    const peer other{ workbench(), "fedcba9876543210" };

    SECTION("a different major is a version mismatch, and binds nothing")
    {
        CHECK(bench.connect(scenario_id, 99).status == protocol::connect_status::version_mismatch);
        CHECK(service->binding() == run_binding{});
    }

    SECTION("an id that makes no key binds nothing")
    {
        const auto pending = avis::tests::pending_reply::start(
            workbench(),
            avis::tests::checked_key(keys::host_rpc(process_id, keys::discovery_method::connect)),
            avis::tests::encode_frame(
                0,
                control::connect_request{ .protocol_major = avis::network::workbench_host_protocol.major,
                                          .session_id = bench.session_id(),
                                          .as_host_id = "a/b" }),
            call_timeout);
        REQUIRE(pending->wait_for(call_timeout));
        CHECK_FALSE(pending->take());
        CHECK(service->binding() == run_binding{});
        CHECK(service->state() == host_state::unbound);
    }

    SECTION("without as_host_id the host keeps its own")
    {
        const auto reply = bench.connect("");
        CHECK(reply.status == protocol::connect_status::ok);
        CHECK(reply.id == process_id);
        CHECK(service->binding().host_id == process_id);
    }

    SECTION("another session is busy, and so is another slot; the same binding connects again")
    {
        bind();
        const auto again = bench.connect();
        CHECK(again.status == protocol::connect_status::ok);
        CHECK(again.id == scenario_id);

        CHECK(other.connect().status == protocol::connect_status::busy);
        const auto moved = bench.connect("host-b");
        CHECK(moved.status == protocol::connect_status::busy);
        CHECK(moved.id == scenario_id);
        CHECK(service->binding().session_id == bench.session_id());
        CHECK(service->binding().host_id == scenario_id);
    }

    SECTION("disconnect unloads and unbinds")
    {
        bind();
        load_ready();
        CHECK(bench.disconnect().status == protocol::reply_status::ok);
        CHECK(service->state() == host_state::unbound);
        CHECK(service->binding() == run_binding{});
        CHECK(executor.count("unload") == 1);
        CHECK(bench.describe().binding.state == protocol::binding_state::unbound);
        CHECK(other.connect("host-b").status == protocol::connect_status::ok);
        CHECK(service->binding().host_id == "host-b");
    }

    SECTION("without a run, disconnect has nothing to unload")
    {
        bind();
        CHECK(bench.disconnect().status == protocol::reply_status::ok);
        CHECK(executor.count("unload") == 0);
    }
}

TEST_CASE_METHOD(service_fixture, "the Workbench's loss unbinds the host from every state", "[driver_host]")
{
    start();
    for (const host_state state : every_state)
    {
        if (state == host_state::unbound)
        {
            continue;
        }
        DYNAMIC_SECTION("state " << static_cast<int>(state))
        {
            const auto pending = reach(state);
            REQUIRE(reaches(state));
            bench.disappear();
            if (pending)
            {
                // Deferred until the operation returns
                std::this_thread::sleep_for(300ms);
                CHECK(service->state() == state);
                release();
                CHECK(pending->wait_for(call_timeout));
            }
            CHECK(reaches(host_state::unbound));
            CHECK(executor.count("unload") == (state == host_state::connected ? 0 : 1));
        }
    }
}

TEST_CASE_METHOD(service_fixture, "the World's loss unloads the run", "[driver_host]")
{
    start();
    for (const host_state state : every_state)
    {
        if (state == host_state::unbound || state == host_state::connected)
        {
            continue;
        }
        DYNAMIC_SECTION("state " << static_cast<int>(state))
        {
            const auto pending = reach(state);
            REQUIRE(reaches(state));
            world_presence.reset();
            if (pending)
            {
                std::this_thread::sleep_for(300ms);
                CHECK(service->state() == state);
                release();
                CHECK(pending->wait_for(call_timeout));
            }
            CHECK(reaches(host_state::connected)); // still bound
            CHECK(avis::tests::wait_for([&] { return executor.count("unload") == 1; }));
            CHECK(service->binding().session_id == bench.session_id());
            CHECK(bench.advance(0).status == wh::phase_status::out_of_order);
        }
    }

    SECTION("only once loaded")
    {
        bind();
        world_presence.reset();
        std::this_thread::sleep_for(300ms);
        CHECK(service->state() == host_state::connected);
        CHECK(executor.count("unload") == 0);
    }
}

TEST_CASE_METHOD(
    service_fixture, "in debug mode, the World and the Workbench may come back within the grace", "[driver_host]")
{
    // As after a breakpoint: the host's Zenoh drops their links, and makes them again a moment later (02 §8.1)
    start({ .debug_peer_grace = 2s });
    reach(host_state::ready);
    REQUIRE(reaches(host_state::ready));
    bench.disappear();
    world_presence.reset();
    std::this_thread::sleep_for(300ms);
    bench.appear();
    world_presence.emplace(
        avis::tests::make_liveliness(world(), avis::tests::checked_key(keys::world_liveliness(world_id))));
    std::this_thread::sleep_for(2500ms);
    CHECK(service->state() == host_state::ready);
    CHECK(executor.count("unload") == 0);
    CHECK(service->binding().session_id == bench.session_id());

    // Gone for longer than the grace: the run is unloaded and the host unbound, as without debug mode
    bench.disappear();
    CHECK(reaches(host_state::unbound));
    CHECK(executor.count("unload") == 1);
}

TEST_CASE_METHOD(service_fixture, "load and unload follow 02a §3.6", "[driver_host]")
{
    start();

    SECTION("a load that fails leaves the host connected")
    {
        bind();
        executor.load_status = control::load_status::model_not_found;
        CHECK(bench.load().status == control::load_status::model_not_found);
        CHECK(service->state() == host_state::connected);
        CHECK(bench.advance(0).status == wh::phase_status::out_of_order);
    }

    SECTION("a World id that makes no key fails the load")
    {
        bind();
        auto request = peer::load_request();
        request.world_id = "a/b";
        const auto reply = bench.ask<control::load_reply>(keys::host_method::load, request);
        CHECK(reply.status == control::load_status::load_failed);
        CHECK_THAT(reply.message, ContainsSubstring("couldn't watch the World"));
        CHECK(service->state() == host_state::connected);
        CHECK(executor.count("load") == 0);
    }

    SECTION("a load that doesn't decode is refused")
    {
        bind();
        CHECK(
            bench.ask<control::load_reply>(keys::host_method::load, control::unload_request{}).status ==
            control::load_status::invalid_setup);
        CHECK(service->state() == host_state::connected);
    }

    SECTION("the reply is the executor's")
    {
        bind();
        CHECK(bench.load().effective_parameters == "speed: 3");
        CHECK(service->state() == host_state::ready);
    }

    for (const host_state state : { host_state::ready, host_state::advanced, host_state::faulted })
    {
        DYNAMIC_SECTION("load restarts at step 0 from state " << static_cast<int>(state))
        {
            reach(state);
            REQUIRE(reaches(state));
            executor.fault_observe = false;
            load_ready();
            CHECK(executor.count("load") == 2);
            CHECK(executor.count("unload") == 0); // the executor replaces the run
            CHECK(bench.advance(0).status == wh::phase_status::ok);
            CHECK(bench.observe(0).status == wh::phase_status::ok);
            CHECK(bench.advance(1).status == wh::phase_status::ok);
        }

        DYNAMIC_SECTION("unload leaves state " << static_cast<int>(state))
        {
            reach(state);
            REQUIRE(reaches(state));
            CHECK(bench.unload().status == protocol::reply_status::ok);
            CHECK(service->state() == host_state::connected);
            CHECK(executor.count("unload") == 1);
            CHECK(bench.unload().status == protocol::reply_status::ok); // an ok no-op
            CHECK(executor.count("unload") == 1);
        }
    }

    for (const host_state state : { host_state::loading, host_state::advancing, host_state::observing })
    {
        DYNAMIC_SECTION("requests during state " << static_cast<int>(state) << " are deferred, in order")
        {
            const auto pending = reach(state);
            const auto unloading = bench.later(keys::host_method::unload, control::unload_request{});
            std::this_thread::sleep_for(100ms);
            const auto loading = bench.later(keys::host_method::load, peer::load_request());
            std::this_thread::sleep_for(100ms);
            const auto leaving = bench.later(keys::host_method::disconnect, control::disconnect_request{});
            std::this_thread::sleep_for(200ms);
            CHECK(service->state() == state);
            CHECK(executor.count("unload") == 0);
            release();
            CHECK(finished<control::unload_reply>(unloading).status == protocol::reply_status::ok);
            CHECK(finished<control::load_reply>(loading).status == control::load_status::ok);
            CHECK(finished<control::disconnect_reply>(leaving).status == protocol::reply_status::ok);
            CHECK(service->state() == host_state::unbound);
            auto calls = executor.calls();
            REQUIRE(calls.size() >= 3);
            calls.erase(calls.begin(), calls.end() - 3);
            CHECK(calls == std::vector<std::string>{ "unload", "load", "unload" });
        }
    }

    SECTION("while an unload runs, phases are out of order and requests are deferred")
    {
        reach(host_state::advanced);
        executor.hold = true;
        const auto unloading = bench.later(keys::host_method::unload, control::unload_request{});
        REQUIRE(holding());
        CHECK(bench.observe(0).status == wh::phase_status::out_of_order);
        CHECK(bench.advance(0).status == wh::phase_status::out_of_order);
        CHECK(bench.describe().host_id == process_id);
        const auto leaving = bench.later(keys::host_method::disconnect, control::disconnect_request{});
        std::this_thread::sleep_for(200ms);
        CHECK(service->state() == host_state::advanced);
        release();
        CHECK(finished<control::unload_reply>(unloading).status == protocol::reply_status::ok);
        CHECK(finished<control::disconnect_reply>(leaving).status == protocol::reply_status::ok);
        CHECK(executor.count("unload") == 1);
    }
}

TEST_CASE_METHOD(service_fixture, "the host's phases follow 02a §3.5 and §3.6", "[driver_host]")
{
    start();
    using wh::phase_status;

    SECTION("steps run in order")
    {
        reach(host_state::ready);
        for (std::uint64_t k = 0; k < 3; ++k)
        {
            const auto advanced = bench.advance(k);
            CHECK(advanced.status == phase_status::ok);
            CHECK(advanced.step_index == k);
            CHECK(service->state() == host_state::advanced);
            const auto observed = bench.observe(k);
            CHECK(observed.status == phase_status::ok);
            CHECK(observed.step_index == k);
            CHECK(service->state() == host_state::ready);
        }
        CHECK(
            executor.calls() ==
            std::vector<std::string>{
                "load", "advance 0", "observe 0", "advance 1", "observe 1", "advance 2", "observe 2" });
    }

    SECTION("nothing is accepted before a load")
    {
        reach(host_state::connected);
        const auto reply = bench.advance(0);
        CHECK(reply.status == phase_status::out_of_order);
        CHECK_THAT(reply.fault_message, ContainsSubstring("no run is loaded"));
        CHECK(bench.observe(0).status == phase_status::out_of_order);
    }

    SECTION("while loading, phases are out of order")
    {
        const auto loading = reach(host_state::loading);
        CHECK(bench.advance(0).status == phase_status::out_of_order);
        release();
        CHECK(finished<control::load_reply>(loading).status == control::load_status::ok);
    }

    SECTION("other steps are out of order, and change nothing")
    {
        reach(host_state::ready);
        CHECK(bench.advance(1).status == phase_status::out_of_order);
        CHECK(bench.observe(0).status == phase_status::out_of_order);
        CHECK(service->state() == host_state::ready);
        CHECK(bench.advance(0).status == phase_status::ok);
        CHECK(bench.advance(1).status == phase_status::out_of_order);
        CHECK(bench.observe(1).status == phase_status::out_of_order);
        CHECK(service->state() == host_state::advanced);
        CHECK(bench.observe(0).status == phase_status::ok);
        CHECK(bench.advance(1).status == phase_status::ok);
        CHECK(bench.advance(0).status == phase_status::out_of_order); // the step before
        CHECK(bench.observe(0).status == phase_status::out_of_order);
        CHECK(executor.calls() == std::vector<std::string>{ "load", "advance 0", "observe 0", "advance 1" });
    }

    SECTION("a repeat of a phase last answered is cached and re-published, without the model")
    {
        reach(host_state::ready);
        const auto advanced = bench.advance(0);
        CHECK(bench.advance(0).request_count == advanced.request_count);
        CHECK(service->state() == host_state::advanced);
        const auto observed = bench.observe(0);
        CHECK(bench.observe(0).request_count == observed.request_count);
        CHECK(bench.advance(0).request_count == advanced.request_count);
        CHECK(service->state() == host_state::ready);
        CHECK(
            executor.calls() ==
            std::vector<std::string>{
                "load", "advance 0", "replay advance 0", "observe 0", "replay observe 0", "replay advance 0" });
        CHECK(bench.advance(1).status == phase_status::ok);
    }

    SECTION("a repeat of the phase in progress is held, and answered with the same result")
    {
        auto first = reach(host_state::advancing);
        auto repeat = bench.later(keys::host_method::advance, wh::advance_request{ .step_index = 0 });
        std::this_thread::sleep_for(200ms);
        CHECK(bench.advance(1).status == phase_status::out_of_order);
        CHECK(bench.observe(0).status == phase_status::out_of_order);
        release();
        const auto advanced = finished<wh::advance_reply>(first);
        CHECK(finished<wh::advance_reply>(repeat).request_count == advanced.request_count);
        CHECK(executor.count("advance 0") == 1);

        executor.hold = true;
        first = bench.later(keys::host_method::observe, wh::observe_request{ .step_index = 0 });
        REQUIRE(holding());
        repeat = bench.later(keys::host_method::observe, wh::observe_request{ .step_index = 0 });
        std::this_thread::sleep_for(200ms);
        // The advance's reply is there meanwhile, without a replay
        CHECK(bench.advance(0).request_count == advanced.request_count);
        release();
        const auto observed = finished<wh::observe_reply>(first);
        CHECK(finished<wh::observe_reply>(repeat).request_count == observed.request_count);
        CHECK(executor.calls() == std::vector<std::string>{ "load", "advance 0", "observe 0" });
    }

    SECTION("a faulted advance stays faulted")
    {
        reach(host_state::ready);
        executor.fault_advance = true;
        const auto fault = bench.advance(0);
        CHECK(fault.status == phase_status::host_fault);
        CHECK(fault.fault_message == "scripted");
        CHECK(service->state() == host_state::faulted);
        executor.fault_advance = false;
        const auto again = bench.advance(0);
        CHECK(again.status == phase_status::host_fault);
        CHECK(again.request_count == fault.request_count);
        CHECK(bench.observe(0).status == phase_status::out_of_order);
        CHECK(bench.advance(1).status == phase_status::out_of_order);
        CHECK(executor.calls() == std::vector<std::string>{ "load", "advance 0" });
    }

    SECTION("a faulted observe stays faulted")
    {
        reach(host_state::faulted);
        const auto again = bench.observe(0);
        CHECK(again.status == phase_status::host_fault);
        CHECK(again.fault_message == "scripted");
        const auto next = bench.advance(1);
        CHECK(next.status == phase_status::out_of_order);
        CHECK_THAT(next.fault_message, ContainsSubstring("faulted"));
        CHECK(bench.observe(1).status == phase_status::out_of_order);
        CHECK(executor.calls() == std::vector<std::string>{ "load", "advance 0", "observe 0" });
    }

    SECTION("a request that doesn't decode is a fault of the request only")
    {
        reach(host_state::ready);
        CHECK(
            bench.ask<wh::advance_reply>(keys::host_method::advance, control::unload_request{}).status ==
            phase_status::host_fault);
        CHECK(service->state() == host_state::ready);
        CHECK(bench.advance(0).status == phase_status::ok);
    }
}

TEST_CASE_METHOD(service_fixture, "layers are set in every bound state", "[driver_host]")
{
    start();
    for (const host_state state : every_state)
    {
        if (state == host_state::unbound)
        {
            continue;
        }
        DYNAMIC_SECTION("state " << static_cast<int>(state))
        {
            const auto pending = reach(state);
            REQUIRE(reaches(state));
            const auto reply = bench.layers({ "planner/candidates" }); // at once, also while an operation runs
            CHECK(reply.status == protocol::reply_status::ok);
            CHECK(reply.known_layers == std::vector<std::string>{ "planner/candidates" });
            CHECK(executor.layers() == std::vector<std::string>{ "planner/candidates" });
            if (pending)
            {
                release();
                CHECK(pending->wait_for(call_timeout));
            }
            CHECK(executor.layers() == std::vector<std::string>{ "planner/candidates" });
        }
    }
}

TEST_CASE_METHOD(service_fixture, "the endpoints come and go with the binding, around the phases", "[driver_host]")
{
    class recorded_endpoints final : public avis::application::session_endpoints
    {
    public:
        avis::result<void> bind(const std::string_view session, const std::string_view id) override
        {
            record("bind " + std::string{ session } + " " + std::string{ id });
            return {};
        }

        void unbind() override
        {
            record("unbind");
        }

        void step_started(const std::uint64_t step) override
        {
            record("step " + std::to_string(step));
        }

        void step_ended() override
        {
            record("end");
        }

        std::vector<std::string> take()
        {
            const std::scoped_lock lock{ mutex };
            return std::exchange(events, {});
        }

    private:
        void record(std::string event)
        {
            const std::scoped_lock lock{ mutex };
            events.push_back(std::move(event));
        }

        std::mutex mutex;
        std::vector<std::string> events;
    };
    using events = std::vector<std::string>;

    recorded_endpoints endpoints;
    start({ .endpoints = { &endpoints } });
    CHECK(endpoints.take().empty());
    bind();
    CHECK(endpoints.take() == events{ "bind 0123456789abcdef host-a" });
    // A phase ends after its reply: the next reply is behind it
    load_ready();
    CHECK(bench.layers({}).known_layers.size() == 1);
    CHECK(endpoints.take() == events{ "end" });
    REQUIRE(bench.advance(0).status == wh::phase_status::ok);
    REQUIRE(bench.observe(0).status == wh::phase_status::ok);
    REQUIRE(bench.observe(0).status == wh::phase_status::ok); // a repeat publishes again
    CHECK(bench.layers({}).known_layers.size() == 1);
    CHECK(endpoints.take() == events{ "step 0", "end", "step 0", "end", "step 0", "end" });
    bench.disconnect();
    CHECK(endpoints.take() == events{ "unbind" });
    service.reset();
}

TEST_CASE_METHOD(service_fixture, "host_status beats during a load and a slow phase", "[driver_host]")
{
    start();
    bind();
    struct beat
    {
        std::chrono::steady_clock::time_point at;
        wh::host_status status;
    };
    std::mutex mutex;
    std::vector<beat> beats;
    const auto subscriber = avis::tests::make_subscriber(
        workbench(),
        avis::tests::checked_key(keys::host_status(bench.session_id(), scenario_id)),
        [&](const avis::network::message_view sample)
        {
            if (auto status = avis::tests::decode_frame<wh::host_status>(sample.payload()))
            {
                const std::scoped_lock lock{ mutex };
                beats.push_back({ std::chrono::steady_clock::now(), *status });
            }
        });
    avis::tests::wait_until_declarations_arrive(workbench(), host());
    const auto last_state = [&]
    {
        const std::scoped_lock lock{ mutex };
        return beats.empty() ? host_state::unbound : beats.back().status.state;
    };
    const auto take = [&]
    {
        const std::scoped_lock lock{ mutex };
        return std::exchange(beats, {});
    };
    // One at the start, one every 500 ms, one at the end with the state after it (best effort: allow one lost or late)
    const auto check = [](const std::vector<beat>& all,
                          const host_state during,
                          const wh::host_phase phase,
                          const std::uint64_t step,
                          const host_state after)
    {
        CHECK(all.size() >= 5);
        CHECK(all.size() <= 7);
        REQUIRE(all.size() >= 2);
        for (std::size_t index = 0; index + 1 < all.size(); ++index)
        {
            CHECK(all[index].status.state == during);
            CHECK(all[index].status.step_index == step);
            CHECK(all[index].status.phase_elapsed_ms == 42);
            CHECK(all[index].status.debug_mode == 1);
            if (index > 0)
            {
                CHECK(all[index].status.phase == phase);
                CHECK(all[index].at - all[index - 1].at >= 350ms);
                CHECK(all[index].at - all[index - 1].at <= 800ms);
            }
        }
        CHECK(all.back().status.state == after);
        CHECK(all.back().status.phase == phase);
    };

    executor.hold = true;
    const auto loading = bench.later(keys::host_method::load, peer::load_request());
    REQUIRE(holding());
    std::this_thread::sleep_for(2200ms);
    release();
    CHECK(finished<control::load_reply>(loading).status == control::load_status::ok);
    REQUIRE(avis::tests::wait_for([&] { return last_state() == host_state::ready; }));
    check(take(), host_state::loading, wh::host_phase::loading, 0, host_state::ready);

    REQUIRE(bench.advance(0).status == wh::phase_status::ok);
    REQUIRE(bench.observe(0).status == wh::phase_status::ok);
    REQUIRE(bench.advance(1).status == wh::phase_status::ok);
    REQUIRE(avis::tests::wait_for([&] { return last_state() == host_state::advanced; }));
    take();
    executor.hold = true;
    const auto observing = bench.later(keys::host_method::observe, wh::observe_request{ .step_index = 1 });
    REQUIRE(holding());
    std::this_thread::sleep_for(2200ms);
    release();
    CHECK(finished<wh::observe_reply>(observing).status == wh::phase_status::ok);
    REQUIRE(avis::tests::wait_for([&] { return last_state() == host_state::ready; }));
    check(take(), host_state::observing, wh::host_phase::observe, 1, host_state::ready);

    // Nothing beats outside a load or a phase, nor while unloading
    executor.hold = true;
    const auto unloading = bench.later(keys::host_method::unload, control::unload_request{});
    REQUIRE(holding());
    std::this_thread::sleep_for(700ms);
    release();
    CHECK(finished<control::unload_reply>(unloading).status == protocol::reply_status::ok);
    std::this_thread::sleep_for(700ms);
    CHECK(take().empty());
}

TEST_CASE_METHOD(service_fixture, "the service stops in the middle of an operation", "[driver_host]")
{
    start();
    const auto pending = reach(host_state::observing);
    service.reset();
    release(); // the completion comes after the service is gone, and is dropped
    CHECK(pending->wait_for(call_timeout));
}

TEST_CASE_METHOD(service_fixture, "an invalid host id doesn't start", "[driver_host]")
{
    auto description = test_description();
    description.host_id = "a/b";
    CHECK_FALSE(host_service::start(host(), executor, avis::runtime::thread_pool(), description));
}

namespace
{
    // As many application threads as main gives the runtime
    class root_fixture : public avis::tests::network_fixture
    {
    protected:
        root_fixture() : network_fixture{ configuration() } {}

    private:
        static avis::runtime_configuration configuration()
        {
            avis::runtime_configuration configuration = avis::tests::small_runtime_configuration();
            configuration.application_threads = 4;
            return configuration;
        }
    };
} // namespace

TEST_CASE_METHOD(root_fixture, "driver_host_root makes the host discoverable", "[driver_host]")
{
    open_sessions(0, 0);
    driver_host_configuration configuration;
    configuration.host_id = "host-9";
    const avis::tests::temporary_directory cache_directory;
    configuration.tile_cache.path = cache_directory.path() / "tiles";
    avis::network::session_configuration zenoh;
    zenoh.scouting.multicast_enabled = false;
    zenoh.scouting.autoconnect = std::vector<std::string>{};
    zenoh.listen = { avis::tests::free_loopback_endpoint() };
    zenoh.connect = workbench().configuration().listen;

    // Hashes that can't be recorded end the process
    const auto refused = driver_host_root::create(
        configuration, { .record_hashes = cache_directory.path() / "missing" / "hashes.txt", .zenoh = zenoh });
    REQUIRE_FALSE(refused);

    const auto hashes = cache_directory.path() / "hashes.txt";
    auto root = driver_host_root::create(configuration, { .record_hashes = hashes, .zenoh = zenoh });
    REQUIRE(root);
    CHECK(std::filesystem::exists(hashes));
    REQUIRE(
        avis::tests::wait_for(
            [&]
            {
                const auto nodes = workbench().connected_nodes();
                return std::ranges::find(nodes, (*root)->session().zenoh_id()) != nodes.end();
            }));
    avis::tests::wait_until_declarations_arrive((*root)->session(), workbench());
    const auto reply = avis::tests::call<control::describe_reply>(
        workbench(),
        avis::tests::checked_key(keys::host_rpc("host-9", keys::discovery_method::describe)),
        control::describe_request{ .protocol_major = 1 },
        call_timeout);
    CHECK(reply.host_id == "host-9");
    CHECK_FALSE(reply.host_version.empty());
    CHECK_FALSE(reply.build_id.empty());
    CHECK_FALSE(reply.debug_mode.enabled);
    CHECK(reply.models.size() == model::built_in_models().all().size());
    CHECK(std::ranges::contains(reply.models, "test_parked", &control::model_info::name));
    CHECK((*root)->service().state() == host_state::unbound);

    // Its telemetry, once it's bound
    std::atomic<int> messages = 0;
    auto telemetry = avis::tests::make_subscriber(
        workbench(),
        avis::tests::checked_key(keys::host_telemetry("0123456789abcdef", "host-a")),
        [&](const avis::network::message_view sample)
        {
            const auto message = avis::tests::decode_frame<protocol::telemetry>(sample.payload());
            messages += message && message->counters.at(0).name == "process.private_bytes" &&
                        message->counters.at(0).value > 0.0;
        });
    avis::tests::wait_until_declarations_arrive(workbench(), (*root)->session());
    REQUIRE(
        avis::tests::call<control::connect_reply>(
            workbench(),
            avis::tests::checked_key(keys::host_rpc("host-9", keys::discovery_method::connect)),
            control::connect_request{ .protocol_major = 1, .session_id = "0123456789abcdef", .as_host_id = "host-a" },
            call_timeout)
            .status == protocol::connect_status::ok);
    CHECK(avis::tests::wait_for([&] { return messages > 0; }));
}
