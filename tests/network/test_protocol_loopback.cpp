// Loopback tests of the protocol mechanics (docs/tasks/13-network.md §13.13): a Workbench stand-in drives the fake
// World and fake hosts over loopback sessions. No application logic: binding, the World's and the hosts' state tables,
// the two-phase step, stream ranges, retries, heartbeats, shared memory and unbinding.

#include "helpers/fake_host.h"
#include "helpers/fake_support.h"
#include "helpers/fake_world.h"
#include "helpers/network_fixture.h"
#include "helpers/temporary_directory.h"

#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/connection.h"
#include "avis/network/protocol/diagnostics.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/host/discovery.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world/asset.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world/discovery.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"
#include "avis/network/session_state.h"
#include "avis/network/shared_memory.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <format>
#include <future>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace keys = avis::network::keys;
namespace protocol = avis::network::protocol;
namespace world = avis::network::protocol::world;
namespace host = avis::network::protocol::host;
namespace wh = avis::network::protocol::world_host;

using avis::network::message_buffer;
using avis::tests::call;
using avis::tests::checked_key;
using avis::tests::encode_frame;
using avis::tests::fake_host;
using avis::tests::fake_host_options;
using avis::tests::fake_world;
using avis::tests::fake_world_options;
using avis::tests::wait_for;
using namespace std::chrono_literals;

namespace
{
    constexpr std::int64_t timestep_ns = 100'000'000;

    std::vector<std::string> split(const std::string_view key)
    {
        std::vector<std::string> parts;
        for (const auto part : std::views::split(key, '/'))
        {
            parts.emplace_back(part.begin(), part.end());
        }
        return parts;
    }

    // Everything the Workbench receives on a session's streams, by source: the World ("") and each host for the scene
    // streams (the World's objects records count as World stream), and each sensor key for samples
    class stream_recorder
    {
    public:
        stream_recorder(avis::network::session& session, const std::string& session_id, const std::string& world_id)
        {
            const std::string prefix = "avis/" + session_id;
            for (const std::string& pattern : { prefix + "/world/" + world_id + "/scene/*",
                                                prefix + "/world/" + world_id + "/objects/*",
                                                prefix + "/host/*/scene/*",
                                                prefix + "/world/" + world_id + "/sensor/*/*" })
            {
                subscribers_.push_back(
                    avis::tests::make_subscriber(
                        session, pattern, [this](const avis::network::message_view sample) { record(sample); }));
            }
        }

        // How often each sequence of a source arrived
        std::multiset<std::uint64_t> stream(const std::string& source) const
        {
            const std::scoped_lock lock{ mutex_ };
            const auto found = streams_.find(source);
            return found == streams_.end() ? std::multiset<std::uint64_t>{} : found->second;
        }

        std::multiset<std::uint64_t> samples(const std::string& host_id, const std::uint32_t sensor_id) const
        {
            const std::scoped_lock lock{ mutex_ };
            const auto found = samples_.find({ host_id, sensor_id });
            return found == samples_.end() ? std::multiset<std::uint64_t>{} : found->second;
        }

        // Whether every sequence of [first, end) of the source arrived at least `times` times
        bool has_stream(
            const std::string& source,
            const std::uint64_t first,
            const std::uint64_t end,
            const std::size_t times = 1) const
        {
            const auto received = stream(source);
            for (std::uint64_t sequence = first; sequence < end; ++sequence)
            {
                if (received.count(sequence) < times)
                {
                    return false;
                }
            }
            return true;
        }

        bool has_samples(
            const std::string& host_id,
            const std::uint32_t sensor_id,
            const std::uint64_t first,
            const std::uint64_t end,
            const std::size_t times = 1) const
        {
            const auto received = samples(host_id, sensor_id);
            for (std::uint64_t sequence = first; sequence < end; ++sequence)
            {
                if (received.count(sequence) < times)
                {
                    return false;
                }
            }
            return true;
        }

        // Every range of a step_result arrived `times` times
        bool has_step(const world::step_result& result, const std::size_t times = 1) const
        {
            for (const world::source_range& range : result.sources)
            {
                if (!has_stream(range.source, range.stream_first, range.stream_end, times))
                {
                    return false;
                }
            }
            for (const world::sensor_range& range : result.sensor_ranges)
            {
                if (!has_samples(range.host_id, range.sensor_id, range.first, range.end, times))
                {
                    return false;
                }
            }
            return true;
        }

    private:
        void record(const avis::network::message_view sample)
        {
            const auto header = avis::network::decode_header(sample.payload());
            if (!header)
            {
                return;
            }
            const auto parts = split(sample.key());
            const std::scoped_lock lock{ mutex_ };
            if (parts.size() == 7 && parts[4] == "sensor")
            {
                samples_[{ parts[5], static_cast<std::uint32_t>(std::stoul(parts[6])) }].insert(header->sequence);
            }
            else if (parts.size() == 6 && parts[2] == "world")
            {
                streams_[""].insert(header->sequence);
            }
            else if (parts.size() == 6 && parts[2] == "host")
            {
                streams_[parts[3]].insert(header->sequence);
            }
        }

        mutable std::mutex mutex_;
        std::map<std::string, std::multiset<std::uint64_t>> streams_;
        std::map<std::pair<std::string, std::uint32_t>, std::multiset<std::uint64_t>> samples_;
        std::vector<avis::network::subscriber> subscribers_;
    };

    // The Workbench's side: the session id, its liveliness, and the queries a coordinator sends
    class workbench_probe
    {
    public:
        explicit workbench_probe(avis::network::session& session, const bool declare_presence = true) :
            session_{ session },
            session_id_{ keys::generate_session_id() }
        {
            if (declare_presence)
            {
                presence_.emplace(
                    avis::tests::make_liveliness(session, checked_key(keys::workbench_liveliness(session_id_))));
            }
        }

        const std::string& session_id() const
        {
            return session_id_;
        }

        world::describe_reply describe_world(const std::string& world_id)
        {
            return call<world::describe_reply>(
                session_,
                checked_key(keys::world_rpc(world_id, keys::discovery_method::describe)),
                world::describe_request{ 1, 0 },
                10s);
        }

        host::describe_reply describe_host(const std::string& host_id)
        {
            return call<host::describe_reply>(
                session_,
                checked_key(keys::host_rpc(host_id, keys::discovery_method::describe)),
                host::describe_request{ 1, 0 },
                10s);
        }

        world::connect_reply connect_world(const std::string& world_id, const std::string& session_id = {})
        {
            return call<world::connect_reply>(
                session_,
                checked_key(keys::world_rpc(world_id, keys::discovery_method::connect)),
                world::connect_request{ .protocol_major = 1,
                                        .session_id = session_id.empty() ? session_id_ : session_id },
                10s);
        }

        host::connect_reply
            connect_host(const std::string& host_id, const std::string& as_host_id, const std::string& session_id = {})
        {
            return call<host::connect_reply>(
                session_,
                checked_key(keys::host_rpc(host_id, keys::discovery_method::connect)),
                host::connect_request{ .protocol_major = 1,
                                       .session_id = session_id.empty() ? session_id_ : session_id,
                                       .as_host_id = as_host_id },
                10s);
        }

        world::disconnect_reply disconnect_world(const std::string& world_id)
        {
            return call<world::disconnect_reply>(
                session_,
                checked_key(keys::session_world_rpc(session_id_, world_id, keys::world_method::disconnect)),
                world::disconnect_request{},
                10s);
        }

        host::disconnect_reply disconnect_host(const std::string& as_host_id)
        {
            return call<host::disconnect_reply>(
                session_,
                checked_key(keys::session_host_rpc(session_id_, as_host_id, keys::host_method::disconnect)),
                host::disconnect_request{},
                10s);
        }

        world::load_reply load_world(const std::string& world_id, const std::vector<std::string>& host_ids)
        {
            world::load_request request{ .scenario_name = "loopback",
                                         .world_setup = "world: {}",
                                         .timestep_ns = timestep_ns };
            for (std::size_t index = 0; index < host_ids.size(); ++index)
            {
                request.hosts.push_back(
                    { .host_id = host_ids[index],
                      .host_index = static_cast<std::uint8_t>(index),
                      .spawn = "spawn",
                      .visibility_group = "shared" });
            }
            return call<world::load_reply>(
                session_,
                checked_key(keys::session_world_rpc(session_id_, world_id, keys::world_method::load)),
                request,
                30s);
        }

        host::load_reply load_host(
            const std::string& as_host_id,
            const std::string& world_id,
            const world::load_reply& world_reply,
            const std::size_t index)
        {
            const host::load_request request{ .host_setup = "host: {}",
                                              .contact_mesh = { 1, 2, 3 },
                                              .world_id = world_id,
                                              .host_index = static_cast<std::uint8_t>(index),
                                              .timestep_ns = timestep_ns,
                                              .step_count = world_reply.step_count,
                                              .run_frame = world_reply.run_frame,
                                              .vehicle_entity = world_reply.hosts.at(index).vehicle_entity,
                                              .initial_state = world_reply.hosts.at(index).initial_state };
            return call<host::load_reply>(
                session_,
                checked_key(keys::session_host_rpc(session_id_, as_host_id, keys::host_method::load)),
                request,
                30s);
        }

        std::string step_key(const std::string& world_id) const
        {
            return checked_key(keys::session_world_rpc(session_id_, world_id, keys::world_method::step));
        }

        static world::step_request step_request(const std::uint64_t step)
        {
            return { .step_index = step,
                     .simulation_time_ns = static_cast<std::int64_t>(step) * timestep_ns,
                     .delta_time_ns = timestep_ns };
        }

        world::step_result
            step(const std::string& world_id, const std::uint64_t step, const std::chrono::milliseconds timeout = 20s)
        {
            return call<world::step_result>(session_, step_key(world_id), step_request(step), timeout, step);
        }

        // A step query that runs in the background
        std::shared_ptr<avis::tests::pending_reply> start_step(const std::string& world_id, const std::uint64_t step)
        {
            return avis::tests::pending_reply::start(
                session_, step_key(world_id), encode_frame(step, step_request(step)), 20s);
        }

        void close_presence()
        {
            presence_.reset();
        }

    private:
        avis::network::session& session_;
        std::string session_id_;
        std::optional<avis::network::liveliness_token> presence_;
    };

    world::step_result decode_step(avis::tests::pending_reply& pending)
    {
        REQUIRE(pending.wait_for(30s));
        auto reply = pending.take();
        REQUIRE(reply);
        auto decoded = avis::tests::decode_frame<world::step_result>(reply->span());
        REQUIRE(decoded);
        return std::move(*decoded);
    }

    std::vector<std::byte> bytes_of(const world::step_result& result)
    {
        const message_buffer frame = encode_frame(result.step_index, result);
        return { frame.span().begin(), frame.span().end() };
    }

    wh::sensor_subscription lidar_subscription()
    {
        return { .name = "lidar",
                 .kind = wh::sensor_kind::lidar,
                 .model = "ideal_lidar",
                 .kind_parameters = wh::lidar_kind_parameters{} };
    }

    wh::lidar_points lidar_sample(const std::uint64_t step, const std::uint32_t points = 16)
    {
        wh::lidar_points sample;
        sample.encoding = wh::lidar_encoding::float32;
        sample.point_count = points;
        sample.channels = wh::lidar_channels::intensity;
        for (std::uint32_t index = 0; index < points; ++index)
        {
            sample.positions.emplace_back(static_cast<float>(index), static_cast<float>(step), 1.5f);
            sample.intensity.push_back(static_cast<std::uint8_t>(index * 7 + step));
        }
        return sample;
    }

    // Each step: two World messages on two topics, one lidar sample per host, two host messages on two topics
    avis::tests::world_step_script world_script(const std::uint64_t step, const std::vector<std::string>& hosts)
    {
        avis::tests::world_step_script script;
        script.messages.push_back(
            avis::tests::make_stream_message(
                keys::world_scene_channel::transform, protocol::transform_update{ .step_index = step }));
        script.messages.push_back(
            avis::tests::make_stream_message(
                keys::world_scene_channel::properties, protocol::entity_properties{ .step_index = step }));
        for (const std::string& host_id : hosts)
        {
            script.samples.push_back({ .host_id = host_id, .sensor_id = 0, .points = lidar_sample(step) });
        }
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

    fake_host_options lidar_host(const std::string& process_id)
    {
        fake_host_options options;
        options.host_id = process_id;
        options.sensors = { lidar_subscription() };
        return options;
    }

    // Connects the World and the hosts (as host-a, host-b, …), loads the World, then the hosts in parallel
    world::load_reply bind_and_load(
        workbench_probe& probe,
        const std::string& world_id,
        const std::vector<std::pair<std::string, std::string>>& hosts)
    {
        REQUIRE(probe.connect_world(world_id).status == protocol::connect_status::ok);
        std::vector<std::string> session_ids;
        for (const auto& [process_id, as_host_id] : hosts)
        {
            REQUIRE(probe.connect_host(process_id, as_host_id).status == protocol::connect_status::ok);
            session_ids.push_back(as_host_id);
        }
        const world::load_reply reply = probe.load_world(world_id, session_ids);
        REQUIRE(reply.status == world::load_status::ok);

        std::vector<std::future<host::load_reply>> loads;
        for (std::size_t index = 0; index < session_ids.size(); ++index)
        {
            loads.push_back(
                std::async(
                    std::launch::async,
                    [&, index] { return probe.load_host(session_ids[index], world_id, reply, index); }));
        }
        for (auto& load : loads)
        {
            const host::load_reply host_reply = load.get();
            REQUIRE(host_reply.status == host::load_status::ok);
        }
        return reply;
    }
} // namespace

TEST_CASE_METHOD(avis::tests::network_fixture, "describe, connect, busy from a second session, disconnect", "[network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), fake_world_options{} };
    fake_host the_host{ host(), lidar_host("dh-1") };
    settle();
    workbench_probe probe{ workbench() };
    const std::string other_session = keys::generate_session_id();

    SECTION("a World")
    {
        const world::describe_reply described = probe.describe_world("world-0");
        CHECK(described.world_id == "world-0");
        CHECK(described.binding.state == protocol::binding_state::unbound);

        const world::connect_reply connected = probe.connect_world("world-0");
        CHECK(connected.status == protocol::connect_status::ok);
        CHECK(connected.id == "world-0");
        CHECK(the_world.bound_session() == probe.session_id());
        CHECK(the_world.state() == protocol::world_state::connected);
        CHECK(probe.describe_world("world-0").binding.session_id == probe.session_id());

        CHECK(probe.connect_world("world-0", other_session).status == protocol::connect_status::busy);
        CHECK(probe.connect_world("world-0").status == protocol::connect_status::ok); // its own session again

        CHECK(probe.disconnect_world("world-0").status == protocol::reply_status::ok);
        CHECK(the_world.state() == protocol::world_state::unbound);
        CHECK(probe.connect_world("world-0", other_session).status == protocol::connect_status::ok);
        CHECK(the_world.bound_session() == other_session);
    }

    SECTION("a host connected as_host_id keeps its own id for discovery and uses the scenario's in the session (A-96)")
    {
        std::mutex mutex;
        std::vector<std::string> present;
        const auto watch = avis::tests::make_liveliness_watch(
            workbench(),
            checked_key(keys::all_session_host_liveliness(probe.session_id())),
            [&](const std::string_view key, const avis::network::liveliness_event event)
            {
                if (event == avis::network::liveliness_event::appeared)
                {
                    const std::scoped_lock lock{ mutex };
                    present.emplace_back(key);
                }
            });

        const host::connect_reply connected = probe.connect_host("dh-1", "host-a");
        CHECK(connected.status == protocol::connect_status::ok);
        CHECK(connected.id == "host-a");
        CHECK(the_host.session_host_id() == "host-a");

        const std::string expected = checked_key(keys::session_host_liveliness(probe.session_id(), "host-a"));
        CHECK(wait_for(
            [&]
            {
                const std::scoped_lock lock{ mutex };
                return std::ranges::find(present, expected) != present.end();
            }));

        // Discovery stays on the process's own id
        const host::describe_reply described = probe.describe_host("dh-1");
        CHECK(described.host_id == "dh-1");
        CHECK(described.binding.session_id == probe.session_id());

        // Session keys are under host-a, not dh-1
        const host::layers_reply layers = call<host::layers_reply>(
            workbench(),
            checked_key(keys::session_host_rpc(probe.session_id(), "host-a", keys::host_method::layers)),
            host::layers_request{ .enabled_layers = { "path" } },
            10s);
        CHECK(layers.known_layers == std::vector<std::string>{ "path" });
        CHECK_THROWS_AS(
            call<host::layers_reply>(
                workbench(),
                checked_key(keys::session_host_rpc(probe.session_id(), "dh-1", keys::host_method::layers)),
                host::layers_request{},
                2s),
            avis::tests::fake_error);

        CHECK(probe.connect_host("dh-1", "host-a", other_session).status == protocol::connect_status::busy);
        CHECK(probe.connect_host("dh-1", "host-b").status == protocol::connect_status::busy); // the slot is fixed

        CHECK(probe.disconnect_host("host-a").status == protocol::reply_status::ok);
        CHECK(the_host.state() == wh::host_state::unbound);
        CHECK(probe.describe_host("dh-1").binding.state == protocol::binding_state::unbound);
    }
}

TEST_CASE_METHOD(
    avis::tests::network_fixture, "two fake Worlds with the same world_id are both seen by describe", "[network]")
{
    open_sessions(2, 0);
    fake_world first{ world(0), fake_world_options{} };
    fake_world second{ world(1), fake_world_options{} };
    settle();

    // session::query takes the first reply (13.4's open point), so the Workbench stand-in collects every reply with
    // its replier's Zenoh id through Zenoh itself, as task 12's discovery will
    const auto& state = avis::network::detail::session_access::state(workbench());
    std::mutex mutex;
    std::condition_variable finished;
    bool dropped = false;
    std::vector<std::pair<std::string, world::describe_reply>> replies;

    zenoh::Session::GetOptions options = zenoh::Session::GetOptions::create_default();
    options.payload = zenoh::Bytes{ [&]
                                    {
                                        const message_buffer frame = encode_frame(0, world::describe_request{ 1, 0 });
                                        std::vector<std::uint8_t> bytes(frame.size());
                                        std::memcpy(bytes.data(), frame.data(), frame.size());
                                        return bytes;
                                    }() };
    options.consolidation = zenoh::QueryConsolidation{ zenoh::ConsolidationMode::Z_CONSOLIDATION_MODE_NONE };
    options.timeout_ms = 5000;
    state->session.get(
        zenoh::KeyExpr{ keys::all_world_describe() },
        "",
        [&](const zenoh::Reply& reply)
        {
            if (!reply.is_ok())
            {
                return;
            }
            const std::vector<std::uint8_t> bytes = reply.get_ok().get_payload().as_vector();
            auto decoded = avis::tests::decode_frame<world::describe_reply>(std::as_bytes(std::span{ bytes }));
            const auto replier = reply.get_replier_id();
            if (decoded && replier)
            {
                const std::scoped_lock lock{ mutex };
                replies.emplace_back(replier->id().to_string(), std::move(*decoded));
            }
        },
        [&]
        {
            const std::scoped_lock lock{ mutex };
            dropped = true;
            finished.notify_all();
        },
        std::move(options));

    std::unique_lock lock{ mutex };
    REQUIRE(finished.wait_for(lock, 10s, [&] { return dropped; }));
    REQUIRE(replies.size() == 2);
    CHECK(replies[0].second.world_id == "world-0");
    CHECK(replies[1].second.world_id == "world-0");
    CHECK(replies[0].first != replies[1].first);
    const std::set<std::string> repliers{ replies[0].first, replies[1].first };
    CHECK(repliers == std::set<std::string>{ world(0).zenoh_id(), world(1).zenoh_id() });
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "a World load, two hosts registering and 10 steps: every range matches the sequences received",
    "[network]")
{
    open_sessions(1, 2);
    fake_world the_world{ world(), fake_world_options{ .step_count = 10 } };
    fake_host host_a{ host(0), lidar_host("dh-a") };
    fake_host host_b{ host(1), lidar_host("dh-b") };
    const std::vector<std::string> host_ids{ "host-a", "host-b" };
    the_world.set_default_script([&](const std::uint64_t step) { return world_script(step, host_ids); });
    for (std::uint64_t step = 0; step < 10; ++step)
    {
        host_a.script_step(step, host_script(step));
        host_b.script_step(step, host_script(step));
    }
    auto with_requests = host_script(2);
    with_requests.advance.ground_requests = 1;
    with_requests.observe.ideal_objects_requests = 1;
    host_a.script_step(2, with_requests);

    settle();
    workbench_probe probe{ workbench() };
    const stream_recorder recorder{ workbench(), probe.session_id(), "world-0" };

    REQUIRE(probe.connect_world("world-0").status == protocol::connect_status::ok);
    REQUIRE(probe.connect_host("dh-a", "host-a").status == protocol::connect_status::ok);
    REQUIRE(probe.connect_host("dh-b", "host-b").status == protocol::connect_status::ok);
    const world::load_reply loaded = probe.load_world("world-0", host_ids);
    REQUIRE(loaded.status == world::load_status::ok);
    CHECK(loaded.step_count == 10);
    CHECK(the_world.state() == protocol::world_state::waiting_for_hosts);
    CHECK(probe.step("world-0", 0).status == world::step_status::not_ready);

    auto load_a = std::async(std::launch::async, [&] { return probe.load_host("host-a", "world-0", loaded, 0); });
    auto load_b = std::async(std::launch::async, [&] { return probe.load_host("host-b", "world-0", loaded, 1); });
    const host::load_reply loaded_a = load_a.get();
    const host::load_reply loaded_b = load_b.get();
    REQUIRE(loaded_a.status == host::load_status::ok);
    REQUIRE(loaded_b.status == host::load_status::ok);
    REQUIRE(loaded_a.sensors.size() == 1);
    CHECK(loaded_a.sensors[0].key == the_world.sensor_keys("host-a").at(0));
    CHECK(the_world.state() == protocol::world_state::ready);

    std::map<std::string, std::uint64_t> previous_end{ { "", 0 }, { "host-a", 0 }, { "host-b", 0 } };
    for (std::uint64_t step = 0; step < 10; ++step)
    {
        const world::step_result result = probe.step("world-0", step);
        INFO("step " << step);
        CHECK(result.step_index == step);
        CHECK(result.status == (step == 9 ? world::step_status::end_of_data : world::step_status::ok));
        REQUIRE(result.sources.size() == 3);
        CHECK(result.sources[0].source == "");
        CHECK(result.sources[1].source == "host-a");
        CHECK(result.sources[2].source == "host-b");
        for (const world::source_range& range : result.sources)
        {
            CHECK(range.stream_first == previous_end[range.source]); // contiguous across steps
            previous_end[range.source] = range.stream_end;
        }
        // Two World messages, and the ideal_objects record of host-a's request at step 2
        CHECK(result.sources[0].stream_end - result.sources[0].stream_first == (step == 2 ? 3u : 2u));
        CHECK(result.sources[1].stream_end - result.sources[1].stream_first == 2);
        REQUIRE(result.sensor_ranges.size() == 2);
        for (const world::sensor_range& range : result.sensor_ranges)
        {
            CHECK(range.first == step);
            CHECK(range.end == step + 1);
        }
        REQUIRE(result.timings.size() == 3);
        CHECK(wait_for([&] { return recorder.has_step(result); }));
        CHECK(the_world.executions(step) == 1);
    }
    CHECK(the_world.state() == protocol::world_state::ended);
    CHECK(probe.step("world-0", 10).status == world::step_status::end_of_data);
    CHECK(probe.step("world-0", 4).status == world::step_status::out_of_order);

    // Across topics, each source's sequences are exactly 0 … end − 1, once each
    for (const auto& [source, end] : previous_end)
    {
        const auto received = recorder.stream(source);
        CHECK(received.size() == end);
        CHECK(std::set<std::uint64_t>(received.begin(), received.end()).size() == end);
    }

    // host-a's World requests at step 2 carry consecutive request indices across the two phases
    const auto requests = host_a.requests();
    REQUIRE(requests.size() == 2);
    CHECK(requests[0].step == 2);
    CHECK(requests[0].request_index == 0);
    CHECK(requests[0].ground);
    CHECK(requests[0].status == wh::request_status::ok);
    CHECK(requests[1].request_index == 1);
    CHECK_FALSE(requests[1].ground);
    CHECK(requests[1].status == wh::request_status::ok);
    std::vector<avis::tests::world_request_record> received_requests;
    std::ranges::copy_if(
        the_world.requests(),
        std::back_inserter(received_requests),
        [](const avis::tests::world_request_record& record)
        { return record.method != keys::world_method::world_info; });
    REQUIRE(received_requests.size() == 2);
    CHECK(received_requests[0].prefix == wh::request_prefix{ "host-a", 2, 0 });
    CHECK(received_requests[1].prefix == wh::request_prefix{ "host-a", 2, 1 });

    // The hosts got every sample of their sensor, and each decodes
    const auto samples = host_b.samples(0);
    REQUIRE(samples.size() == 10);
    const auto decoded = avis::tests::decode_frame<wh::lidar_points>(samples.at(3).span());
    REQUIRE(decoded);
    CHECK(decoded->header.step_index == 3);
    CHECK(decoded->positions == lidar_sample(3).positions);
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "retries: the previous step re-publishes, the step in progress runs once, a skipped index is out_of_order",
    "[network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), fake_world_options{ .step_count = 10 } };
    fake_host host_a{ host(), lidar_host("dh-a") };
    the_world.set_default_script([&](const std::uint64_t step) { return world_script(step, { "host-a" }); });
    for (std::uint64_t step = 0; step < 10; ++step)
    {
        host_a.script_step(step, host_script(step));
    }
    auto slow = world_script(2, { "host-a" });
    slow.compute_delay = 1500ms;
    the_world.script_step(2, slow);

    settle();
    workbench_probe probe{ workbench() };
    const stream_recorder recorder{ workbench(), probe.session_id(), "world-0" };
    bind_and_load(probe, "world-0", { { "dh-a", "host-a" } });

    const world::step_result step_0 = probe.step("world-0", 0);
    REQUIRE(step_0.status == world::step_status::ok);
    const world::step_result step_1 = probe.step("world-0", 1);
    REQUIRE(step_1.status == world::step_status::ok);
    REQUIRE(wait_for([&] { return recorder.has_step(step_1); }));

    SECTION("a retry of the previous step returns the cached result and re-publishes the same sequences")
    {
        const world::step_result retried = probe.step("world-0", 1);
        CHECK(bytes_of(retried) == bytes_of(step_1));
        CHECK(wait_for([&] { return recorder.has_step(step_1, 2); }));
        CHECK(recorder.has_step(step_0, 1));
        CHECK_FALSE(recorder.has_step(step_0, 2)); // only the retried step
        CHECK(the_world.executions(1) == 1);
        CHECK(host_a.executions(1, wh::host_phase::advance) == 1);
        CHECK(host_a.executions(1, wh::host_phase::observe) == 1);

        // The run goes on from there
        CHECK(probe.step("world-0", 2).status == world::step_status::ok);
    }

    SECTION("a retry of the step in progress is held and answered once, and the step runs once")
    {
        const auto first = probe.start_step("world-0", 2);
        REQUIRE(wait_for([&] { return the_world.state() == protocol::world_state::stepping; }));
        const auto retry = probe.start_step("world-0", 2);
        const world::step_result first_result = decode_step(*first);
        const world::step_result retry_result = decode_step(*retry);
        CHECK(first_result.status == world::step_status::ok);
        CHECK(bytes_of(first_result) == bytes_of(retry_result));
        CHECK(the_world.executions(2) == 1);
        CHECK(host_a.executions(2, wh::host_phase::advance) == 1);
    }

    SECTION("a skipped or earlier index is out_of_order")
    {
        CHECK(probe.step("world-0", 3).status == world::step_status::out_of_order);
        CHECK(probe.step("world-0", 0).status == world::step_status::out_of_order);
        CHECK(the_world.executions(3) == 0);
    }
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "a silent host is host_unresponsive, and a retry completes the step without running a phase twice",
    "[network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), fake_world_options{ .host_timeout = 800ms } };
    fake_host host_a{ host(), lidar_host("dh-a") };
    avis::tests::host_step_script silent;
    silent.advance.delay = 1200ms;
    silent.advance.heartbeats = false;
    host_a.script_step(1, silent);

    settle();
    workbench_probe probe{ workbench() };
    bind_and_load(probe, "world-0", { { "dh-a", "host-a" } });
    REQUIRE(probe.step("world-0", 0).status == world::step_status::ok);

    const world::step_result unresponsive = probe.step("world-0", 1);
    CHECK(unresponsive.status == world::step_status::host_unresponsive);
    CHECK(unresponsive.fault.host_id == "host-a");
    CHECK(the_world.state() == protocol::world_state::faulted);

    // The retry re-sends the pending phase; the host holds it until its phase finishes, and answers once
    const world::step_result completed = probe.step("world-0", 1);
    CHECK(completed.status == world::step_status::ok);
    CHECK(the_world.state() == protocol::world_state::ready);
    CHECK(host_a.executions(1, wh::host_phase::advance) == 1);
    CHECK(host_a.executions(1, wh::host_phase::observe) == 1);
    CHECK(the_world.executions(1) == 1);
}

TEST_CASE_METHOD(
    avis::tests::network_fixture, "world_status heartbeats arrive every 500 ms during a 3 s compute delay", "[network]")
{
    open_sessions(1, 0);
    fake_world the_world{ world(), fake_world_options{ .simulated_hosts = { "host-a" } } };
    avis::tests::world_step_script slow;
    slow.compute_delay = 3000ms;
    slow.waiting_for = "host-a";
    the_world.script_step(0, slow);

    settle();
    workbench_probe probe{ workbench() };
    REQUIRE(probe.connect_world("world-0").status == protocol::connect_status::ok);
    REQUIRE(probe.load_world("world-0", { "host-a" }).status == world::load_status::ok);
    REQUIRE(the_world.state() == protocol::world_state::ready);

    using clock = std::chrono::steady_clock;
    std::mutex mutex;
    std::vector<std::pair<clock::time_point, protocol::world_status>> heartbeats;
    const auto subscriber = avis::tests::make_subscriber(
        workbench(),
        checked_key(keys::world_status(probe.session_id(), "world-0")),
        [&](const avis::network::message_view sample)
        {
            if (auto status = avis::tests::decode_frame<protocol::world_status>(sample.payload()))
            {
                const std::scoped_lock lock{ mutex };
                heartbeats.emplace_back(clock::now(), std::move(*status));
            }
        });
    avis::tests::wait_until_declarations_arrive(workbench(), world());

    const auto sent = clock::now();
    const world::step_result result = probe.step("world-0", 0);
    const auto replied = clock::now();
    CHECK(result.status == world::step_status::ok);
    CHECK(replied - sent >= 3000ms);

    const std::scoped_lock lock{ mutex };
    std::vector<clock::time_point> during;
    bool named_host = false;
    for (const auto& [arrived, status] : heartbeats)
    {
        if (arrived >= sent && arrived <= replied && status.state == protocol::world_state::stepping)
        {
            during.push_back(arrived);
            named_host =
                named_host || std::ranges::any_of(
                                  status.waiting_for,
                                  [](const protocol::waiting_host& waiting) { return waiting.host_id == "host-a"; });
        }
    }
    CHECK(during.size() >= 6);
    CHECK(named_host);
    for (std::size_t index = 1; index < during.size(); ++index)
    {
        CHECK(during[index] - during[index - 1] < 900ms);
    }
    CHECK(during.front() - sent < 900ms);
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "a lidar sample over shared memory and over the heap path decodes identically",
    "[network]")
{
    if constexpr (!avis::network::detail::zenoh_has_shared_memory)
    {
        SKIP("the vendored zenoh-c was built without shared memory");
    }
    const wh::lidar_points sample = lidar_sample(0, 20'000);

    // One run with shared memory at both ends and one without; returns host-a's sample of step 0
    const auto run = [&](const bool shared_memory) -> wh::lidar_points
    {
        open_sessions(
            1,
            1,
            [&](const avis::tests::loopback_role, std::size_t, avis::network::session_configuration& configuration)
            {
                configuration.shared_memory.enabled = shared_memory;
                configuration.shared_memory.provider_size = std::size_t{ 16 } << 20;
            });
        fake_world_options options;
        options.sensor_shared_memory = shared_memory;
        fake_world the_world{ world(), options };
        fake_host host_a{ host(), lidar_host("dh-a") };
        avis::tests::world_step_script script;
        script.samples.push_back({ .host_id = "host-a", .sensor_id = 0, .points = sample });
        the_world.script_step(0, script);

        settle();
        workbench_probe probe{ workbench() };
        bind_and_load(probe, "world-0", { { "dh-a", "host-a" } });
        const std::uint64_t received_before = avis::network::detail::shared_memory_statistics().received.load();
        REQUIRE(probe.step("world-0", 0).status == world::step_status::ok);
        const std::uint64_t received_after = avis::network::detail::shared_memory_statistics().received.load();
        CHECK((received_after > received_before) == shared_memory);

        const auto samples = host_a.samples(0);
        REQUIRE(samples.size() == 1);
        auto decoded = avis::tests::decode_frame<wh::lidar_points>(samples.begin()->second.span());
        REQUIRE(decoded);
        return std::move(*decoded);
    };

    const wh::lidar_points over_shared_memory = run(true);
    const wh::lidar_points over_heap = run(false);
    CHECK(over_shared_memory.positions == sample.positions);
    CHECK(over_shared_memory.intensity == sample.intensity);
    const message_buffer shared_frame = encode_frame(0, over_shared_memory);
    const message_buffer heap_frame = encode_frame(0, over_heap);
    CHECK(std::ranges::equal(shared_frame.span(), heap_frame.span()));
}

TEST_CASE_METHOD(
    avis::tests::network_fixture, "closing the Workbench session makes the World and the host unbind", "[network]")
{
    open_sessions(1, 1);
    fake_world the_world{ world(), fake_world_options{} };
    fake_host host_a{ host(), lidar_host("dh-a") };
    {
        settle();
        workbench_probe probe{ workbench() };
        bind_and_load(probe, "world-0", { { "dh-a", "host-a" } });
        REQUIRE(the_world.state() == protocol::world_state::ready);
        REQUIRE(host_a.state() == wh::host_state::ready);
        workbench().close();
    }

    // Well within the default 10 s lease: closing the session undeclares the token at once
    CHECK(wait_for([&] { return the_world.state() == protocol::world_state::unbound; }, 10s));
    CHECK(wait_for([&] { return host_a.state() == wh::host_state::unbound; }, 10s));
    CHECK(the_world.bound_session().empty());
    CHECK(host_a.bound_session().empty());
}

TEST_CASE_METHOD(
    avis::tests::network_fixture,
    "World scripts: a dropped message comes with the retry, publishing after the reply, faults, assets and a reload",
    "[network]")
{
    const avis::tests::temporary_directory assets;
    constexpr std::uint64_t texture_hash = 0x0123'4567'89ab'cdefull;
    const std::vector<std::byte> texture = avis::tests::pattern(5000, 7);
    avis::tests::write_file(assets.path() / std::format("{:016x}", texture_hash), texture);

    open_sessions(1, 0);
    fake_world_options options{ .simulated_hosts = { "host-a" }, .asset_directory = assets.path() };
    fake_world the_world{ world(), options };

    avis::tests::world_step_script dropping = world_script(0, {});
    dropping.messages.push_back(
        avis::tests::make_stream_message(
            keys::world_scene_channel::event, protocol::timeline_event{ .step_index = 0 }));
    dropping.drop_message = 1;
    dropping.simulated_host_messages["host-a"].push_back(
        avis::tests::make_stream_message(
            keys::host_scene_channel::transform, protocol::transform_update{ .step_index = 0 }));
    the_world.script_step(0, dropping);

    avis::tests::world_step_script after_reply = world_script(1, {});
    after_reply.publish_after_reply = true;
    after_reply.trickle = 100ms;
    the_world.script_step(1, after_reply);

    avis::tests::world_step_script faulting = world_script(2, {});
    faulting.fault = world::step_status::world_fault;
    faulting.fault_message = "scripted";
    the_world.script_step(2, faulting);

    settle();
    workbench_probe probe{ workbench() };
    const stream_recorder recorder{ workbench(), probe.session_id(), "world-0" };
    REQUIRE(probe.connect_world("world-0").status == protocol::connect_status::ok);
    REQUIRE(probe.load_world("world-0", { "host-a" }).status == world::load_status::ok);
    REQUIRE(the_world.state() == protocol::world_state::ready); // a simulated host needs no registration

    // Step 0 leaves out its second message; the retry re-publishes all three, so the step completes
    const world::step_result step_0 = probe.step("world-0", 0);
    REQUIRE(step_0.sources.size() == 2);
    CHECK(step_0.sources[0].stream_end == 3);
    CHECK(step_0.sources[1].source == "host-a");
    CHECK(step_0.sources[1].stream_end == 1);
    REQUIRE(wait_for([&] { return recorder.stream("").size() == 2; }));
    CHECK_FALSE(recorder.has_step(step_0));
    CHECK(bytes_of(probe.step("world-0", 0)) == bytes_of(step_0));
    CHECK(wait_for([&] { return recorder.has_step(step_0); }));

    // Step 1 replies first and trickles its messages out afterwards
    const world::step_result step_1 = probe.step("world-0", 1);
    CHECK(step_1.status == world::step_status::ok);
    CHECK(step_1.sources[0].stream_first == 3);
    CHECK(step_1.sources[0].stream_end == 5);
    CHECK(wait_for([&] { return recorder.has_step(step_1); }));

    // A scripted fault: the retry returns the same result, anything else is out_of_order
    const world::step_result step_2 = probe.step("world-0", 2);
    CHECK(step_2.status == world::step_status::world_fault);
    CHECK(step_2.fault.message == "scripted");
    CHECK(the_world.state() == protocol::world_state::faulted);
    CHECK(bytes_of(probe.step("world-0", 2)) == bytes_of(step_2));
    CHECK(probe.step("world-0", 3).status == world::step_status::out_of_order);

    // An asset by hash, and a missing one; the request is the key itself, with no payload
    const auto fetch = [&](const std::uint64_t hash)
    {
        const auto pending = avis::tests::pending_reply::start(
            workbench(), checked_key(keys::world_asset_texture("world-0", hash)), message_buffer{}, 10s);
        REQUIRE(pending->wait_for(15s));
        return pending->take();
    };
    const auto fetched = fetch(texture_hash);
    REQUIRE(fetched);
    const auto asset = avis::tests::decode_frame<world::asset_reply>(fetched->span());
    REQUIRE(asset);
    CHECK(asset->contents == texture);
    const auto missing = fetch(1);
    REQUIRE_FALSE(missing);
    CHECK(avis::network::is_error(missing.error(), avis::network::network_error_kind::query_failed));

    // A load leaves faulted and restarts at step 0 with fresh sequences
    REQUIRE(probe.load_world("world-0", { "host-a" }).status == world::load_status::ok);
    CHECK(the_world.loads() == 2);
    const world::step_result restarted = probe.step("world-0", 0);
    CHECK(restarted.status == world::step_status::ok);
    CHECK(restarted.sources[0].stream_first == 0);
    CHECK(the_world.executions(0) == 1);
}
