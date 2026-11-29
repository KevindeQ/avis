// The host coordinator and its channels (docs/tasks/19-world.md §19.8, docs/design/02a-world-host-protocol.md §3,
// §3.5, 02 §7.2 rule 5, §8, §8.1): with two hosts replying in reverse order the results are combined in host-index
// order; a silent host gives host_unresponsive and a resume re-sends only its phase; heartbeats keep a long phase
// alive; a host in debug mode never times out. First on fake_host_channel and the inactivity rule on a clock the test
// sets, then over loopback with task 13.13's fake host and zenoh_host_channel, with short timeouts.

#include "application/work_queue.h"
#include "helpers/fake_host.h"
#include "helpers/fake_support.h"
#include "helpers/network_fixture.h"
#include "helpers/runtime_fixture.h"
#include "world/fake_host_channel.h"
#include "world/host_channel.h"
#include "world/host_coordinator.h"
#include "world/zenoh_host_channel.h"

#include "avis/network/key_expressions.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/host/discovery.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/network/protocol/world_host/world_services.h"
#include "avis/runtime.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;
using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;

namespace
{
    namespace protocol = network::protocol;
    namespace control = network::protocol::world;
    namespace wh = network::protocol::world_host;
    namespace keys = network::keys;
    using avis::tests::fake_host_channel;
    using avis::tests::fake_phase_script;

    constexpr std::int64_t step_ns = 100'000'000;

    wh::advance_request advance_request(const std::uint64_t step)
    {
        return { .step_index = step,
                 .simulation_time_ns = static_cast<std::int64_t>(step) * step_ns,
                 .delta_time_ns = step_ns };
    }

    phase_result run_phase(const std::function<void(phase_result_completion)>& start)
    {
        std::promise<phase_result> finished;
        auto future = finished.get_future();
        start([&finished](phase_result result) { finished.set_value(std::move(result)); });
        REQUIRE(future.wait_for(30s) == std::future_status::ready);
        return future.get();
    }

    phase_result advance(host_coordinator& coordinator, const std::uint64_t step)
    {
        return run_phase([&](phase_result_completion done)
                         { coordinator.advance(advance_request(step), std::move(done)); });
    }

    phase_result observe(host_coordinator& coordinator, const std::uint64_t step, const std::size_t hosts)
    {
        std::vector<wh::observe_request> requests;
        for (std::size_t i = 0; i < hosts; ++i)
        {
            requests.push_back(
                { .step_index = step,
                  .simulation_time_ns = static_cast<std::int64_t>(step) * step_ns,
                  .sensor_ranges = { { .sensor_id = static_cast<std::uint32_t>(i), .first = i, .end = i + 1 } } });
        }
        return run_phase([&](phase_result_completion done)
                         { coordinator.observe(std::move(requests), std::move(done)); });
    }

    phase_result resume(host_coordinator& coordinator)
    {
        return run_phase([&](phase_result_completion done) { coordinator.resume(std::move(done)); });
    }

    std::size_t count_calls(const fake_host_channel& channel, const bool retry)
    {
        std::size_t count = 0;
        for (const avis::tests::fake_channel_call& call : channel.calls())
        {
            count += call.retry == retry ? 1 : 0;
        }
        return count;
    }

    phase_outcome unresponsive()
    {
        return { .kind = phase_outcome_kind::unresponsive, .message = "silent for 5000 ms" };
    }
} // namespace

TEST_CASE("Replies are combined in host-index order, not arrival order", "[world][unit]")
{
    fake_host_channel a{ 0 };
    fake_host_channel b{ 1 };
    a.script(wh::host_phase::advance, 3, { .delay = 150ms });
    a.script(wh::host_phase::observe, 3, { .delay = 150ms });
    host_coordinator coordinator{ { { "host-a", &a }, { "host-b", &b } } };

    const phase_result advanced = advance(coordinator, 3);
    REQUIRE(advanced.status == control::step_status::ok);
    CHECK(advanced.phase == wh::host_phase::advance);
    CHECK(advanced.step == 3);
    // host-b answered first
    REQUIRE(a.calls().size() == 1);
    REQUIRE(b.calls().size() == 1);
    CHECK(b.calls()[0].completed < a.calls()[0].completed);
    const std::vector<wh::advance_reply> replies = advanced.advance_replies();
    REQUIRE(replies.size() == 2);
    CHECK(replies[0].vehicle_state.pose.position.x() == 0.0);
    CHECK(replies[1].vehicle_state.pose.position.x() == 1.0);
    CHECK(replies[0].vehicle_state.simulation_time_ns == 3 * step_ns);

    // observe: each host gets its own request, and the ranges come back in host-index order
    const phase_result observed = observe(coordinator, 3, 2);
    REQUIRE(observed.status == control::step_status::ok);
    const std::vector<wh::observe_reply> ranges = observed.observe_replies();
    REQUIRE(ranges.size() == 2);
    CHECK(ranges[0].stream_first == 0);
    CHECK(ranges[1].stream_first == 10);
    REQUIRE(b.observe_requests().size() == 1);
    CHECK(b.observe_requests()[0].sensor_ranges[0].sensor_id == 1);
    CHECK_FALSE(coordinator.pending().has_value());
    CHECK(coordinator.waiting_for().empty());
}

TEST_CASE("A silent host gives host_unresponsive, and a resume re-sends its phase only", "[world][unit]")
{
    fake_host_channel a{ 0 };
    fake_host_channel b{ 1 };
    fake_host_channel c{ 2 };
    b.script(wh::host_phase::observe, 5, { .outcome = unresponsive() });
    host_coordinator coordinator{ { { "host-a", &a }, { "host-b", &b }, { "host-c", &c } } };

    const phase_result silent = observe(coordinator, 5, 3);
    CHECK(silent.status == control::step_status::host_unresponsive);
    CHECK(silent.host_id == "host-b");
    CHECK(silent.message == "silent for 5000 ms");
    CHECK(silent.observe_replies().empty());
    REQUIRE(coordinator.pending().has_value());
    CHECK(coordinator.pending()->first == wh::host_phase::observe);
    CHECK(coordinator.pending()->second == 5);
    const std::vector<protocol::waiting_host> waiting = coordinator.waiting_for();
    REQUIRE(waiting.size() == 1);
    CHECK(waiting[0].host_id == "host-b");
    CHECK(waiting[0].phase == protocol::host_wait_phase::observe);

    const phase_result resumed = resume(coordinator);
    REQUIRE(resumed.status == control::step_status::ok);
    const std::vector<wh::observe_reply> ranges = resumed.observe_replies();
    REQUIRE(ranges.size() == 3);
    CHECK(ranges[1].stream_first == 10);
    // Only host-b was asked again; the others kept their results
    CHECK(count_calls(a, true) == 0);
    CHECK(count_calls(b, true) == 1);
    CHECK(count_calls(c, true) == 0);
    CHECK(a.calls().size() == 1);
    CHECK(c.calls().size() == 1);
    CHECK_FALSE(coordinator.pending().has_value());

    // Nothing to resume now
    const phase_result nothing = resume(coordinator);
    CHECK(nothing.status == control::step_status::world_fault);
}

TEST_CASE("The first host in host-index order that fails sets the status", "[world][unit]")
{
    fake_host_channel a{ 0 };
    fake_host_channel b{ 1 };
    host_coordinator coordinator{ { { "host-a", &a }, { "host-b", &b } } };

    SECTION("a fault before a silence")
    {
        a.script(
            wh::host_phase::advance,
            0,
            { .delay = 100ms,
              .outcome = phase_outcome{ .kind = phase_outcome_kind::replied,
                                        .reply = wh::advance_reply{ .step_index = 0,
                                                                    .status = wh::phase_status::host_fault,
                                                                    .fault_message = "planner crashed" } } });
        b.script(wh::host_phase::advance, 0, { .outcome = unresponsive() });
        const phase_result result = advance(coordinator, 0);
        CHECK(result.status == control::step_status::host_fault);
        CHECK(result.host_id == "host-a");
        CHECK(result.message == "planner crashed");
        CHECK(result.hosts[1].status == control::step_status::host_unresponsive);
        // host-b may still be resumed; host-a's fault stays
        const phase_result resumed = resume(coordinator);
        CHECK(resumed.status == control::step_status::host_fault);
        CHECK(resumed.host_id == "host-a");
        CHECK(count_calls(a, true) == 0);
    }
    SECTION("out_of_order, and a reply for another step")
    {
        a.script(
            wh::host_phase::advance,
            2,
            { .outcome = phase_outcome{
                  .kind = phase_outcome_kind::replied,
                  .reply = wh::advance_reply{ .step_index = 2, .status = wh::phase_status::out_of_order } } });
        b.script(
            wh::host_phase::advance,
            2,
            { .outcome = phase_outcome{ .kind = phase_outcome_kind::replied,
                                        .reply = wh::advance_reply{ .step_index = 1 } } });
        const phase_result result = advance(coordinator, 2);
        CHECK(result.status == control::step_status::host_fault);
        CHECK(result.message == "the host answered advance 2 with out_of_order");
        CHECK(result.hosts[1].status == control::step_status::host_fault);
        CHECK(result.hosts[1].message == "the host answered advance 2 for step 1");
    }
    SECTION("a lost host and a failed query")
    {
        a.script(wh::host_phase::advance, 0, { .outcome = phase_outcome{ .kind = phase_outcome_kind::lost } });
        b.script(
            wh::host_phase::advance,
            0,
            { .outcome = phase_outcome{ .kind = phase_outcome_kind::failed, .message = "no queryable" } });
        const phase_result result = advance(coordinator, 0);
        CHECK(result.status == control::step_status::host_lost);
        CHECK(result.host_id == "host-a");
        CHECK(result.hosts[1].status == control::step_status::host_fault);
        CHECK(result.hosts[1].message == "advance 0 failed: no queryable");
        CHECK_FALSE(coordinator.pending().has_value());
    }
}

TEST_CASE("Without hosts a phase completes at once", "[world][unit]")
{
    host_coordinator coordinator{ {} };
    const phase_result result = advance(coordinator, 0);
    CHECK(result.status == control::step_status::ok);
    CHECK(result.hosts.empty());
}

TEST_CASE("Inactivity, not a step timeout", "[world][unit]")
{
    using clock = host_activity::clock;
    const clock::time_point start{};

    SECTION("silence for the timeout times out")
    {
        host_activity activity{ 5s };
        CHECK_FALSE(activity.timed_out(start, start + 4999ms));
        CHECK(activity.timed_out(start, start + 5s));
        CHECK(activity.deadline(start) == start + 5s);
        CHECK_FALSE(activity.silence(start).has_value());
    }
    SECTION("heartbeats keep a 20 s phase alive")
    {
        host_activity activity{ 5s };
        for (auto now = start; now <= start + 20s; now += 500ms)
        {
            CHECK_FALSE(activity.timed_out(start, now));
            activity.touch(now);
        }
        CHECK(activity.silence(start + 20s + 100ms) == 100ms);
        CHECK(activity.timed_out(start, start + 25s));
        // A touch before the phase started doesn't extend it
        host_activity old{ 5s };
        old.touch(start - 3s);
        CHECK(old.timed_out(start, start + 5s));
    }
    SECTION("debug mode never times out")
    {
        host_activity activity{ 5s, true };
        CHECK_FALSE(activity.timed_out(start, start + 1h));
        CHECK_FALSE(activity.deadline(start).has_value());
    }
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture, "Timed work runs on an idle queue, an earlier one first", "[world][unit]")
{
    // The channels' inactivity checks are a work_queue's timed work: an idle queue must wake for it, and a later post
    // with an earlier time must run first
    auto queue = application::work_queue::start(avis::runtime::thread_pool(), "timers", "world");
    REQUIRE(queue.has_value());
    std::mutex mutex;
    std::vector<int> order;
    std::promise<void> both;
    const auto record = [&](const int which)
    {
        const std::scoped_lock lock{ mutex };
        order.push_back(which);
        if (order.size() == 2)
        {
            both.set_value();
        }
    };
    (*queue)->post_after(400ms, [&] { record(2); });
    std::this_thread::sleep_for(20ms); // the queue waits for the first
    (*queue)->post_after(50ms, [&] { record(1); });
    REQUIRE(both.get_future().wait_for(5s) == std::future_status::ready);
    CHECK(order == std::vector<int>{ 1, 2 });
}

// ---- Over loopback, with the fake host

namespace
{
    constexpr std::chrono::milliseconds short_timeout{ 400 };

    runtime_configuration loopback_runtime()
    {
        runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 2; // the channels' timer queue
        return configuration;
    }

    // The Workbench's and the World's sides of a session with fake hosts, the World's only as far as their load needs
    class lockstep_fixture : public avis::tests::network_fixture
    {
    protected:
        lockstep_fixture() : network_fixture{ loopback_runtime() }
        {
            open_sessions(1, 2);
            auto timers = application::work_queue::start(avis::runtime::thread_pool(), "host timers", "world");
            REQUIRE(timers.has_value());
            timers_ = std::move(*timers);
            session_id_ = keys::generate_session_id();
            presence_.emplace(
                avis::tests::make_liveliness(
                    workbench(), avis::tests::checked_key(keys::workbench_liveliness(session_id_))));
            world_presence_.emplace(
                avis::tests::make_liveliness(world(), avis::tests::checked_key(keys::world_liveliness("world-0"))));
            const auto rpc = [&](const keys::world_method method)
            { return avis::tests::checked_key(keys::session_world_rpc(session_id_, "world-0", method)); };
            queryables_.push_back(declare(
                rpc(keys::world_method::register_vehicle),
                [](network::incoming_query& query)
                { avis::tests::reply_with(query, wh::register_vehicle_reply{ .vehicle_entity = 1 }); }));
            queryables_.push_back(declare(
                rpc(keys::world_method::subscribe),
                [](network::incoming_query& query) { avis::tests::reply_with(query, wh::subscribe_reply{}); }));
            queryables_.push_back(declare(
                rpc(keys::world_method::world_info),
                [](network::incoming_query& query) { avis::tests::reply_with(query, wh::world_info_reply{}); }));
        }

        ~lockstep_fixture()
        {
            channels_.clear();
            if (timers_)
            {
                timers_->stop();
            }
        }

        avis::tests::fake_host_options host_options(const std::string& process_id, const bool debug_mode = false)
        {
            avis::tests::fake_host_options options;
            options.host_id = process_id;
            options.heartbeat_interval = 100ms;
            options.debug_mode.enabled = debug_mode;
            return options;
        }

        // Connects and loads the hosts as host-a, host-b, …, each with its index as the initial x, then makes their
        // channels and the coordinator
        void bind(std::vector<avis::tests::fake_host*> hosts, std::vector<bool> debug_modes = {})
        {
            debug_modes.resize(hosts.size(), false);
            settle();
            std::vector<coordinated_host> coordinated;
            for (std::size_t index = 0; index < hosts.size(); ++index)
            {
                const std::string as_host_id = std::string{ "host-" } + static_cast<char>('a' + index);
                const std::string process_id = "dh-" + std::to_string(index);
                const auto connected = avis::tests::call<protocol::host::connect_reply>(
                    workbench(),
                    avis::tests::checked_key(keys::host_rpc(process_id, keys::discovery_method::connect)),
                    protocol::host::connect_request{
                        .protocol_major = 1, .session_id = session_id_, .as_host_id = as_host_id },
                    10s);
                REQUIRE(connected.status == protocol::connect_status::ok);
                protocol::vehicle_state initial;
                initial.pose.position.x() = static_cast<double>(index);
                const auto loaded = avis::tests::call<protocol::host::load_reply>(
                    workbench(),
                    avis::tests::checked_key(keys::session_host_rpc(session_id_, as_host_id, keys::host_method::load)),
                    protocol::host::load_request{ .host_setup = "host: {}",
                                                  .contact_mesh = { 1, 2, 3 },
                                                  .world_id = "world-0",
                                                  .host_index = static_cast<std::uint8_t>(index),
                                                  .timestep_ns = step_ns,
                                                  .step_count = 100,
                                                  .vehicle_entity = 1 + index,
                                                  .initial_state = initial },
                    30s);
                REQUIRE(loaded.status == protocol::host::load_status::ok);
                avis::tests::wait_until_declarations_arrive(host(index), world());

                auto channel = zenoh_host_channel::create(
                    world(),
                    *timers_,
                    { .session_id = session_id_,
                      .host_id = as_host_id,
                      .debug_mode = debug_modes[index],
                      .host_communication_timeout = short_timeout });
                REQUIRE(channel.has_value());
                coordinated.push_back({ as_host_id, channel->get() });
                channels_.push_back(std::move(*channel));
            }
            coordinator_.emplace(std::move(coordinated));
        }

        network::queryable declare(const std::string& key, std::function<void(network::incoming_query&)> answer)
        {
            auto declared = world().declare_queryable(
                key, [answer = std::move(answer)](network::incoming_query query) { answer(query); });
            REQUIRE(declared.has_value());
            return std::move(*declared);
        }

        std::unique_ptr<application::work_queue> timers_;
        std::string session_id_;
        std::optional<network::liveliness_token> presence_;
        std::optional<network::liveliness_token> world_presence_;
        std::vector<network::queryable> queryables_;
        std::vector<std::unique_ptr<zenoh_host_channel>> channels_;
        std::optional<host_coordinator> coordinator_;
    };
} // namespace

TEST_CASE_METHOD(lockstep_fixture, "Over loopback, replies are combined in host-index order", "[world]")
{
    avis::tests::fake_host a{ host(0), host_options("dh-0") };
    avis::tests::fake_host b{ host(1), host_options("dh-1") };
    a.script_step(0, { .advance = { .delay = 300ms } });
    bind({ &a, &b });

    const phase_result advanced = advance(*coordinator_, 0);
    INFO(advanced.message);
    REQUIRE(advanced.status == control::step_status::ok);
    const std::vector<wh::advance_reply> replies = advanced.advance_replies();
    REQUIRE(replies.size() == 2);
    CHECK(replies[0].vehicle_state.pose.position.x() == 0.0); // host-a's initial state, though it answered last
    CHECK(replies[1].vehicle_state.pose.position.x() == 1.0);

    const phase_result observed = observe(*coordinator_, 0, 0);
    INFO(observed.message);
    CHECK(observed.status == control::step_status::ok);
    CHECK(observed.observe_replies().size() == 2);
}

TEST_CASE_METHOD(
    lockstep_fixture, "Over loopback, a silent host is unresponsive and a resume re-sends to it only", "[world]")
{
    avis::tests::fake_host a{ host(0), host_options("dh-0") };
    avis::tests::fake_host b{ host(1), host_options("dh-1") };
    b.script_step(0, { .advance = { .delay = 1500ms, .heartbeats = false } });
    bind({ &a, &b });

    const auto started = std::chrono::steady_clock::now();
    const phase_result silent = advance(*coordinator_, 0);
    CHECK(silent.status == control::step_status::host_unresponsive);
    CHECK(silent.host_id == "host-b");
    CHECK_THAT(silent.message, ContainsSubstring("host-b silent for"));
    CHECK(std::chrono::steady_clock::now() - started < 1400ms); // well before the host answers
    REQUIRE(coordinator_->waiting_for().size() == 1);
    CHECK(coordinator_->waiting_for()[0].host_id == "host-b");

    // Still silent: the re-sent phase times out again
    const phase_result again = resume(*coordinator_);
    CHECK(again.status == control::step_status::host_unresponsive);
    CHECK(again.host_id == "host-b");

    // Once the host has answered, the late reply completes the phase
    std::this_thread::sleep_until(started + 1800ms);
    const phase_result resumed = resume(*coordinator_);
    INFO(resumed.message);
    REQUIRE(resumed.status == control::step_status::ok);
    CHECK(resumed.advance_replies()[1].vehicle_state.pose.position.x() == 1.0);
    // Each model ran once: host-a wasn't asked again, host-b answered the repeat from its phase in progress or cache
    CHECK(a.executions(0, wh::host_phase::advance) == 1);
    CHECK(b.executions(0, wh::host_phase::advance) == 1);
}

TEST_CASE_METHOD(lockstep_fixture, "Over loopback, heartbeats keep a long phase alive", "[world]")
{
    avis::tests::fake_host a{ host(0), host_options("dh-0") };
    avis::tests::fake_host b{ host(1), host_options("dh-1") };
    // Five times the timeout, with a heartbeat every 100 ms
    b.script_step(0, { .advance = { .delay = 2000ms, .heartbeats = true } });
    bind({ &a, &b });

    const phase_result advanced = advance(*coordinator_, 0);
    INFO(advanced.message);
    CHECK(advanced.status == control::step_status::ok);
    CHECK(channels_[1]->status().last_status.has_value());
}

TEST_CASE_METHOD(lockstep_fixture, "Over loopback, a host in debug mode never times out", "[world]")
{
    avis::tests::fake_host a{ host(0), host_options("dh-0") };
    avis::tests::fake_host b{ host(1), host_options("dh-1", true) };
    // Silent, as at a breakpoint, for almost four timeouts
    b.script_step(0, { .advance = { .delay = 1500ms, .heartbeats = false } });
    bind({ &a, &b }, { false, true });

    const phase_result advanced = advance(*coordinator_, 0);
    INFO(advanced.message);
    CHECK(advanced.status == control::step_status::ok);
    CHECK(channels_[1]->status().debug_mode);
    CHECK(b.executions(0, wh::host_phase::advance) == 1);
}
