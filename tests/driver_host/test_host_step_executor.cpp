// The steps of a run (docs/tasks/20-driver-host.md §20.6): the host's service and step executor, with a scripted model
// and a scripted output. Task 13.13's fake World drives whole steps; elsewhere the test sends the phases itself, as the
// World.

#include "application/diagnostics_publisher.h"
#include "driver_host/belief_publisher.h"
#include "driver_host/driver_host_root.h"
#include "driver_host/host_service.h"
#include "driver_host/model/registry.h"
#include "driver_host/model_conversions.h"
#include "driver_host/record_hashes.h"
#include "driver_host/sample_decoding.h"
#include "driver_host/sample_receiver.h"
#include "driver_host/step_executor.h"
#include "driver_host/step_output.h"
#include "driver_host/tile_payload_cache.h"
#include "helpers/fake_support.h"
#include "helpers/fake_world.h"
#include "helpers/network_fixture.h"
#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"

#include "avis/geo/cell_id.h"
#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/diagnostics.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/host/discovery.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world/discovery.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"
#include "avis/runtime.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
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
    namespace tests = avis::tests;
    namespace keys = avis::network::keys;
    namespace protocol = avis::network::protocol;
    namespace control = avis::network::protocol::host;
    namespace pw = avis::network::protocol::world;
    namespace wh = avis::network::protocol::world_host;
    using wh::host_state;
    using wh::phase_status;

    constexpr std::string_view session_id = "0123456789abcdef";
    constexpr std::string_view host_id = "host-a";
    constexpr std::string_view world_id = "world-0";
    constexpr std::chrono::milliseconds call_timeout = 10s;
    constexpr std::int64_t dt_ns = 20'000'000;
    constexpr std::size_t frames_per_step = 2;

    std::int64_t time_of(const std::uint64_t step)
    {
        return static_cast<std::int64_t>(step) * dt_ns;
    }

    // ---- The scripted model: drives straight on at 10 m/s, unless a script says otherwise

    // What observe was given, copied out of the views
    struct seen_sample
    {
        std::string name;
        std::uint64_t step = 0;
        std::int64_t time_ns = 0;
        model::sample_status status = model::sample_status::ok;
        std::vector<Eigen::Vector3f> positions;
        std::vector<std::uint8_t> intensity;
        std::vector<model::color> colors;
        std::optional<model::gnss_imu_record> record;
        bool has_payload = false;
    };

    struct seen_observation
    {
        std::uint64_t step = 0;
        std::int64_t time_ns = 0;
        std::vector<seen_sample> samples;
        std::vector<model::contact> contacts;
        bool on_drivable = true;
    };

    using advance_script = std::function<void(const model::advance_input&, model::context&, model::vehicle_state&)>;
    using observe_script = std::function<avis::result<void>(const model::observation&, model::context&)>;

    std::mutex script_mutex;
    std::vector<std::string> calls; // "advance 0", "observe 0", …
    std::vector<seen_observation> observations;
    std::vector<std::int64_t> deltas;
    advance_script on_advance;
    observe_script on_observe;

    void clear_scripts()
    {
        const std::scoped_lock lock{ script_mutex };
        calls.clear();
        observations.clear();
        deltas.clear();
        on_advance = {};
        on_observe = {};
    }

    std::vector<std::string> model_calls()
    {
        const std::scoped_lock lock{ script_mutex };
        return calls;
    }

    seen_observation last_observation()
    {
        const std::scoped_lock lock{ script_mutex };
        REQUIRE_FALSE(observations.empty());
        return observations.back();
    }

    seen_sample copy_of(const model::sensor_sample_view& sample)
    {
        seen_sample seen{ .name = std::string{ sample.name },
                          .step = sample.step_index,
                          .time_ns = sample.capture_time_ns,
                          .status = sample.status,
                          .has_payload = sample.payload.index() != 0 };
        if (const auto* points = sample.lidar())
        {
            seen.positions.assign(points->positions.begin(), points->positions.end());
            seen.intensity.assign(points->intensity.begin(), points->intensity.end());
            seen.colors.assign(points->colors.begin(), points->colors.end());
        }
        if (const auto* record = sample.gnss_imu())
        {
            seen.record = *record;
        }
        return seen;
    }

    class scripted_model final : public model::driving_model
    {
    public:
        explicit scripted_model(model::context& context) : context_{ context } {}

        avis::result<void> reset(const model::vehicle_state& initial) override
        {
            state_ = initial;
            return {};
        }

        avis::result<model::vehicle_state> advance(const model::advance_input& input) override
        {
            advance_script script;
            {
                const std::scoped_lock lock{ script_mutex };
                calls.push_back("advance " + std::to_string(input.step_index));
                deltas.push_back(input.delta_time_ns);
                script = on_advance;
            }
            state_.time_ns = input.time_ns;
            if (input.step_index > 0)
            {
                state_.speed = 10.0;
                state_.linear_velocity = { 10.0, 0.0, 0.0 };
                state_.pose.position.x() += 10.0 * static_cast<double>(input.delta_time_ns) * 1e-9;
            }
            model::vehicle_state reported = state_;
            if (script)
            {
                script(input, context_, reported);
            }
            return reported;
        }

        avis::result<void> observe(const model::observation& input) override
        {
            observe_script script;
            {
                const std::scoped_lock lock{ script_mutex };
                calls.push_back("observe " + std::to_string(input.step_index));
                seen_observation seen{ .step = input.step_index,
                                       .time_ns = input.time_ns,
                                       .contacts = { input.contacts.begin(), input.contacts.end() },
                                       .on_drivable = input.on_drivable };
                for (const model::sensor_sample_view& sample : input.samples)
                {
                    seen.samples.push_back(copy_of(sample));
                }
                observations.push_back(std::move(seen));
                script = on_observe;
            }
            return script ? script(input, context_) : avis::result<void>{};
        }

    private:
        model::context& context_;
        model::vehicle_state state_;
    };

    constexpr model::model_info scripted_info{
        .name = "scripted",
        .version = "1",
        .create = [](model::context& context, const model::parameter_node&) -> std::unique_ptr<model::driving_model>
        { return std::make_unique<scripted_model>(context); },
    };

    // ---- The scripted output: two messages per step, and no two steps' are alike

    class scripted_output final : public step_output
    {
    public:
        void start_run(
            const std::string_view run_host, const std::uint8_t host_index, const protocol::entity_id vehicle) override
        {
            const std::scoped_lock lock{ mutex };
            host = run_host;
            ++runs;
            index = host_index;
            entity = vehicle;
        }

        void enable_layers(const std::span<const std::string> layers) override
        {
            const std::scoped_lock lock{ mutex };
            enabled.emplace_back(layers.begin(), layers.end());
        }

        avis::result<std::vector<stream_frame>>
            finish_step(const std::uint64_t step, const std::uint64_t first_sequence) override
        {
            const std::scoped_lock lock{ mutex };
            if (mistake)
            {
                return std::unexpected{ make_error(avis::generic_error_kind::logic_error, *mistake) };
            }
            ++finished;
            std::vector<stream_frame> frames;
            frames.push_back(
                { .channel = keys::host_scene_channel::properties,
                  .frame = tests::encode_frame(first_sequence, protocol::entity_properties{ .step_index = step }) });
            frames.push_back(
                { .channel = keys::host_scene_channel::event,
                  .frame = tests::encode_frame(first_sequence + 1, protocol::timeline_event{ .step_index = step }) });
            return frames;
        }

        std::vector<std::string> known_layers() const override
        {
            return { "planner/candidates" };
        }

        std::mutex mutex;
        int runs = 0;
        int finished = 0;
        std::string host;
        std::uint8_t index = 0;
        protocol::entity_id entity = protocol::no_entity;
        std::vector<std::vector<std::string>> enabled;
        std::optional<std::string> mistake;
    };

    // ---- Setup and samples

    constexpr std::string_view setup_text = R"(avis_host_setup: 1
name: test
vehicle:
  contact_mesh: { file: contact.glb }
model: { name: scripted }
sensors:
  - { name: roof_lidar, kind: lidar, model: raycast_mesh }
  - { name: gnss, kind: gnss_imu, model: ideal_gnss_imu }
)";

    constexpr std::uint32_t lidar_id = 0;
    constexpr std::uint32_t gnss_id = 1;

    wh::lidar_points lidar_sample(const std::uint64_t step, const float x = 1.0f)
    {
        wh::lidar_points points{ .encoding = wh::lidar_encoding::float32,
                                 .point_count = 2,
                                 .channels = wh::lidar_channels::intensity,
                                 .positions = { { x, 0.0f, 0.0f }, { x, 1.0f, 0.0f } },
                                 .intensity = { 7, 9 } };
        points.header.sensor_id = lidar_id;
        points.header.model = "raycast_mesh";
        points.header.step_index = step;
        points.header.capture_time_ns = time_of(step);
        return points;
    }

    wh::gnss_imu_record gnss_sample(const std::uint64_t step)
    {
        wh::gnss_imu_record record{ .position_wgs84 = { 49.0, 8.4, 120.0 },
                                    .heading = 0.25,
                                    .fix_type = wh::gnss_fix_type::rtk_fixed,
                                    .raw_gnss = wh::raw_gnss{ .satellites = 12 } };
        record.header.sensor_id = gnss_id;
        record.header.model = "ideal_gnss_imu";
        record.header.step_index = step;
        record.header.capture_time_ns = time_of(step);
        return record;
    }

    struct stream_message
    {
        std::uint64_t sequence = 0;
        std::string key;
        std::vector<std::byte> bytes;

        bool operator==(const stream_message&) const = default;
    };

    class step_fixture : public tests::network_fixture
    {
    protected:
        step_fixture()
        {
            open_sessions(1, 1);
            registry.add(scripted_info);
            clear_scripts();
        }

        ~step_fixture()
        {
            publishers.clear();
            service.reset();
            executor.reset();
            clear_scripts();
        }

        // A run loaded with two sensors; the Workbench receives the host's scene stream
        void start(tests::fake_world_options options = {}, step_output* steps = nullptr)
        {
            world_process = std::make_unique<tests::fake_world>(world(), std::move(options));
            auto started_executor = step_executor::start(
                host(),
                avis::runtime::thread_pool(),
                { .models = &registry,
                  .output = { .belief = &no_output,
                              .debug = &no_output,
                              .signals = &no_output,
                              .events = &no_output,
                              .steps = steps != nullptr ? steps : &output },
                  .tiles = &tiles,
                  .hashes = hashes.get() });
            REQUIRE(started_executor);
            executor = std::move(*started_executor);
            auto started = host_service::start(
                host(),
                *executor,
                avis::runtime::thread_pool(),
                { .host_id = "dh-1" },
                { .endpoints = { endpoints.begin(), endpoints.end() } });
            REQUIRE(started);
            service = std::move(*started);
            presence.emplace(
                tests::make_liveliness(workbench(), tests::checked_key(keys::workbench_liveliness(session_id))));
            for (const auto channel : { keys::host_scene_channel::entity,
                                        keys::host_scene_channel::transform,
                                        keys::host_scene_channel::properties,
                                        keys::host_scene_channel::geometry,
                                        keys::host_scene_channel::event })
            {
                subscribers.push_back(
                    tests::make_subscriber(
                        workbench(),
                        tests::checked_key(keys::host_scene(session_id, host_id, channel)),
                        [this](const avis::network::message_view sample)
                        {
                            const auto header = avis::network::decode_header(sample.payload());
                            const std::scoped_lock lock{ stream_mutex };
                            stream.push_back(
                                { .sequence = header ? header->sequence : ~std::uint64_t{ 0 },
                                  .key = std::string{ sample.key() },
                                  .bytes = { sample.payload().begin(), sample.payload().end() } });
                        }));
            }
            settle();
            tests::wait_until_declarations_arrive(workbench(), world());
            tests::wait_until_declarations_arrive(workbench(), host());
            REQUIRE(
                call<pw::connect_reply>(
                    keys::world_rpc(world_id, keys::discovery_method::connect),
                    pw::connect_request{ .protocol_major = 1, .session_id = std::string{ session_id } })
                    .status == protocol::connect_status::ok);
            REQUIRE(
                call<control::connect_reply>(
                    keys::host_rpc("dh-1", keys::discovery_method::connect),
                    control::connect_request{ .protocol_major = 1,
                                              .session_id = std::string{ session_id },
                                              .as_host_id = std::string{ host_id } })
                    .status == protocol::connect_status::ok);
            settle();
            tests::wait_until_declarations_arrive(world(), host());
            load();
        }

        void load()
        {
            const auto world_run = call<pw::load_reply>(
                keys::session_world_rpc(session_id, world_id, keys::world_method::load),
                pw::load_request{ .timestep_ns = dt_ns,
                                  .hosts = { { .host_id = std::string{ host_id }, .visibility_group = "shared" } } });
            REQUIRE(world_run.status == pw::load_status::ok);
            REQUIRE(world_run.hosts.size() == 1);
            initial = world_run.hosts[0].initial_state;
            const auto anchor =
                avis::geo::cell_id::containing({ .latitude_deg = 49.0, .longitude_deg = 8.4 }, avis::geo::anchor_level);
            const auto reply = call<control::load_reply>(
                keys::session_host_rpc(session_id, host_id, keys::host_method::load),
                control::load_request{
                    .host_setup = std::string{ setup_text },
                    .contact_mesh = { 1, 2, 3 },
                    .world_id = std::string{ world_id },
                    .host_index = 3,
                    .random_seed = 77,
                    .timestep_ns = dt_ns,
                    .step_count = 100,
                    .run_frame = { .anchor_cell = anchor.value(), .origin_wgs84 = { 49.0, 8.4, 0.0 } },
                    .vehicle_entity = world_run.hosts[0].vehicle_entity,
                    .initial_state = initial,
                    .enabled_layers = { "perception" } });
            INFO(reply.message);
            REQUIRE(reply.status == control::load_status::ok);
            vehicle = world_run.hosts[0].vehicle_entity;
            publishers.clear();
            for (const std::string& key : world_process->sensor_keys(std::string{ host_id }))
            {
                publishers.push_back(tests::make_publisher(world(), key, tests::stream_publisher_options));
            }
            REQUIRE(publishers.size() == 2);
            tests::wait_until_declarations_arrive(host(), world());
        }

        template<typename Reply, typename Request>
        Reply call(avis::result<std::string> key, const Request& request)
        {
            return tests::call<Reply>(workbench(), tests::checked_key(std::move(key)), request, call_timeout);
        }

        // ---- The test as the World

        std::string phase_key(const keys::host_method method) const
        {
            return tests::checked_key(keys::session_host_rpc(session_id, host_id, method));
        }

        wh::advance_reply advance(const std::uint64_t step)
        {
            return tests::call<wh::advance_reply>(
                world(),
                phase_key(keys::host_method::advance),
                wh::advance_request{
                    .step_index = step, .simulation_time_ns = time_of(step), .delta_time_ns = step == 0 ? 0 : dt_ns },
                call_timeout,
                step);
        }

        static wh::observe_request observe_request(const std::uint64_t step, std::vector<wh::sensor_range> ranges = {})
        {
            return { .step_index = step, .simulation_time_ns = time_of(step), .sensor_ranges = std::move(ranges) };
        }

        wh::observe_reply observe(const wh::observe_request& request)
        {
            return tests::call<wh::observe_reply>(
                world(), phase_key(keys::host_method::observe), request, call_timeout, request.step_index);
        }

        wh::observe_reply observe(const std::uint64_t step, std::vector<wh::sensor_range> ranges = {})
        {
            return observe(observe_request(step, std::move(ranges)));
        }

        std::shared_ptr<tests::pending_reply> observe_later(const wh::observe_request& request)
        {
            return tests::pending_reply::start(
                world(),
                phase_key(keys::host_method::observe),
                tests::encode_frame(request.step_index, request),
                call_timeout);
        }

        static wh::observe_reply reply_of(tests::pending_reply& pending)
        {
            REQUIRE(pending.wait_for(call_timeout));
            const auto frame = pending.take();
            REQUIRE(frame);
            auto reply = tests::decode_frame<wh::observe_reply>(frame->span());
            REQUIRE(reply);
            return std::move(*reply);
        }

        // Both phases of steps [first, end), without samples
        void run_steps(const std::uint64_t first, const std::uint64_t end)
        {
            for (std::uint64_t step = first; step < end; ++step)
            {
                REQUIRE(advance(step).status == phase_status::ok);
                REQUIRE(observe(step).status == phase_status::ok);
            }
        }

        template<typename Message>
        void publish(const std::uint32_t sensor, const std::uint64_t sequence, const Message& message)
        {
            REQUIRE(publishers.at(sensor).put(tests::encode_frame(sequence, message)));
        }

        std::vector<stream_message> received(const std::size_t count)
        {
            CHECK(
                tests::wait_for(
                    [&]
                    {
                        const std::scoped_lock lock{ stream_mutex };
                        return stream.size() >= count;
                    }));
            const std::scoped_lock lock{ stream_mutex };
            return stream;
        }

        // Across topics Zenoh gives no order
        static std::vector<stream_message> by_sequence(std::vector<stream_message> messages)
        {
            std::ranges::stable_sort(messages, {}, &stream_message::sequence);
            return messages;
        }

        model::model_registry registry;
        tests::temporary_directory cache_directory;
        tile_payload_cache tiles{ cache_directory.path(), 1 << 20 };
        belief_publisher no_output; // the model's, whatever the steps' is
        scripted_output output;
        std::unique_ptr<record_hashes> hashes; // for start(), with the endpoints
        std::vector<avis::application::session_endpoints*> endpoints;
        std::unique_ptr<tests::fake_world> world_process;
        std::unique_ptr<step_executor> executor;
        std::unique_ptr<host_service> service;
        std::optional<avis::network::liveliness_token> presence;
        std::vector<avis::network::publisher> publishers; // the sensors', for a test that publishes itself
        protocol::vehicle_state initial;
        protocol::entity_id vehicle = protocol::no_entity;

        std::mutex stream_mutex;
        std::vector<stream_message> stream;
        std::vector<avis::network::subscriber> subscribers;
    };
} // namespace

TEST_CASE_METHOD(step_fixture, "100 steps in order, driven by the World", "[driver_host]")
{
    tests::fake_world_options options;
    options.step_count = 100;
    start(std::move(options));
    world_process->set_default_script(
        [](const std::uint64_t step)
        {
            tests::world_step_script script;
            if (step % 5 == 0)
            {
                script.samples.push_back(
                    { .host_id = std::string{ host_id },
                      .sensor_id = lidar_id,
                      .points = lidar_sample(step, static_cast<float>(step)) });
            }
            return script;
        });

    const std::string step_key =
        tests::checked_key(keys::session_world_rpc(session_id, world_id, keys::world_method::step));
    std::uint64_t next = 0;
    for (std::uint64_t step = 0; step < 100; ++step)
    {
        const auto result = tests::call<pw::step_result>(
            workbench(),
            step_key,
            pw::step_request{
                .step_index = step, .simulation_time_ns = time_of(step), .delta_time_ns = step == 0 ? 0 : dt_ns },
            call_timeout,
            step);
        INFO("step " << step << ": " << result.fault.message);
        REQUIRE(result.status == (step == 99 ? pw::step_status::end_of_data : pw::step_status::ok));
        REQUIRE(result.sources.size() == 2);
        CHECK(result.sources[1].stream_first == next);
        next += frames_per_step;
        CHECK(result.sources[1].stream_end == next);
    }

    // The model was called once per phase, in order
    std::vector<std::string> expected;
    for (int step = 0; step < 100; ++step)
    {
        expected.push_back("advance " + std::to_string(step));
        expected.push_back("observe " + std::to_string(step));
    }
    CHECK(model_calls() == expected);
    {
        const std::scoped_lock lock{ script_mutex };
        REQUIRE(observations.size() == 100);
        for (std::uint64_t step = 0; step < 100; ++step)
        {
            const seen_observation& seen = observations[step];
            CHECK(seen.time_ns == time_of(step));
            REQUIRE(seen.samples.size() == (step % 5 == 0 ? 1u : 0u));
            if (step % 5 == 0)
            {
                CHECK(seen.samples[0].step == step);
                CHECK(seen.samples[0].positions.at(0).x() == static_cast<float>(step));
            }
        }
        CHECK(deltas.front() == 0);
        CHECK(deltas.back() == dt_ns);
    }

    // Every message of the stream arrived, each sequence once
    const auto messages = by_sequence(received(100 * frames_per_step));
    REQUIRE(messages.size() == 100 * frames_per_step);
    for (std::size_t i = 0; i < messages.size(); ++i)
    {
        CHECK(messages[i].sequence == i);
    }
}

TEST_CASE_METHOD(step_fixture, "the replies of a step", "[driver_host]")
{
    start();
    {
        const std::scoped_lock lock{ output.mutex };
        CHECK(output.runs == 1);
        CHECK(output.host == host_id);
        CHECK(output.index == 3);
        CHECK(output.entity == vehicle);
        CHECK(output.enabled == std::vector<std::vector<std::string>>{ { "perception" } });
    }
    const wh::advance_reply first = advance(0);
    CHECK(first.status == phase_status::ok);
    CHECK(first.step_index == 0);
    CHECK(first.vehicle_state.pose.position == initial.pose.position); // step 0 returns the initial state
    CHECK(first.vehicle_state.simulation_time_ns == 0);
    CHECK(first.request_count == 0);
    REQUIRE(first.timings.size() == 1);
    CHECK(first.timings[0].name == "advance");

    const wh::observe_reply observed = observe(0);
    CHECK(observed.status == phase_status::ok);
    CHECK(observed.stream_first == 0);
    CHECK(observed.stream_end == frames_per_step);
    REQUIRE(observed.timings.size() == 3);
    CHECK(observed.timings[0].name == "samples");
    CHECK(observed.timings[1].name == "observe");
    CHECK(observed.timings[2].name == "publishing");

    SECTION("the vehicle moves from step 1 on")
    {
        const wh::advance_reply second = advance(1);
        REQUIRE(second.status == phase_status::ok);
        CHECK(second.vehicle_state.simulation_time_ns == dt_ns);
        CHECK(std::abs(second.vehicle_state.pose.position.x() - initial.pose.position.x() - 0.2) < 1e-9);
        CHECK(second.vehicle_state.speed == 10.0);
        CHECK(executor->progress().phase == wh::host_phase::advance);
        REQUIRE(observe(1).status == phase_status::ok);
        CHECK(executor->progress().phase == wh::host_phase::publishing);
    }
    SECTION("World requests are counted per phase, and numbered across both")
    {
        {
            const std::scoped_lock lock{ script_mutex };
            on_advance = [](const model::advance_input&, model::context& context, model::vehicle_state&)
            {
                (void)context.world().ground(std::vector{ Eigen::Vector3d{ 1.0, 2.0, 3.0 } });
                (void)context.world().ground(std::vector{ Eigen::Vector3d{ 1.0, 2.0, 3.0 } });
            };
            on_observe = [](const model::observation&, model::context& context) -> avis::result<void>
            {
                (void)context.world().route(std::nullopt, false);
                return {};
            };
        }
        CHECK(advance(1).request_count == 2);
        CHECK(observe(1).request_count == 1);
        CHECK(advance(2).request_count == 2);
        auto requests = world_process->requests();
        REQUIRE(requests.size() == 6);
        CHECK(requests[0].method == keys::world_method::world_info); // the load's, behind its declarations
        requests.erase(requests.begin());
        for (std::uint32_t i = 0; i < 5; ++i)
        {
            CHECK(requests[i].prefix.step_index == (i < 3 ? 1u : 2u));
            CHECK(requests[i].prefix.request_index == i % 3);
        }
    }
    SECTION("contacts and on_drivable reach the model")
    {
        REQUIRE(advance(1).status == phase_status::ok);
        wh::observe_request request = observe_request(1);
        request.on_drivable = false;
        request.contacts = {
            { .other = 42, .type = wh::contact_type::vehicle, .depth = 0.5f, .point = { 1.0f, 2.0f, 3.0f } },
            { .type = wh::contact_type::kerb }
        };
        REQUIRE(observe(request).status == phase_status::ok);
        const seen_observation seen = last_observation();
        CHECK_FALSE(seen.on_drivable);
        REQUIRE(seen.contacts.size() == 2);
        CHECK(seen.contacts[0].other == 42);
        CHECK(seen.contacts[0].type == model::contact_type::vehicle);
        CHECK(seen.contacts[0].depth == 0.5f);
        CHECK(seen.contacts[0].point == Eigen::Vector3f{ 1.0f, 2.0f, 3.0f });
        CHECK(seen.contacts[1].type == model::contact_type::kerb);
        CHECK(seen.contacts[1].other == model::no_entity);
    }
    SECTION("layers apply from the next step")
    {
        REQUIRE(advance(1).status == phase_status::ok);
        CHECK(executor->set_layers({ "planner" }) == std::vector<std::string>{ "planner/candidates" });
        REQUIRE(observe(1).status == phase_status::ok);
        REQUIRE(advance(2).status == phase_status::ok);
        const std::scoped_lock lock{ output.mutex };
        REQUIRE(output.enabled.size() == 4); // the load's and three steps'
        CHECK(output.enabled[2] == std::vector<std::string>{ "perception" });
        CHECK(output.enabled[3] == std::vector<std::string>{ "planner" });
    }
    SECTION("a reload starts over")
    {
        run_steps(1, 3);
        load();
        REQUIRE(advance(0).status == phase_status::ok);
        const wh::observe_reply again = observe(0);
        CHECK(again.status == phase_status::ok);
        CHECK(again.stream_first == 0);
        const std::scoped_lock lock{ output.mutex };
        CHECK(output.runs == 2);
    }
}

TEST_CASE_METHOD(step_fixture, "a repeated phase isn't run again", "[driver_host]")
{
    start();
    run_steps(0, 1);
    publish(lidar_id, 0, lidar_sample(1));
    const wh::advance_reply advanced = advance(1);
    const wh::advance_reply advanced_again = advance(1);
    CHECK(advanced_again.vehicle_state.pose.position == advanced.vehicle_state.pose.position);
    CHECK(received(frames_per_step).size() == frames_per_step); // advance publishes nothing

    const std::vector<wh::sensor_range> ranges{ { lidar_id, 0, 1 }, { gnss_id, 0, 0 } };
    const wh::observe_reply observed = observe(1, ranges);
    REQUIRE(observed.status == phase_status::ok);
    publish(lidar_id, 0, lidar_sample(1)); // the World publishes its samples again too
    const wh::observe_reply observed_again = observe(1, ranges);
    CHECK(observed_again.status == phase_status::ok);
    CHECK(observed_again.stream_first == observed.stream_first);
    CHECK(observed_again.stream_end == observed.stream_end);
    CHECK(observed_again.request_count == observed.request_count);

    // Identical messages, without the model
    CHECK(model_calls() == std::vector<std::string>{ "advance 0", "observe 0", "advance 1", "observe 1" });
    auto messages = by_sequence(received(3 * frames_per_step));
    REQUIRE(messages.size() == 3 * frames_per_step);
    CHECK(messages[2].sequence == 2);
    CHECK(messages[2] == messages[3]);
    CHECK(messages[4].sequence == 3);
    CHECK(messages[4] == messages[5]);
    {
        const std::scoped_lock lock{ output.mutex };
        CHECK(output.finished == 2);
    }

    // The duplicate sample is gone, and the run goes on
    publish(lidar_id, 1, lidar_sample(2, 5.0f));
    REQUIRE(advance(2).status == phase_status::ok);
    REQUIRE(observe(2, { { lidar_id, 1, 2 } }).status == phase_status::ok);
    CHECK(last_observation().samples.at(0).positions.at(0).x() == 5.0f);
}

TEST_CASE_METHOD(step_fixture, "observe waits for the step's samples", "[driver_host]")
{
    start();
    run_steps(0, 1);
    REQUIRE(advance(1).status == phase_status::ok);

    SECTION("a late lidar sample")
    {
        publish(gnss_id, 0, gnss_sample(1));
        const auto pending = observe_later(observe_request(1, { { gnss_id, 0, 1 }, { lidar_id, 0, 1 } }));
        REQUIRE(tests::wait_for([&] { return service->state() == host_state::observing; }));
        CHECK_FALSE(pending->wait_for(300ms));
        CHECK(model_calls().back() == "advance 1");
        publish(lidar_id, 1, lidar_sample(2, 2.0f)); // the next step's, early
        CHECK_FALSE(pending->wait_for(100ms));
        publish(lidar_id, 0, lidar_sample(1));
        REQUIRE(reply_of(*pending).status == phase_status::ok);

        // In the order of the sensors, whatever the order of the ranges
        const seen_observation seen = last_observation();
        REQUIRE(seen.samples.size() == 2);
        CHECK(seen.samples[0].name == "roof_lidar");
        CHECK(seen.samples[0].time_ns == time_of(1));
        CHECK(seen.samples[0].positions.size() == 2);
        CHECK(seen.samples[0].intensity == std::vector<std::uint8_t>{ 7, 9 });
        CHECK(seen.samples[1].name == "gnss");
        REQUIRE(seen.samples[1].record);
        CHECK(seen.samples[1].record->heading == 0.25);
        CHECK(seen.samples[1].record->fix_type == model::gnss_fix_type::rtk_fixed);
        REQUIRE(seen.samples[1].record->raw_gnss);
        CHECK(seen.samples[1].record->raw_gnss->satellites == 12);
        CHECK_FALSE(seen.samples[1].record->raw_imu);

        REQUIRE(advance(2).status == phase_status::ok);
        REQUIRE(observe(2, { { lidar_id, 1, 2 } }).status == phase_status::ok);
        CHECK(last_observation().samples.at(0).positions.at(0).x() == 2.0f);
    }
    SECTION("a repeat meanwhile is held, and answered with the same result")
    {
        const wh::observe_request request = observe_request(1, { { lidar_id, 0, 1 } });
        const auto pending = observe_later(request);
        const auto again = observe_later(request);
        CHECK_FALSE(pending->wait_for(100ms));
        publish(lidar_id, 0, lidar_sample(1));
        const wh::observe_reply reply = reply_of(*pending);
        CHECK(reply.status == phase_status::ok);
        CHECK(reply_of(*again).stream_end == reply.stream_end);
        CHECK(std::ranges::count(model_calls(), "observe 1") == 1);
    }
    SECTION("a World that's gone ends the wait and unloads the run")
    {
        const auto pending = observe_later(observe_request(1, { { lidar_id, 0, 1 } }));
        REQUIRE(tests::wait_for([&] { return service->state() == host_state::observing; }));
        world_process.reset();
        const wh::observe_reply reply = reply_of(*pending);
        CHECK(reply.status == phase_status::host_fault);
        CHECK_THAT(reply.fault_message, ContainsSubstring("the World is gone"));
        CHECK_THAT(reply.fault_message, ContainsSubstring("roof_lidar"));
        CHECK(tests::wait_for([&] { return service->state() == host_state::connected; }));
    }
    SECTION("the host's end ends the wait")
    {
        const auto pending = observe_later(observe_request(1, { { lidar_id, 0, 1 } }));
        REQUIRE(tests::wait_for([&] { return service->state() == host_state::observing; }));
        const auto before = std::chrono::steady_clock::now();
        service.reset();
        executor.reset();
        CHECK(std::chrono::steady_clock::now() - before < 5s);
    }
}

TEST_CASE_METHOD(step_fixture, "ranges and samples that can't be are host faults", "[driver_host]")
{
    start();
    run_steps(0, 1);
    publish(lidar_id, 0, lidar_sample(1));
    REQUIRE(advance(1).status == phase_status::ok);
    REQUIRE(observe(1, { { lidar_id, 0, 1 } }).status == phase_status::ok);
    REQUIRE(advance(2).status == phase_status::ok);

    const auto check = [&](const wh::observe_reply& reply, const std::string_view text)
    {
        CHECK(reply.status == phase_status::host_fault);
        CHECK_THAT(reply.fault_message, ContainsSubstring(std::string{ text }));
        CHECK(reply.stream_first == reply.stream_end);
        CHECK(model_calls().back() == "advance 2");
        CHECK(service->state() == host_state::faulted);
    };
    SECTION("an unknown sensor")
    {
        check(observe(2, { { 9, 0, 1 } }), "sensor 9");
    }
    SECTION("a sensor twice")
    {
        check(observe(2, { { lidar_id, 1, 1 }, { lidar_id, 1, 1 } }), "two sample ranges of sensor 'roof_lidar'");
    }
    SECTION("samples taken already")
    {
        check(observe(2, { { lidar_id, 0, 1 } }), "whose next sequence is 1");
    }
    SECTION("an end before the first")
    {
        check(observe(2, { { lidar_id, 3, 2 } }), "[3, 2)");
    }
    SECTION("a sample of another step")
    {
        publish(lidar_id, 1, lidar_sample(7));
        check(observe(2, { { lidar_id, 1, 2 } }), "sample 1 of sensor 'roof_lidar': it's of step 7");
    }
    SECTION("a sample of another sensor")
    {
        wh::lidar_points points = lidar_sample(2);
        points.header.sensor_id = 5;
        publish(lidar_id, 1, points);
        check(observe(2, { { lidar_id, 1, 2 } }), "it's sensor 5's, not 0's");
    }
    SECTION("a sample of another kind")
    {
        publish(lidar_id, 1, gnss_sample(2));
        check(observe(2, { { lidar_id, 1, 2 } }), "sample 1 of sensor 'roof_lidar'");
    }
    SECTION("a damaged frame")
    {
        REQUIRE(publishers[lidar_id].put(avis::network::message_buffer::copy_of(std::vector(10, std::byte{ 1 }))));
        check(observe(2, { { lidar_id, 1, 2 } }), "a sample of sensor 'roof_lidar'");
    }
}

TEST_CASE_METHOD(step_fixture, "a model's mistakes are host faults", "[driver_host]")
{
    start();
    run_steps(0, 2);

    const auto change = [](std::function<void(model::vehicle_state&)> edit)
    {
        const std::scoped_lock lock{ script_mutex };
        on_advance = [edit = std::move(edit)](const model::advance_input&, model::context&, model::vehicle_state& state)
        { edit(state); };
    };
    const auto check_advance = [&](const std::string_view text)
    {
        const wh::advance_reply reply = advance(2);
        CHECK(reply.status == phase_status::host_fault);
        CHECK_THAT(reply.fault_message, ContainsSubstring("the model 'scripted' failed in advance"));
        CHECK_THAT(reply.fault_message, ContainsSubstring(std::string{ text }));
        CHECK(service->state() == host_state::faulted);

        // The cached fault, without another call; nothing else
        CHECK(advance(2).fault_message == reply.fault_message);
        CHECK(std::ranges::count(model_calls(), "advance 2") == 1);
        CHECK(observe(2).status == phase_status::out_of_order);
        CHECK(advance(3).status == phase_status::out_of_order);
    };
    SECTION("a NaN position")
    {
        change([](model::vehicle_state& s) { s.pose.position.y() = std::numeric_limits<double>::quiet_NaN(); });
        check_advance("pose.position isn't finite");
    }
    SECTION("a steering angle that isn't finite in single precision")
    {
        change([](model::vehicle_state& s) { s.steering_angle = 1e300; });
        check_advance("steering_angle isn't finite");
    }
    SECTION("the wrong time")
    {
        change([](model::vehicle_state& s) { s.time_ns += 1; });
        check_advance("40000001 ns, not at t_2 = 40000000 ns");
    }
    SECTION("no unit quaternion")
    {
        change([](model::vehicle_state& s) { s.pose.orientation.coeffs() *= 1.01; });
        check_advance("unit quaternion");
    }
    SECTION("a jump")
    {
        change([](model::vehicle_state& s) { s.pose.position.x() += 50.0; });
        check_advance("without discontinuity");
    }
    SECTION("an exception")
    {
        change([](model::vehicle_state&) { throw std::runtime_error{ "lost the plan" }; });
        check_advance("lost the plan");
    }
    SECTION("a declared jump is fine, and the next step is compared with it")
    {
        change(
            [](model::vehicle_state& s)
            {
                s.pose.position.x() += 50.0;
                s.discontinuity = true;
            });
        CHECK(advance(2).status == phase_status::ok);
        CHECK(observe(2).status == phase_status::ok);
        change([](model::vehicle_state& s) { s.pose.position.x() += 50.0; });
        CHECK(advance(3).status == phase_status::ok);
    }

    const auto check_observe = [&](const std::string_view text)
    {
        REQUIRE(advance(2).status == phase_status::ok);
        const wh::observe_reply reply = observe(2);
        CHECK(reply.status == phase_status::host_fault);
        CHECK_THAT(reply.fault_message, ContainsSubstring("the model 'scripted' failed in observe"));
        CHECK_THAT(reply.fault_message, ContainsSubstring(std::string{ text }));
        CHECK(reply.stream_first == 2 * frames_per_step);
        CHECK(reply.stream_end == 2 * frames_per_step);
        CHECK(service->state() == host_state::faulted);
        CHECK(observe(2).fault_message == reply.fault_message);
        CHECK(std::ranges::count(model_calls(), "observe 2") == 1);
        CHECK(received(2 * frames_per_step).size() == 2 * frames_per_step); // nothing of the faulted step

        // A reload leaves the fault
        clear_scripts();
        {
            const std::scoped_lock lock{ output.mutex };
            output.mistake.reset();
        }
        load();
        run_steps(0, 1);
    };
    SECTION("an error of observe")
    {
        {
            const std::scoped_lock lock{ script_mutex };
            on_observe = [](const model::observation&, model::context&) -> avis::result<void>
            { return std::unexpected{ make_error(avis::generic_error_kind::logic_error, "no idea") }; };
        }
        check_observe("no idea");
    }
    SECTION("an exception of observe")
    {
        {
            const std::scoped_lock lock{ script_mutex };
            on_observe = [](const model::observation&, model::context&) -> avis::result<void>
            { throw std::runtime_error{ "lost the plan" }; };
        }
        check_observe("lost the plan");
    }
    SECTION("output that can't be published")
    {
        {
            const std::scoped_lock lock{ output.mutex };
            output.mistake = "an index of geometry is out of range";
        }
        check_observe("an index of geometry is out of range");
    }
}

TEST_CASE_METHOD(step_fixture, "what a model believes and draws is published", "[driver_host]")
{
    start({}, &no_output);
    {
        const std::scoped_lock lock{ script_mutex };
        on_observe = [](const model::observation& input, model::context& context) -> avis::result<void>
        {
            if (input.step_index == 0)
            {
                context.belief().create({ .name = "car", .parent = context.belief().vehicle() });
            }
            context.debug().line("perception", { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 }); // the load enabled it
            context.debug().line("planner", { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 });
            context.signals().signal("cost", 1.0);
            context.events().event("observed", "");
            if (input.step_index == 2)
            {
                context.belief().set_pose(context.belief().vehicle(), {});
            }
            return {};
        };
    }
    REQUIRE(advance(0).status == phase_status::ok);
    const wh::observe_reply first = observe(0);
    CHECK(first.stream_first == 0);
    CHECK(first.stream_end == 4); // the entities, the signal, the drawing and the event
    REQUIRE(advance(1).status == phase_status::ok);
    CHECK(observe(1).stream_end == 7);
    const std::vector<stream_message> messages = by_sequence(received(7));
    REQUIRE(messages.size() == 7);
    const auto created = avis::network::decode_message<protocol::entity_update>(messages[0].bytes);
    REQUIRE(created);
    REQUIRE(created->second.operations.size() == 2);
    CHECK(created->second.operations[0].parent == vehicle);
    CHECK(protocol::host_index_of(created->second.operations[0].entity) == 3);
    CHECK(created->second.operations[1].layer == "perception");
    const auto event = avis::network::decode_message<protocol::timeline_event>(messages[6].bytes);
    REQUIRE(event);
    CHECK(event->second.step_index == 1);
    CHECK(event->second.events.at(0).host_id == host_id);
    CHECK(executor->set_layers({}) == std::vector<std::string>{ "perception", "planner" });

    REQUIRE(advance(2).status == phase_status::ok);
    const wh::observe_reply faulted = observe(2);
    CHECK(faulted.status == phase_status::host_fault);
    CHECK_THAT(
        faulted.fault_message,
        ContainsSubstring("the model 'scripted' failed in observe: set_pose on the vehicle entity"));
}

TEST_CASE_METHOD(step_fixture, "step 0 must report the initial state", "[driver_host]")
{
    start();
    {
        const std::scoped_lock lock{ script_mutex };
        on_advance = [](const model::advance_input&, model::context&, model::vehicle_state& state)
        { state.pose.position.x() += 0.1; };
    }
    const wh::advance_reply reply = advance(0);
    CHECK(reply.status == phase_status::host_fault);
    CHECK_THAT(reply.fault_message, ContainsSubstring("isn't the initial state"));
}

TEST_CASE_METHOD(tests::runtime_fixture, "samples are decoded for the model", "[driver_host][unit]")
{
    const std::vector<wh::sensor_subscription> subscriptions{
        { .name = "roof_lidar", .kind = wh::sensor_kind::lidar },
        { .name = "gnss", .kind = wh::sensor_kind::gnss_imu },
        { .name = "front", .kind = wh::sensor_kind::camera },
    };
    const std::vector<wh::subscribed_sensor> sensors{ { .name = "roof_lidar", .sensor_id = 0 },
                                                      { .name = "gnss", .sensor_id = 1 },
                                                      { .name = "front", .sensor_id = 2 } };
    const auto decode = [&](const std::size_t sensor, const auto& message)
    {
        std::vector<received_sample> samples(1);
        samples[0].sensor = sensor;
        samples[0].frame = tests::encode_frame(0, message);
        auto decoded = decode_samples(samples, subscriptions, sensors, 3, time_of(3));
        REQUIRE(decoded);
        REQUIRE(decoded->size() == 1);
        return std::move(decoded->front());
    };

    CHECK(decode_samples({}, subscriptions, sensors, 3, time_of(3)).value().empty());

    SECTION("a quantised lidar with colours")
    {
        wh::lidar_points points = lidar_sample(3);
        points.positions.clear();
        points.encoding = wh::lidar_encoding::quantized16;
        points.scale = 0.01f;
        points.quantized_positions = { { 100, 0, 0 }, { 0, -200, 0 } };
        points.channels = wh::lidar_channels::color | wh::lidar_channels::intensity;
        points.colors = { { .r = 1, .g = 2, .b = 3, .a = 4 }, { .r = 5 } };
        points.header.capture_end_time_ns = time_of(3) + 5;
        points.header.sensor_pose.position = { 1.0, 2.0, 3.0 };
        points.header.status = wh::sample_status::degraded;
        points.header.status_message = "rain";
        const decoded_sample sample = decode(0, points);
        const model::sensor_sample_view view = view_of(sample, "roof_lidar");
        CHECK(view.name == "roof_lidar");
        CHECK(view.kind == model::sensor_kind::lidar);
        CHECK(view.model == "raycast_mesh");
        CHECK(view.capture_end_time_ns == time_of(3) + 5);
        CHECK(view.sensor_pose.position == Eigen::Vector3d{ 1.0, 2.0, 3.0 });
        CHECK(view.status == model::sample_status::degraded);
        CHECK(view.status_message == "rain");
        REQUIRE(view.lidar() != nullptr);
        REQUIRE(view.lidar()->size() == 2);
        CHECK(view.lidar()->positions[0].isApprox(Eigen::Vector3f{ 1.0f, 0.0f, 0.0f }));
        CHECK(view.lidar()->positions[1].isApprox(Eigen::Vector3f{ 0.0f, -2.0f, 0.0f }));
        CHECK(view.lidar()->colors[0] == model::color{ 1, 2, 3, 4 });
        CHECK(view.lidar()->intensity[1] == 9);
        CHECK(view.lidar()->ring.empty());
        CHECK(view.gnss_imu() == nullptr);
    }
    SECTION("no data has no payload")
    {
        wh::lidar_points points;
        points.header.step_index = 3;
        points.header.capture_time_ns = time_of(3);
        points.header.status = wh::sample_status::no_data;
        const decoded_sample sample = decode(0, points);
        const model::sensor_sample_view view = view_of(sample, "roof_lidar");
        CHECK(view.status == model::sample_status::no_data);
        CHECK(view.payload.index() == 0);
    }
    SECTION("a raw IMU")
    {
        wh::gnss_imu_record record = gnss_sample(3);
        record.raw_imu = wh::raw_imu{ .specific_force = { 0.0, 0.0, 9.81 } };
        const decoded_sample sample = decode(1, record);
        const model::sensor_sample_view view = view_of(sample, "gnss");
        REQUIRE(view.gnss_imu() != nullptr);
        REQUIRE(view.gnss_imu()->raw_imu);
        CHECK(view.gnss_imu()->raw_imu->specific_force.z() == 9.81);
    }
    SECTION("a camera's header only, until task 22")
    {
        wh::camera_image image;
        image.header.sensor_id = 2;
        image.header.step_index = 3;
        image.header.capture_time_ns = time_of(3);
        const decoded_sample sample = decode(2, image);
        const model::sensor_sample_view view = view_of(sample, "front");
        CHECK(view.kind == model::sensor_kind::camera);
        CHECK(view.payload.index() == 0);
    }
}

// ---- --record-hashes, logs and telemetry (docs/tasks/20-driver-host.md §20.12)

namespace
{
    std::vector<std::string> lines_of(const std::string& text)
    {
        std::vector<std::string> lines;
        std::istringstream stream{ text };
        for (std::string line; std::getline(stream, line);)
        {
            lines.push_back(std::move(line));
        }
        return lines;
    }

    // The lines of one load, without the run
    std::vector<std::string> lines_of_run(const std::string& text, const int run)
    {
        std::vector<std::string> lines;
        const std::string prefix = std::to_string(run) + '\t';
        for (const std::string& line : lines_of(text))
        {
            if (line.starts_with(prefix))
            {
                lines.push_back(line.substr(prefix.size()));
            }
        }
        return lines;
    }
} // namespace

TEST_CASE_METHOD(step_fixture, "identical runs record identical hashes, another one doesn't", "[driver_host]")
{
    auto recorded = std::make_unique<std::ostringstream>();
    const std::ostringstream& text = *recorded;
    hashes = std::make_unique<record_hashes>(std::move(recorded));
    start();
    constexpr std::uint64_t steps = 4;
    for (int run = 1; run <= 3; ++run)
    {
        if (run > 1)
        {
            load();
        }
        if (run == 3)
        {
            const std::scoped_lock lock{ script_mutex };
            on_advance = [](const model::advance_input& input, model::context&, model::vehicle_state& state)
            { state.pose.position.x() += input.step_index == 2 ? 1e-9 : 0.0; };
        }
        for (std::uint64_t step = 0; step < steps; ++step)
        {
            REQUIRE(advance(step).status == phase_status::ok);
            publish(lidar_id, step, lidar_sample(step));
            publish(gnss_id, step, gnss_sample(step));
            const std::vector<wh::sensor_range> ranges{ { .sensor_id = lidar_id, .first = step, .end = step + 1 },
                                                        { .sensor_id = gnss_id, .first = step, .end = step + 1 } };
            REQUIRE(observe(step, ranges).status == phase_status::ok);
            if (run == 2 && step == 1)
            {
                // Repeats record nothing
                REQUIRE(advance(step).status == phase_status::ok);
                REQUIRE(observe(step, ranges).status == phase_status::ok);
            }
        }
    }
    const std::vector<std::string> all = lines_of(text.str());
    REQUIRE_FALSE(all.empty());
    CHECK(all[0] == "# avis driver host record-hashes 1: run step kind name sequence xxh3");

    const std::vector<std::string> first = lines_of_run(text.str(), 1);
    constexpr std::size_t per_step = 1 + 2 + frames_per_step + 1;
    REQUIRE(first.size() == steps * per_step);
    CHECK(first[per_step + 0].starts_with("1\treply\tadvance\t1\t"));
    CHECK(first[per_step + 1].starts_with("1\tsample\troof_lidar\t1\t"));
    CHECK(first[per_step + 2].starts_with("1\tsample\tgnss\t1\t"));
    CHECK(first[per_step + 3].starts_with("1\tstream\tproperties\t2\t"));
    CHECK(first[per_step + 4].starts_with("1\tstream\tevent\t3\t"));
    CHECK(first[per_step + 5].starts_with("1\treply\tobserve\t1\t"));
    CHECK(first[0].size() == std::string_view{ "0\treply\tadvance\t0\t" }.size() + 16);
    CHECK(lines_of_run(text.str(), 2) == first);

    // A nanometre in one step's report
    const std::vector<std::string> other = lines_of_run(text.str(), 3);
    REQUIRE(other.size() == first.size());
    for (std::size_t i = 0; i < first.size(); ++i)
    {
        INFO(first[i]);
        CHECK((first[i] == other[i]) == (i != 2 * per_step));
    }
}

TEST_CASE_METHOD(step_fixture, "a fault is recorded, with what came before it", "[driver_host]")
{
    auto recorded = std::make_unique<std::ostringstream>();
    const std::ostringstream& text = *recorded;
    hashes = std::make_unique<record_hashes>(std::move(recorded));
    start();
    run_steps(0, 1);
    {
        const std::scoped_lock lock{ output.mutex };
        output.mistake = "not a number";
    }
    REQUIRE(advance(1).status == phase_status::ok);
    publish(gnss_id, 0, gnss_sample(1));
    const std::vector<wh::sensor_range> ranges{ { .sensor_id = gnss_id, .first = 0, .end = 1 } };
    REQUIRE(observe(1, ranges).status == phase_status::host_fault);

    const std::vector<std::string> lines = lines_of_run(text.str(), 1);
    REQUIRE(lines.size() == 2 + frames_per_step + 3);
    CHECK(lines[lines.size() - 3].starts_with("1\treply\tadvance\t1\t"));
    CHECK(lines[lines.size() - 2].starts_with("1\tsample\tgnss\t0\t"));
    CHECK(lines[lines.size() - 1].starts_with("1\treply\tobserve\t1\t"));
}

TEST_CASE("a reply's timings aren't hashed", "[driver_host][unit]")
{
    wh::advance_reply advanced{ .step_index = 3, .request_count = 2 };
    const std::uint64_t advance_hash = reply_hash(advanced);
    advanced.timings.push_back({ "advance", 12 });
    CHECK(reply_hash(advanced) == advance_hash);
    advanced.request_count = 3;
    CHECK(reply_hash(advanced) != advance_hash);

    wh::observe_reply observed{ .step_index = 3, .stream_first = 1, .stream_end = 4 };
    const std::uint64_t observe_hash = reply_hash(observed);
    observed.timings.push_back({ "samples", 12 });
    CHECK(reply_hash(observed) == observe_hash);
    observed.stream_end = 5;
    CHECK(reply_hash(observed) != observe_hash);
}

TEST_CASE("a hash file that can't be created is refused", "[driver_host][unit]")
{
    const tests::temporary_directory directory;
    const auto refused = record_hashes::create(directory.path() / "missing" / "hashes.txt");
    REQUIRE_FALSE(refused);
    CHECK_THAT(refused.error().message, ContainsSubstring("--record-hashes") && ContainsSubstring("hashes.txt"));
    CHECK(record_hashes::create(directory.path() / "hashes.txt"));
}

TEST_CASE_METHOD(step_fixture, "a model's log and the telemetry reach the Workbench", "[driver_host]")
{
    std::mutex mutex;
    std::vector<protocol::log_record> records;
    std::vector<protocol::telemetry> telemetry;
    auto log_subscriber = tests::make_subscriber(
        workbench(),
        tests::checked_key(keys::host_log(session_id, host_id)),
        [&](const avis::network::message_view sample)
        {
            if (auto record = tests::decode_frame<protocol::log_record>(sample.payload()))
            {
                const std::scoped_lock lock{ mutex };
                records.push_back(std::move(*record));
            }
        });
    auto telemetry_subscriber = tests::make_subscriber(
        workbench(),
        tests::checked_key(keys::host_telemetry(session_id, host_id)),
        [&](const avis::network::message_view sample)
        {
            if (auto message = tests::decode_frame<protocol::telemetry>(sample.payload()))
            {
                const std::scoped_lock lock{ mutex };
                telemetry.push_back(std::move(*message));
            }
        });
    auto diagnostics = avis::application::diagnostics_publisher::create(
        host(),
        avis::runtime::thread_pool(),
        { .log_key = keys::host_log,
          .telemetry_key = keys::host_telemetry,
          .logger = "driver_host",
          .telemetry = [this] { return telemetry_counters({ .private_bytes = 7 }, tiles, executor->timings()); },
          .telemetry_interval = 20ms });
    REQUIRE(diagnostics);
    endpoints.push_back(diagnostics->get());
    {
        const std::scoped_lock lock{ script_mutex };
        on_observe = [](const model::observation& input, model::context& context) -> avis::result<void>
        {
            context.log().info("observing {}", input.step_index);
            context.log().debug("too fine");
            return {};
        };
    }
    start();
    run_steps(0, 3);

    const auto record = [&](const std::string_view message) -> std::optional<protocol::log_record>
    {
        const std::scoped_lock lock{ mutex };
        const auto found = std::ranges::find(records, message, &protocol::log_record::message);
        return found != records.end() ? std::optional{ *found } : std::nullopt;
    };
    REQUIRE(tests::wait_for([&] { return record("observing 2").has_value(); }));
    CHECK(record("observing 1")->logger == "model.scripted");
    CHECK(record("observing 1")->level == protocol::log_level::info);
    CHECK(record("observing 1")->step_index == 1);
    CHECK(record("observing 2")->step_index == 2);
    CHECK_FALSE(record("too fine").has_value());
    {
        const std::scoped_lock lock{ mutex };
        // The load's are no step's
        const auto loaded = std::ranges::find_if(
            records, [](const protocol::log_record& r) { return r.message.starts_with("loaded 'scripted'"); });
        REQUIRE(loaded != records.end());
        CHECK_FALSE(loaded->has_step());
        CHECK(loaded->logger == "driver_host");
    }

    const auto counter = [&](const std::string_view name) -> std::optional<double>
    {
        const std::scoped_lock lock{ mutex };
        if (telemetry.empty())
        {
            return std::nullopt;
        }
        const auto found = std::ranges::find(telemetry.back().counters, name, &protocol::telemetry_counter::name);
        return found != telemetry.back().counters.end() ? std::optional{ found->value } : std::nullopt;
    };
    REQUIRE(tests::wait_for([&] { return counter("run.steps") == 3.0; }));
    CHECK(counter("process.private_bytes") == 7.0);
    CHECK(counter("run.stream_messages") == 3.0 * frames_per_step);
    CHECK(counter("run.stream_bytes") > 0.0);
    CHECK(counter("run.requests") == 0.0);
    CHECK(counter("tile_cache.fetches") == 0.0);
    for (const char* const phase : { "advance", "samples", "observe", "publishing" })
    {
        CHECK(counter("timings." + std::string{ phase } + "_us").has_value());
    }

    load(); // a run's counters start again
    CHECK(executor->timings().steps == 0);
    CHECK(executor->timings().phases.empty());

    service.reset(); // before its endpoints
    diagnostics->reset();
}
