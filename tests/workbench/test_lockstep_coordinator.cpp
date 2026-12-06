// The lockstep coordinator (docs/tasks/12-workbench.md §12.19): against the fake World and fake hosts over loopback
// sessions, with the Workbench's endpoints, scene stream and watches. Time limits are scaled down: a communication
// timeout of 400 ms stands for 5 s.

#include "helpers/fake_host.h"
#include "helpers/fake_support.h"
#include "helpers/fake_world.h"
#include "helpers/network_fixture.h"
#include "simulation/lockstep_coordinator.h"
#include "simulation/lockstep_watches.h"
#include "simulation/scene_stream.h"
#include "simulation/zenoh_endpoints.h"

#include "avis/network/error.h"
#include "avis/network/key_expressions.h"
#include "avis/threading/parallel_helpers.h"

#include <stdexec/execution.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace keys = avis::network::keys;
namespace protocol = avis::network::protocol;
namespace world = avis::network::protocol::world;
namespace host = avis::network::protocol::host;

using namespace avis::workbench::simulation;
using avis::any_sender_of;
using avis::tests::fake_host;
using avis::tests::fake_host_options;
using avis::tests::fake_world;
using avis::tests::fake_world_options;
using avis::threading::sync_wait_result;
using namespace std::chrono_literals;

namespace
{
    using clock = std::chrono::steady_clock;

    constexpr std::int64_t timestep_ns = 100'000'000;
    constexpr auto communication_timeout = 400ms;

    // What the coordinator sent, in order: "load world", "load host-a", "step 3", and the replies' arrivals
    class request_log
    {
    public:
        void add(std::string entry)
        {
            const std::scoped_lock lock{ mutex_ };
            entries_.push_back(std::move(entry));
        }

        std::vector<std::string> entries() const
        {
            const std::scoped_lock lock{ mutex_ };
            return entries_;
        }

        std::size_t count(const std::string& entry) const
        {
            const std::scoped_lock lock{ mutex_ };
            return static_cast<std::size_t>(std::ranges::count(entries_, entry));
        }

    private:
        mutable std::mutex mutex_;
        std::vector<std::string> entries_;
    };

    template<typename Reply>
    any_sender_of<Reply> logged(any_sender_of<Reply> sender, request_log& log, std::string reply_entry)
    {
        return std::move(sender) | stdexec::then(
                                       [&log, reply_entry = std::move(reply_entry)](Reply reply) noexcept
                                       {
                                           log.add(reply_entry);
                                           return reply;
                                       });
    }

    // The Zenoh endpoints, with what's sent logged
    class logged_world final : public world_endpoint
    {
    public:
        logged_world(std::shared_ptr<world_endpoint> inner, request_log& log) : inner_{ std::move(inner) }, log_{ log }
        {}

        const std::string& id() const noexcept override
        {
            return inner_->id();
        }

        any_sender_of<world::describe_reply> describe() override
        {
            return inner_->describe();
        }

        any_sender_of<world::connect_reply> connect() override
        {
            return inner_->connect();
        }

        any_sender_of<world::disconnect_reply> disconnect(const std::chrono::milliseconds timeout) override
        {
            return inner_->disconnect(timeout);
        }

        any_sender_of<world::load_reply> load(const world::load_request& request) override
        {
            log_.add("load world");
            return logged(inner_->load(request), log_, "world loaded");
        }

        any_sender_of<world::step_result> step(const world::step_request& request) override
        {
            log_.add(std::format("step {}", request.step_index));
            return inner_->step(request);
        }

        any_sender_of<world::unload_reply> unload() override
        {
            log_.add("unload world");
            return inner_->unload();
        }

        any_sender_of<world::asset_reply> asset(std::uint64_t tile, std::uint8_t lod, std::uint64_t hash) override
        {
            return inner_->asset(tile, lod, hash);
        }

        world_endpoint& inner()
        {
            return *inner_;
        }

    private:
        std::shared_ptr<world_endpoint> inner_;
        request_log& log_;
    };

    class logged_host final : public host_endpoint
    {
    public:
        logged_host(std::shared_ptr<host_endpoint> inner, request_log& log, std::function<void()> before_load = {}) :
            inner_{ std::move(inner) },
            log_{ log },
            before_load_{ std::move(before_load) }
        {}

        const std::string& id() const noexcept override
        {
            return inner_->id();
        }

        const std::string& as_host_id() const noexcept override
        {
            return inner_->as_host_id();
        }

        any_sender_of<host::describe_reply> describe() override
        {
            return inner_->describe();
        }

        any_sender_of<host::connect_reply> connect() override
        {
            return inner_->connect();
        }

        any_sender_of<host::disconnect_reply> disconnect(const std::chrono::milliseconds timeout) override
        {
            return inner_->disconnect(timeout);
        }

        any_sender_of<host::load_reply> load(const host::load_request& request) override
        {
            if (before_load_)
            {
                before_load_();
            }
            log_.add("load " + as_host_id());
            last_load_ = request;
            return inner_->load(request);
        }

        any_sender_of<host::unload_reply> unload() override
        {
            log_.add("unload " + as_host_id());
            return inner_->unload();
        }

        any_sender_of<host::layers_reply> layers(const host::layers_request& request) override
        {
            return inner_->layers(request);
        }

        std::optional<host::load_request> last_load_;

    private:
        std::shared_ptr<host_endpoint> inner_;
        request_log& log_;
        std::function<void()> before_load_;
    };

    fake_host_options host_options(std::string process_id, const bool debug_mode = false)
    {
        fake_host_options options{ .host_id = std::move(process_id), .heartbeat_interval = 100ms };
        options.debug_mode.enabled = debug_mode;
        return options;
    }

    // Each step: two World messages and two of each host
    avis::tests::world_step_script world_script(const std::uint64_t step)
    {
        avis::tests::world_step_script script;
        script.messages.push_back(
            avis::tests::make_stream_message(
                keys::world_scene_channel::transform, protocol::transform_update{ .step_index = step }));
        script.messages.push_back(
            avis::tests::make_stream_message(
                keys::world_scene_channel::properties, protocol::entity_properties{ .step_index = step }));
        return script;
    }

    avis::tests::host_step_script host_script(const std::uint64_t step)
    {
        avis::tests::host_step_script script;
        script.observe.messages.push_back(
            avis::tests::make_stream_message(
                keys::host_scene_channel::transform, protocol::transform_update{ .step_index = step }));
        script.observe.messages.push_back(
            avis::tests::make_stream_message(
                keys::host_scene_channel::event, protocol::timeline_event{ .step_index = step }));
        return script;
    }

    world::step_request step_request(const std::uint64_t step)
    {
        return { .step_index = step,
                 .simulation_time_ns = static_cast<std::int64_t>(step) * timestep_ns,
                 .delta_time_ns = timestep_ns };
    }

    struct harness_options
    {
        std::vector<std::pair<std::string, std::string>> hosts; // process id, scenario id
        std::vector<bool> hosts_debug_mode;
        lockstep_options lockstep{ .communication_timeout = communication_timeout, .long_step_notice = 250ms };
        std::function<void()> before_host_load;
    };

    // The Workbench: bound endpoints, the scene stream, the coordinator and its watches
    class harness
    {
    public:
        harness(avis::network::session& session, harness_options options) :
            session_{ session },
            session_id_{ keys::generate_session_id() },
            presence_{ avis::tests::make_liveliness(
                session, avis::tests::checked_key(keys::workbench_liveliness(session_id_))) }
        {
            const endpoint_options endpoints{ .session_id = session_id_, .workbench_version = "test" };
            auto world_endpoint = make_world_endpoint(session, endpoints, "world-0");
            REQUIRE(world_endpoint);
            world_ = std::make_shared<logged_world>(std::move(*world_endpoint), log);
            REQUIRE(sync_wait_result(world_->connect())->status == protocol::connect_status::ok);

            lockstep_peers peers{ .world = world_, .hosts_debug_mode = options.hosts_debug_mode };
            for (const auto& [process_id, slot] : options.hosts)
            {
                auto endpoint = make_host_endpoint(session, endpoints, process_id, slot);
                REQUIRE(endpoint);
                auto logged = std::make_shared<logged_host>(std::move(*endpoint), log, options.before_host_load);
                REQUIRE(sync_wait_result(logged->connect())->status == protocol::connect_status::ok);
                hosts_.push_back(logged);
                peers.hosts.push_back(logged);
                host_ids_.push_back(slot);
            }

            auto stream = scene_stream::subscribe(
                session, session_id_, "world-0", host_ids_, { .communication_timeout = communication_timeout });
            REQUIRE(stream);
            stream_ = std::move(*stream);
            coordinator_ = std::make_unique<lockstep_coordinator>(std::move(peers), stream_.get(), options.lockstep);
            auto watches = lockstep_watches::declare(session, session_id_, "world-0", host_ids_, *coordinator_);
            REQUIRE(watches);
            watches_ = std::move(*watches);
        }

        ~harness()
        {
            watches_.reset();
            coordinator_.reset();
        }

        lockstep_coordinator& coordinator()
        {
            return *coordinator_;
        }

        run_request run() const
        {
            run_request request;
            request.world = { .scenario_name = "lockstep", .world_setup = "world: {}", .timestep_ns = timestep_ns };
            for (const std::string& slot : host_ids_)
            {
                request.world.hosts.push_back({ .host_id = slot, .spawn = "spawn", .visibility_group = "shared" });
                request.hosts.push_back({ .host_setup = "host: {}", .contact_mesh = { 1, 2, 3 } });
            }
            return request;
        }

        // Updates the coordinator until an event of type Event, which is returned; the events before it are kept
        template<typename Event>
        std::optional<Event> next(const std::chrono::milliseconds timeout = 10s)
        {
            const auto deadline = clock::now() + timeout;
            while (clock::now() < deadline)
            {
                if (auto found = take<Event>())
                {
                    return found;
                }
                pump();
                std::this_thread::sleep_for(2ms);
            }
            return take<Event>();
        }

        // Updates the coordinator for a while
        void pump_for(const std::chrono::milliseconds duration)
        {
            const auto deadline = clock::now() + duration;
            while (clock::now() < deadline)
            {
                pump();
                std::this_thread::sleep_for(2ms);
            }
        }

        // The events not taken yet, and empties them
        std::vector<lockstep_event> events()
        {
            return std::exchange(events_, {});
        }

        // Loads and waits for the load
        load_finished load()
        {
            REQUIRE(coordinator_->load(run(), clock::now()));
            auto loaded = next<load_finished>();
            REQUIRE(loaded);
            return std::move(*loaded);
        }

        // Sends step k and waits for it to complete; its messages are taken
        step_completed step(const std::uint64_t k)
        {
            REQUIRE(coordinator_->step(step_request(k), clock::now()));
            auto completed = next<step_completed>();
            REQUIRE(completed);
            take_messages(completed->result);
            return std::move(*completed);
        }

        std::vector<stream_message> take_messages(const world::step_result& result)
        {
            auto messages = stream_->take(result);
            REQUIRE(messages);
            return std::move(*messages);
        }

        logged_world& world_endpoint_of()
        {
            return *world_;
        }

        logged_host& host_endpoint_of(const std::size_t index)
        {
            return *hosts_.at(index);
        }

        const std::string& session_id() const
        {
            return session_id_;
        }

        request_log log;

    private:
        void pump()
        {
            for (lockstep_event& event : coordinator_->update(clock::now()))
            {
                events_.push_back(std::move(event));
            }
        }

        template<typename Event>
        std::optional<Event> take()
        {
            const auto found = std::ranges::find_if(
                events_, [](const lockstep_event& event) { return std::holds_alternative<Event>(event); });
            if (found == events_.end())
            {
                return std::nullopt;
            }
            Event event = std::get<Event>(std::move(*found));
            events_.erase(found);
            return event;
        }

        avis::network::session& session_;
        std::string session_id_;
        avis::network::liveliness_token presence_;
        std::shared_ptr<logged_world> world_;
        std::vector<std::shared_ptr<logged_host>> hosts_;
        std::vector<std::string> host_ids_;
        std::unique_ptr<scene_stream> stream_;
        std::unique_ptr<lockstep_coordinator> coordinator_;
        std::unique_ptr<lockstep_watches> watches_;
        std::vector<lockstep_event> events_;
    };

    // The events as text, for the checks that there are none
    std::string describe(const std::vector<lockstep_event>& events)
    {
        std::string text;
        for (const lockstep_event& event : events)
        {
            if (const auto* failed = std::get_if<step_failed>(&event))
            {
                text += std::format("[failed {} {}: {}]", to_string(failed->failure), failed->process, failed->message);
            }
            else if (const auto* completed = std::get_if<step_completed>(&event))
            {
                text += std::format("[completed {}{}]", completed->result.step_index, completed->late ? " late" : "");
            }
            else if (const auto* loaded = std::get_if<load_finished>(&event))
            {
                text += std::format("[loaded {} {}]", loaded->ok, loaded->message);
            }
            else if (std::holds_alternative<unload_finished>(event))
            {
                text += "[unloaded]";
            }
            else
            {
                text += "[layers]";
            }
        }
        return text;
    }

    template<typename Event>
    bool has(const std::vector<lockstep_event>& events)
    {
        return std::ranges::any_of(
            events, [](const lockstep_event& event) { return std::holds_alternative<Event>(event); });
    }

    process_state status_of(lockstep_coordinator& coordinator, const std::string& id)
    {
        const auto states = coordinator.statuses(clock::now());
        const auto found = std::ranges::find(states, id, &process_state::id);
        REQUIRE(found != states.end());
        return *found;
    }
} // namespace

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "lockstep: the World loads first, then the hosts, then step 0; 100 steps and unload succeed",
    "[workbench][network]")
{
    open_sessions(1, 2);
    fake_world the_world{ world(), fake_world_options{ .step_count = 100, .heartbeat_interval = 100ms } };
    fake_host host_a{ host(0), host_options("dh-a") };
    fake_host host_b{ host(1), host_options("dh-b") };
    the_world.set_default_script(world_script);
    for (std::uint64_t step = 0; step < 100; ++step)
    {
        host_a.script_step(step, host_script(step));
        host_b.script_step(step, host_script(step));
    }
    settle();

    // Before the hosts' loads, the World answers step 0 with not_ready (02 §7.2 rule 4)
    std::optional<world::step_status> early;
    harness* workbench_side = nullptr;
    harness_options options{ .hosts = { { "dh-a", "host-a" }, { "dh-b", "host-b" } } };
    options.before_host_load = [&]
    {
        if (!early)
        {
            const auto result = sync_wait_result(workbench_side->world_endpoint_of().inner().step(step_request(0)));
            REQUIRE(result);
            early = result->status;
        }
    };
    harness bench{ workbench(), options };
    workbench_side = &bench;

    CHECK_FALSE(bench.coordinator().step(step_request(0), clock::now())); // nothing loaded

    const load_finished loaded = bench.load();
    REQUIRE(loaded.ok);
    CHECK(loaded.step_count == 100);
    REQUIRE(loaded.hosts.size() == 2);
    CHECK(loaded.hosts[0]->status == host::load_status::ok);
    CHECK(early == world::step_status::not_ready);
    CHECK(the_world.loads() == 1);
    CHECK(host_a.loads() == 1);
    CHECK(host_b.loads() == 1);

    // What the World's reply gives each host
    const auto& request_b = bench.host_endpoint_of(1).last_load_;
    REQUIRE(request_b);
    CHECK(request_b->world_id == "world-0");
    CHECK(request_b->host_index == 1);
    CHECK(request_b->step_count == 100);
    CHECK(request_b->timestep_ns == timestep_ns);
    REQUIRE(loaded.world);
    CHECK(request_b->vehicle_entity == loaded.world->hosts.at(1).vehicle_entity);
    CHECK(request_b->host_setup == "host: {}");

    const std::vector<std::string> order = bench.log.entries();
    REQUIRE(order.size() == 4);
    CHECK(order[0] == "load world");
    CHECK(order[1] == "world loaded");
    CHECK(
        std::ranges::is_permutation(
            std::vector(order.begin() + 2, order.end()), std::vector<std::string>{ "load host-a", "load host-b" }));

    // Step 1 before step 0: the World refuses it as out of order, a protocol error that can be retried
    REQUIRE(bench.coordinator().step(step_request(1), clock::now()));
    auto refused = bench.next<step_failed>();
    REQUIRE(refused);
    CHECK(refused->failure == lockstep_failure::protocol_error);
    CHECK(kind_of(refused->failure) == avis::simulation::step_failure_kind::failure);

    // A new load starts again at step 0
    REQUIRE(bench.load().ok);
    for (std::uint64_t step = 0; step < 100; ++step)
    {
        INFO("step " << step);
        const step_completed completed = bench.step(step);
        CHECK(completed.result.step_index == step);
        CHECK(completed.result.status == (step == 99 ? world::step_status::end_of_data : world::step_status::ok));
        CHECK_FALSE(completed.late);
        CHECK(completed.result.sources.size() == 3);
        CHECK(the_world.executions(step) == 1);
        CHECK_FALSE(bench.coordinator().step_in_flight());
    }
    CHECK(describe(bench.events()) == "");

    bench.coordinator().unload(clock::now());
    const auto unloaded = bench.next<unload_finished>();
    REQUIRE(unloaded);
    CHECK(unloaded->problems.empty());
    CHECK(the_world.state() == protocol::world_state::connected);
    CHECK_FALSE(bench.coordinator().loaded());
    CHECK(bench.log.count("unload world") == 1);
    CHECK(bench.log.count("unload host-a") == 1);
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "lockstep: a refused load reports its diagnostics, and silence during the load fails it",
    "[workbench][network]")
{
    open_sessions(1, 1);
    fake_world_options world_options{};
    world_options.load_failure = world::load_status::spawn_not_found;
    fake_world the_world{ world(), world_options };
    fake_host host_a{ host(0), host_options("dh-a") };
    settle();
    harness bench{ workbench(), { .hosts = { { "dh-a", "host-a" } } } };

    const load_finished loaded = bench.load();
    CHECK_FALSE(loaded.ok);
    CHECK(loaded.failure == lockstep_failure::load_failed);
    CHECK(loaded.message.contains("spawn_not_found"));
    CHECK(host_a.loads() == 0);
    CHECK(bench.log.count("load host-a") == 0);
    CHECK_FALSE(bench.coordinator().loaded());
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "lockstep: a slow World that keeps sending world_status, or keeps streaming, doesn't fail; a silent "
    "one fails after the communication timeout",
    "[workbench][network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), fake_world_options{ .step_count = 10, .heartbeat_interval = 100ms } };
    fake_host host_a{ host(0), host_options("dh-a") };
    the_world.set_default_script(world_script);
    for (std::uint64_t step = 0; step < 10; ++step)
    {
        host_a.script_step(step, host_script(step));
    }

    // Step 1 waits five communication timeouts for host-a, with heartbeats (20 s against 5 s in the real thing)
    auto waiting = world_script(1);
    waiting.compute_delay = 2000ms;
    waiting.waiting_for = "host-a";
    the_world.script_step(1, waiting);

    // Step 2 trickles 3 MB over about 2 s, after its reply (30 MB over 10 s)
    auto trickled = world_script(2);
    for (std::uint32_t index = 0; index < 20; ++index)
    {
        protocol::geometry_update geometry{ .step_index = 2, .entity = protocol::entity_id{ 1000 + index } };
        geometry.chunks.push_back({ .positions = std::vector<Eigen::Vector3f>(12'500, Eigen::Vector3f::Ones()) });
        trickled.messages.push_back(
            avis::tests::make_stream_message(keys::world_scene_channel::geometry, std::move(geometry)));
    }
    trickled.trickle = 100ms;
    trickled.publish_after_reply = true;
    the_world.script_step(2, trickled);

    // Step 3 is silent for 1.5 s
    auto silent = world_script(3);
    silent.compute_delay = 1500ms;
    silent.heartbeats = false;
    the_world.script_step(3, silent);
    settle();

    harness bench{ workbench(), { .hosts = { { "dh-a", "host-a" } } } };
    REQUIRE(bench.load().ok);
    bench.step(0);

    SECTION("waiting for a host with heartbeats")
    {
        REQUIRE(bench.coordinator().step(step_request(1), clock::now()));
        bench.pump_for(1000ms);
        CHECK(describe(bench.events()) == "");
        CHECK(bench.coordinator().long_step_text(clock::now()).starts_with("Waiting for host-a: "));
        const process_state waited = status_of(bench.coordinator(), "host-a");
        CHECK(waited.status == process_status::waiting);
        auto completed = bench.next<step_completed>();
        REQUIRE(completed);
        CHECK_FALSE(completed->late);
        CHECK(describe(bench.events()) == "");
        CHECK(bench.coordinator().long_step_text(clock::now()).empty());
    }

    SECTION("a stream trickled after the reply")
    {
        bench.step(1);
        REQUIRE(bench.coordinator().step(step_request(2), clock::now()));
        auto completed = bench.next<step_completed>();
        REQUIRE(completed);
        CHECK(describe(bench.events()) == "");
        const auto messages = bench.take_messages(completed->result);
        CHECK(messages.size() == 24); // the World's 22 and host-a's 2
    }

    SECTION("silence")
    {
        bench.step(1);
        bench.step(2);
        const auto sent = clock::now();
        REQUIRE(bench.coordinator().step(step_request(3), sent));
        auto failed = bench.next<step_failed>();
        REQUIRE(failed);
        const auto after = clock::now() - sent;
        CHECK(after >= communication_timeout);
        CHECK(after < 1400ms);
        CHECK(failed->failure == lockstep_failure::world_silent);
        CHECK(failed->step == 3u);
        CHECK(failed->process == "world-0");
        CHECK(status_of(bench.coordinator(), "world-0").status == process_status::unresponsive);
    }
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "lockstep: a late result after a pause on silence completes, and the retry sends nothing",
    "[workbench][network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), fake_world_options{ .step_count = 10, .heartbeat_interval = 100ms } };
    fake_host host_a{ host(0), host_options("dh-a") };
    the_world.set_default_script(world_script);
    for (std::uint64_t step = 0; step < 10; ++step)
    {
        host_a.script_step(step, host_script(step));
    }
    auto silent = world_script(1);
    silent.compute_delay = 1200ms;
    silent.heartbeats = false;
    the_world.script_step(1, silent);
    settle();

    harness bench{ workbench(), { .hosts = { { "dh-a", "host-a" } } } };
    REQUIRE(bench.load().ok);
    bench.step(0);

    REQUIRE(bench.coordinator().step(step_request(1), clock::now()));
    auto failed = bench.next<step_failed>();
    REQUIRE(failed);
    CHECK(failed->failure == lockstep_failure::world_silent);

    // The paused step keeps its reply and messages
    auto late = bench.next<step_completed>();
    REQUIRE(late);
    CHECK(late->late);
    CHECK(late->result.step_index == 1);
    CHECK(bench.take_messages(late->result).size() == 4);
    CHECK(status_of(bench.coordinator(), "world-0").status == process_status::connected);

    // Nothing is in flight to retry: the next step goes on
    CHECK_FALSE(bench.coordinator().step_in_flight());
    bench.step(2);
    CHECK(bench.log.count("step 1") == 1);
    CHECK(the_world.executions(1) == 1);
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "lockstep: a retry while the silent step is still in progress is held and runs it once",
    "[workbench][network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), fake_world_options{ .step_count = 10, .heartbeat_interval = 100ms } };
    fake_host host_a{ host(0), host_options("dh-a") };
    the_world.set_default_script(world_script);
    for (std::uint64_t step = 0; step < 10; ++step)
    {
        host_a.script_step(step, host_script(step));
    }
    auto silent = world_script(1);
    silent.compute_delay = 1000ms;
    silent.heartbeats = false;
    the_world.script_step(1, silent);
    settle();

    // Silent for 600 ms, then retried at once: the World ends the step 400 ms later, within the retry's 600 ms
    harness_options options{ .hosts = { { "dh-a", "host-a" } } };
    options.lockstep.communication_timeout = 600ms;
    harness bench{ workbench(), options };
    REQUIRE(bench.load().ok);
    bench.step(0);
    REQUIRE(bench.coordinator().step(step_request(1), clock::now()));
    REQUIRE(bench.next<step_failed>());

    REQUIRE(bench.coordinator().step(step_request(1), clock::now())); // Retry
    auto completed = bench.next<step_completed>();
    REQUIRE(completed);
    CHECK(completed->result.step_index == 1);
    CHECK(bench.take_messages(completed->result).size() == 4);
    CHECK(bench.log.count("step 1") == 2);
    CHECK(the_world.executions(1) == 1);
    CHECK(describe(bench.events()) == "");
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "lockstep: host_unresponsive, then Retry re-sends only the silent host's phase and the step commits",
    "[workbench][network]")
{
    open_sessions(1, 2);
    fake_world the_world{ world(),
                          fake_world_options{ .step_count = 10, .heartbeat_interval = 100ms, .host_timeout = 300ms } };
    fake_host host_a{ host(0), host_options("dh-a") };
    fake_host host_b{ host(1), host_options("dh-b") };
    the_world.set_default_script(world_script);
    for (std::uint64_t step = 0; step < 10; ++step)
    {
        host_a.script_step(step, host_script(step));
        host_b.script_step(step, host_script(step));
    }
    auto stalled = host_script(2);
    stalled.advance.delay = 800ms;
    stalled.advance.heartbeats = false;
    host_a.script_step(2, stalled);
    settle();

    harness bench{ workbench(), { .hosts = { { "dh-a", "host-a" }, { "dh-b", "host-b" } } } };
    REQUIRE(bench.load().ok);
    bench.step(0);
    bench.step(1);

    REQUIRE(bench.coordinator().step(step_request(2), clock::now()));
    auto failed = bench.next<step_failed>();
    REQUIRE(failed);
    CHECK(failed->failure == lockstep_failure::host_unresponsive);
    CHECK(failed->process == "host-a");
    CHECK(kind_of(failed->failure) == avis::simulation::step_failure_kind::failure);
    CHECK(status_of(bench.coordinator(), "host-a").status == process_status::unresponsive);

    // Retried once host-a has finished: before, the World would find it silent again
    bench.pump_for(800ms);
    REQUIRE(bench.coordinator().step(step_request(2), clock::now())); // Retry
    auto completed = bench.next<step_completed>();
    CAPTURE(describe(bench.events()));
    REQUIRE(completed);
    CHECK(completed->result.status == world::step_status::ok);
    CHECK(bench.log.count("step 2") == 2);
    using avis::network::protocol::world_host::host_phase;
    CHECK(host_a.executions(2, host_phase::advance) == 1);
    CHECK(host_b.executions(2, host_phase::advance) == 1);
    CHECK(host_b.executions(2, host_phase::observe) == 1);
    CHECK(status_of(bench.coordinator(), "host-a").status == process_status::connected);
    bench.take_messages(completed->result);
    bench.step(3);
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "lockstep: a host fault needs a reload, which restarts at step 0",
    "[workbench][network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), fake_world_options{ .step_count = 10, .heartbeat_interval = 100ms } };
    fake_host host_a{ host(0), host_options("dh-a") };
    the_world.set_default_script(world_script);
    for (std::uint64_t step = 0; step < 10; ++step)
    {
        host_a.script_step(step, host_script(step));
    }
    auto faulty = host_script(1);
    faulty.observe.fault = "division by zero";
    host_a.script_step(1, faulty);
    settle();

    harness bench{ workbench(), { .hosts = { { "dh-a", "host-a" } } } };
    REQUIRE(bench.load().ok);
    bench.step(0);
    REQUIRE(bench.coordinator().step(step_request(1), clock::now()));
    auto failed = bench.next<step_failed>();
    REQUIRE(failed);
    CHECK(failed->failure == lockstep_failure::host_fault);
    CHECK(failed->process == "host-a");
    CHECK(failed->message.contains("division by zero"));
    CHECK(kind_of(failed->failure) == avis::simulation::step_failure_kind::fault);
    CHECK(status_of(bench.coordinator(), "host-a").status == process_status::faulted);
    CHECK_FALSE(bench.coordinator().step(step_request(1), clock::now())); // only a reload leaves it

    host_a.script_step(1, host_script(1));
    REQUIRE(bench.load().ok);
    CHECK(status_of(bench.coordinator(), "host-a").status == process_status::connected);
    bench.step(0);
    bench.step(1);
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "lockstep: a host's lost token is host_lost; in debug mode it reads suspended? and never times out",
    "[workbench][network]")
{
    open_sessions(1, 1);
    SECTION("a normal host")
    {
        fake_world the_world{ world(), fake_world_options{ .step_count = 10, .heartbeat_interval = 100ms } };
        fake_host host_a{ host(0), host_options("dh-a") };
        the_world.set_default_script(world_script);
        host_a.script_step(0, host_script(0));
        settle();
        harness bench{ workbench(), { .hosts = { { "dh-a", "host-a" } } } };
        REQUIRE(bench.load().ok);
        bench.step(0);

        // Its session token goes with its binding
        REQUIRE(sync_wait_result(bench.host_endpoint_of(0).disconnect(5s)));
        auto lost = bench.next<step_failed>();
        REQUIRE(lost);
        CHECK(lost->failure == lockstep_failure::host_lost);
        CHECK(lost->process == "host-a");
        CHECK_FALSE(lost->step); // between two steps
        CHECK(status_of(bench.coordinator(), "host-a").status == process_status::disconnected);
        CHECK_FALSE(bench.coordinator().step(step_request(1), clock::now()));

        // Back again, it's stale until it's reconnected and the run restarts (A-16)
        REQUIRE(sync_wait_result(bench.host_endpoint_of(0).connect())->status == protocol::connect_status::ok);
        bench.pump_for(500ms);
        CHECK(status_of(bench.coordinator(), "host-a").status == process_status::stale);
    }

    SECTION("a host in debug mode")
    {
        fake_world the_world{
            world(), fake_world_options{ .step_count = 10, .heartbeat_interval = 100ms, .host_timeout = 300ms }
        };
        fake_host host_a{ host(0), host_options("dh-a", true) };
        the_world.set_default_script(world_script);
        host_a.script_step(0, host_script(0));
        auto paused = host_script(1);
        paused.advance.delay = 1500ms; // at a breakpoint: no heartbeats
        paused.advance.heartbeats = false;
        host_a.script_step(1, paused);
        host_a.script_step(2, host_script(2));
        settle();
        harness bench{ workbench(), { .hosts = { { "dh-a", "host-a" } }, .hosts_debug_mode = { true } } };
        REQUIRE(bench.load().ok);
        bench.step(0);

        REQUIRE(bench.coordinator().step(step_request(1), clock::now()));
        bench.pump_for(800ms);
        CHECK(describe(bench.events()) == "");
        CAPTURE(bench.coordinator().long_step_text(clock::now()));
        CHECK(bench.coordinator().long_step_text(clock::now()).starts_with("Waiting for host-a (debug mode), "));
        auto completed = bench.next<step_completed>();
        REQUIRE(completed);
        CHECK(completed->result.status == world::step_status::ok);

        REQUIRE(sync_wait_result(bench.host_endpoint_of(0).disconnect(5s)));
        bench.pump_for(500ms);
        CHECK(describe(bench.events()) == "");
        const process_state suspended = status_of(bench.coordinator(), "host-a");
        CHECK(suspended.status == process_status::suspended);
        CHECK(to_string(suspended.status) == "suspended?");
        REQUIRE(sync_wait_result(bench.host_endpoint_of(0).connect())->status == protocol::connect_status::ok);
        bench.pump_for(300ms);
        CHECK(status_of(bench.coordinator(), "host-a").status == process_status::connected);
    }
}

// ---- The rules with scripted endpoints: replies come at once, or never (a stopped sender is never reported)

namespace
{
    class scripted_world final : public world_endpoint
    {
    public:
        const std::string& id() const noexcept override
        {
            return id_;
        }

        any_sender_of<world::describe_reply> describe() override
        {
            return stdexec::just_stopped();
        }

        any_sender_of<world::connect_reply> connect() override
        {
            return stdexec::just_stopped();
        }

        any_sender_of<world::disconnect_reply> disconnect(std::chrono::milliseconds) override
        {
            return stdexec::just_stopped();
        }

        any_sender_of<world::load_reply> load(const world::load_request& request) override
        {
            ++loads;
            world::load_reply reply{ .step_count = 10 };
            for (const world::load_host& entry : request.hosts)
            {
                if (entry.host_id != missing_host)
                {
                    reply.hosts.push_back({ .host_id = entry.host_id, .vehicle_entity = 42 });
                }
            }
            return stdexec::just(std::move(reply));
        }

        any_sender_of<world::step_result> step(const world::step_request& request) override
        {
            ++steps;
            if (step_error)
            {
                return stdexec::just_error(*step_error);
            }
            if (silent)
            {
                return stdexec::just_stopped();
            }
            return stdexec::just(world::step_result{ .step_index = request.step_index + index_offset });
        }

        any_sender_of<world::unload_reply> unload() override
        {
            if (unload_unanswered)
            {
                return stdexec::just_stopped();
            }
            return stdexec::just(world::unload_reply{});
        }

        any_sender_of<world::asset_reply> asset(std::uint64_t, std::uint8_t, std::uint64_t) override
        {
            return stdexec::just_stopped();
        }

        int loads = 0;
        int steps = 0;
        bool silent = false;
        bool unload_unanswered = false; // the unload stays in flight
        std::uint64_t index_offset = 0;
        std::string missing_host;
        std::optional<avis::error> step_error;

    private:
        std::string id_ = "world-0";
    };

    class scripted_host final : public host_endpoint
    {
    public:
        explicit scripted_host(std::string slot) : slot_{ std::move(slot) } {}

        const std::string& id() const noexcept override
        {
            return slot_;
        }

        const std::string& as_host_id() const noexcept override
        {
            return slot_;
        }

        any_sender_of<host::describe_reply> describe() override
        {
            return stdexec::just_stopped();
        }

        any_sender_of<host::connect_reply> connect() override
        {
            return stdexec::just_stopped();
        }

        any_sender_of<host::disconnect_reply> disconnect(std::chrono::milliseconds) override
        {
            return stdexec::just_stopped();
        }

        any_sender_of<host::load_reply> load(const host::load_request& request) override
        {
            last_load = request;
            return stdexec::just(host::load_reply{});
        }

        any_sender_of<host::unload_reply> unload() override
        {
            return stdexec::just(host::unload_reply{});
        }

        // Knows what it's asked to turn on, and "planner/candidates", which it has only asked about
        any_sender_of<host::layers_reply> layers(const host::layers_request& request) override
        {
            last_layers = request.enabled_layers;
            if (layers_error)
            {
                return stdexec::just_error(*layers_error);
            }
            host::layers_reply reply{ .known_layers = request.enabled_layers };
            reply.known_layers.emplace_back("planner/candidates");
            return stdexec::just(std::move(reply));
        }

        std::optional<host::load_request> last_load;
        std::optional<std::vector<std::string>> last_layers;
        std::optional<avis::error> layers_error;

    private:
        std::string slot_;
    };

    run_request scripted_run(const std::vector<std::string>& slots)
    {
        run_request request;
        request.world.timestep_ns = timestep_ns;
        for (const std::string& slot : slots)
        {
            request.world.hosts.push_back({ .host_id = slot });
            request.hosts.emplace_back();
        }
        return request;
    }

    template<typename Event>
    std::optional<Event> first_of(std::vector<lockstep_event> events)
    {
        for (lockstep_event& event : events)
        {
            if (auto* found = std::get_if<Event>(&event))
            {
                return std::move(*found);
            }
        }
        return std::nullopt;
    }
} // namespace

TEST_CASE("lockstep: the coordinator's rules with scripted endpoints", "[workbench][unit]")
{
    auto the_world = std::make_shared<scripted_world>();
    auto the_host = std::make_shared<scripted_host>("host-a");
    const auto t0 = clock::now();
    lockstep_peers peers{ .world = the_world, .hosts = { the_host } };

    SECTION("a run that doesn't match the session sends nothing")
    {
        lockstep_coordinator coordinator{ peers, nullptr, { .communication_timeout = 5s } };
        CHECK_FALSE(coordinator.load(scripted_run({ "host-b" }), t0));
        CHECK_FALSE(coordinator.load(scripted_run({}), t0));
        CHECK(the_world->loads == 0);
    }

    SECTION("layers go to the host, its reply comes as layers_answered, and a load in progress takes them")
    {
        lockstep_coordinator coordinator{ peers, nullptr, { .communication_timeout = 5s } };
        CHECK_FALSE(coordinator.set_layers(1, { "x" })); // no such host
        REQUIRE(coordinator.set_layers(0, { "planner/corridor" }));
        CHECK(the_host->last_layers == std::vector<std::string>{ "planner/corridor" });
        auto answered = first_of<layers_answered>(coordinator.update(t0));
        REQUIRE(answered);
        CHECK(answered->host == "host-a");
        CHECK(answered->ok);
        CHECK(answered->known == std::vector<std::string>{ "planner/corridor", "planner/candidates" });

        // Turned on while the World loads: the host's load sends them
        REQUIRE(coordinator.load(scripted_run({ "host-a" }), t0));
        REQUIRE(coordinator.set_layers(0, { "perception/clusters" }));
        CHECK(first_of<load_finished>(coordinator.update(t0)));
        REQUIRE(the_host->last_load);
        CHECK(the_host->last_load->enabled_layers == std::vector<std::string>{ "perception/clusters" });

        // A failed query
        the_host->layers_error = avis::error{ .message = "no queryable" };
        REQUIRE(coordinator.set_layers(0, {}));
        answered = first_of<layers_answered>(coordinator.update(t0));
        REQUIRE(answered);
        CHECK_FALSE(answered->ok);
        CHECK(answered->message == "no queryable");
    }

    SECTION("a load reply without a host's entry fails the load")
    {
        the_world->missing_host = "host-a";
        lockstep_coordinator coordinator{ peers, nullptr, { .communication_timeout = 5s } };
        REQUIRE(coordinator.load(scripted_run({ "host-a" }), t0));
        const auto loaded = first_of<load_finished>(coordinator.update(t0));
        REQUIRE(loaded);
        CHECK_FALSE(loaded->ok);
        CHECK(loaded->failure == lockstep_failure::protocol_error);
        CHECK_FALSE(the_host->last_load);
    }

    SECTION("loaded, the hosts get the World's entity and the run's timing")
    {
        lockstep_coordinator coordinator{ peers, nullptr, { .communication_timeout = 5s } };
        REQUIRE(coordinator.load(scripted_run({ "host-a" }), t0));
        auto loaded = first_of<load_finished>(coordinator.update(t0));
        REQUIRE(loaded);
        CHECK(loaded->ok);
        REQUIRE(the_host->last_load);
        CHECK(the_host->last_load->vehicle_entity == 42);
        CHECK(the_host->last_load->step_count == 10);
        CHECK(the_host->last_load->world_id == "world-0");

        SECTION("without a scene stream a step completes with its reply")
        {
            REQUIRE(coordinator.step(step_request(0), t0));
            const auto completed = first_of<step_completed>(coordinator.update(t0));
            REQUIRE(completed);
            CHECK(completed->result.step_index == 0);
        }

        SECTION("a reply for another step is a protocol error")
        {
            the_world->index_offset = 1;
            REQUIRE(coordinator.step(step_request(0), t0));
            const auto failed = first_of<step_failed>(coordinator.update(t0));
            REQUIRE(failed);
            CHECK(failed->failure == lockstep_failure::protocol_error);
            CHECK(failed->step == 0u);
        }

        SECTION("a query that fails is request_failed, and can be retried")
        {
            the_world->step_error =
                avis::network::make_error(avis::network::network_error_kind::no_reply, "no queryable");
            REQUIRE(coordinator.step(step_request(0), t0));
            const auto failed = first_of<step_failed>(coordinator.update(t0));
            REQUIRE(failed);
            CHECK(failed->failure == lockstep_failure::request_failed);
            the_world->step_error.reset();
            REQUIRE(coordinator.step(step_request(0), t0)); // the retry
            CHECK(first_of<step_completed>(coordinator.update(t0)));
            CHECK(the_world->steps == 2);
        }

        SECTION("a World lost while it unloads after a failed step is reported for that step")
        {
            the_world->step_error =
                avis::network::make_error(avis::network::network_error_kind::no_reply, "no queryable");
            the_world->unload_unanswered = true;
            REQUIRE(coordinator.step(step_request(3), t0));
            REQUIRE(first_of<step_failed>(coordinator.update(t0)));
            coordinator.unload(t0); // as the stepper does after a failure
            coordinator.report_world_liveliness(false);
            const auto lost = first_of<step_failed>(coordinator.update(t0));
            REQUIRE(lost);
            CHECK(lost->failure == lockstep_failure::world_lost);
            CHECK(lost->step == 3u);
            CHECK(lost->process == "world-0");
        }

        SECTION("a World lost while it unloads after a completed step isn't a failure")
        {
            the_world->unload_unanswered = true;
            REQUIRE(coordinator.step(step_request(0), t0));
            REQUIRE(first_of<step_completed>(coordinator.update(t0)));
            coordinator.unload(t0);
            coordinator.report_world_liveliness(false);
            CHECK_FALSE(first_of<step_failed>(coordinator.update(t0)));
        }

        SECTION("silence: due after the communication timeout")
        {
            the_world->silent = true;
            REQUIRE(coordinator.step(step_request(0), t0));
            CHECK(coordinator.update(t0 + 4s).empty());
            REQUIRE(coordinator.next_due());
            CHECK(*coordinator.next_due() <= t0 + 5s);
            const auto failed = first_of<step_failed>(coordinator.update(t0 + 5s));
            REQUIRE(failed);
            CHECK(failed->failure == lockstep_failure::world_silent);
            CHECK_FALSE(coordinator.next_due()); // failed: nothing to time any more
        }

        SECTION("the World's liveliness lost faults the run; back, it's stale until the next load")
        {
            coordinator.report_world_liveliness(false);
            const auto failed = first_of<step_failed>(coordinator.update(t0));
            REQUIRE(failed);
            CHECK(failed->failure == lockstep_failure::world_lost);
            CHECK_FALSE(failed->step);
            CHECK(coordinator.statuses(t0)[0].status == process_status::disconnected);
            CHECK_FALSE(coordinator.step(step_request(0), t0));
            coordinator.report_world_liveliness(true);
            CHECK(coordinator.update(t0).empty());
            CHECK(coordinator.statuses(t0)[0].status == process_status::stale);
            REQUIRE(coordinator.load(scripted_run({ "host-a" }), t0));
            CHECK(coordinator.statuses(t0)[0].status == process_status::loading);
        }
    }

    SECTION("a World in debug mode never times out")
    {
        peers.world_debug_mode = true;
        the_world->silent = true;
        lockstep_coordinator coordinator{ peers, nullptr, { .communication_timeout = 5s } };
        REQUIRE(coordinator.load(scripted_run({ "host-a" }), t0));
        REQUIRE(first_of<load_finished>(coordinator.update(t0)));
        REQUIRE(coordinator.step(step_request(0), t0));
        CHECK(coordinator.update(t0 + 10min).empty());
        CHECK_FALSE(coordinator.next_due());
        CHECK(coordinator.step_in_flight() == 0u);
    }
}
