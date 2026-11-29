// The step executor (docs/tasks/19-world.md §19.9, docs/design/05-world.md §3, §3.1, 02a §3.2, §3.5, 02 §7.2): on
// the synthetic test world with fake hosts and a recording sink, 100 steps of a host driving along the recorded drive
// give the same scene stream and step results twice; a NaN, a non-unit quaternion, a wrong time and an undeclared jump
// are each a host_fault with the violation; requests during advance k see state k−1 and during observe k state k; a
// retry of the last step re-publishes the same messages with the same sequences without calling a component again;
// and a resume after a silent host completes the step.

#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"
#include "world/contacts.h"
#include "world/recording_scene_sink.h"
#include "world/routes.h"
#include "world/sensors/built_in_models.h"
#include "world/sensors/sensor_model_registry.h"
#include "world/sensors/sensor_producer.h"
#include "world/step_executor.h"
#include "world/synthetic_world.h"
#include "world/vehicle_report.h"
#include "world/world_store.h"

#include "avis/network/framing.h"
#include "avis/runtime.h"
#include "avis/scene/assets/asset_cache.h"

#include <Eigen/Geometry>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <future>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;
using Catch::Matchers::ContainsSubstring;

namespace
{
    namespace protocol = network::protocol;
    namespace control = network::protocol::world;
    namespace wh = network::protocol::world_host;
    using avis::tests::fake_host_channel;
    using avis::tests::recorded_message;

    constexpr std::string_view session = "0123456789abcdef";
    constexpr std::int64_t dt_ns = avis::tests::synthetic_step_ns;
    constexpr double speed_mps = 10.0;
    constexpr double start_m = 20.0; // the spawn "start"

    // Step 0's without an event: the entities, the tiles, the vehicle_state, the properties, and the geometry of the
    // two routes and the world bounds (test_scene_publisher.cpp)
    constexpr std::size_t step_0_messages = 7;

    control::step_request step_request(const std::uint64_t k)
    {
        return { .step_index = k, .simulation_time_ns = static_cast<std::int64_t>(k) * dt_ns, .delta_time_ns = dt_ns };
    }

    control::step_result without_timings(control::step_result result)
    {
        result.timings.clear();
        return result;
    }

    bool same_results(const control::step_result& a, const control::step_result& b)
    {
        auto bytes = [](const control::step_result& r)
        {
            auto encoded = network::encode_message(0, without_timings(r));
            REQUIRE(encoded.has_value());
            return std::vector<std::byte>{ encoded->span().begin(), encoded->span().end() };
        };
        return bytes(a) == bytes(b);
    }

    // A point at distance s along a polyline, and the direction there
    std::pair<Eigen::Vector3d, Eigen::Vector3d> along(const std::vector<Eigen::Vector3d>& points, double s)
    {
        for (std::size_t i = 0; i + 1 < points.size(); ++i)
        {
            const Eigen::Vector3d segment = points[i + 1] - points[i];
            const double length = segment.norm();
            if (s <= length || i + 2 == points.size())
            {
                return { points[i] + segment * (std::min(s, length) / length), segment / length };
            }
            s -= length;
        }
        return { points.back(), Eigen::Vector3d::UnitX() };
    }

    // A host driving along the recorded drive at 10 m/s from its spawn, 20 m along it: step 0 reports the initial
    // state given at load
    fake_host_channel::drive_model route_driver(const run_summary& run, const std::size_t host)
    {
        const run_route route = make_run_route(avis::tests::synthetic_drive(), run.frame, 0);
        const protocol::vehicle_state initial = run.hosts[host].initial_state;
        return [points = route.route.points, initial](const std::uint64_t k, const std::int64_t t_ns)
        {
            if (k == 0)
            {
                return initial;
            }
            const double t = static_cast<double>(t_ns) * 1e-9;
            const auto [at, direction] = along(points, start_m + speed_mps * t);
            protocol::vehicle_state state;
            state.simulation_time_ns = t_ns;
            state.pose.position = initial.pose.position + (at - along(points, start_m).first);
            state.pose.orientation = Eigen::Quaternionf{ Eigen::AngleAxisf(
                static_cast<float>(std::atan2(direction.y(), direction.x())), Eigen::Vector3f::UnitZ()) };
            state.linear_velocity = { speed_mps, 0.0, 0.0 };
            state.speed = speed_mps;
            return state;
        };
    }

    runtime_configuration step_runtime_configuration()
    {
        runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 4; // the store's two loaders, the executor, and one to spare
        return configuration;
    }

    class step_fixture
    {
    protected:
        step_fixture() : runtime_{ step_runtime_configuration() }
        {
            auto store = world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
            REQUIRE(store.has_value());
            store_ = std::move(*store);
            cache_ = std::make_unique<scene::asset_cache>(avis::runtime::io_context());
            worlds_ = { { .world_id = "synthetic", .directory = avis::tests::synthetic_directory() } };
            auto executor = step_executor::create(
                avis::runtime::thread_pool(),
                *store_,
                *store_,
                models_,
                *cache_,
                wiring_,
                { .world_id = "world-0",
                  .worlds = worlds_,
                  .gpu_supported = true,
                  .mesh_directory = meshes_.path() / "vehicles" });
            REQUIRE(executor.has_value());
            executor_ = std::move(*executor);
        }

        ~step_fixture()
        {
            executor_.reset();
            store_.reset();
            cache_.reset();
        }

        // Loads one host on the synthetic world, registers and subscribes it, and has it drive along the route
        run_summary start(
            std::vector<std::uint8_t> contact_mesh = avis::tests::contact_mesh(),
            std::vector<wh::sensor_subscription> sensors = {})
        {
            std::promise<control::load_reply> replied;
            executor_->load(
                std::string{ session },
                avis::tests::synthetic_load_request({ avis::tests::synthetic_host("host-a", 0) }),
                [&replied](control::load_reply reply) { replied.set_value(std::move(reply)); });
            REQUIRE(replied.get_future().get().status == control::load_status::ok);
            REQUIRE(
                executor_
                    ->register_vehicle(
                        { .host_id = "host-a",
                          .world_host_api_major = network::world_host_api.major,
                          .world_host_api_minor = network::world_host_api.minor,
                          .contact_mesh = std::move(contact_mesh) })
                    .status == wh::register_status::ok);
            REQUIRE(
                executor_->subscribe({ .host_id = "host-a", .sensors = std::move(sensors) }).status ==
                wh::subscribe_status::ok);
            REQUIRE(executor_->wait_first_active_set().has_value());
            const run_summary run = *executor_->summary();
            wiring_.on_channel = [this, drive = route_driver(run, 0)](std::size_t, fake_host_channel& channel)
            {
                channel.set_drive(drive);
                if (on_call_)
                {
                    channel.on_call(on_call_);
                }
            };
            return run;
        }

        using operation = void (step_executor::*)(control::step_request, run_executor::step_completion);

        control::step_result run(const operation op, const std::uint64_t k)
        {
            std::promise<control::step_result> stepped;
            (executor_.get()->*op)(
                step_request(k), [&stepped](control::step_result result) { stepped.set_value(std::move(result)); });
            return stepped.get_future().get();
        }

        control::step_result step(const std::uint64_t k)
        {
            return run(&step_executor::step, k);
        }

        avis::runtime runtime_;
        avis::tests::temporary_directory meshes_;
        sensors::sensor_model_registry models_;
        std::vector<world_location> worlds_;
        std::unique_ptr<world_store> store_;
        std::unique_ptr<scene::asset_cache> cache_;
        avis::tests::recording_scene_sink sink_;
        avis::tests::fake_step_wiring wiring_{ sink_ };
        fake_host_channel::call_hook on_call_; // set before start()
        std::unique_ptr<step_executor> executor_;
    };

    // ---- Stages that count their calls

    class counting_contacts final : public contact_stage
    {
    public:
        explicit counting_contacts(std::atomic<int>& calls) noexcept : calls_{ calls } {}

        result<std::vector<vehicle_contacts>> check(const composed_state& state) override
        {
            ++calls_;
            std::vector<vehicle_contacts> contacts(state.vehicles.size());
            for (vehicle_contacts& c : contacts)
            {
                c.contacts.push_back({ .type = wh::contact_type::kerb, .depth = 0.01f });
                c.on_drivable = false;
            }
            return contacts;
        }

    private:
        std::atomic<int>& calls_;
    };

    // One sample per step on one key, its sequence the step index
    class counting_sensors final : public sensor_stage
    {
    public:
        explicit counting_sensors(std::atomic<int>& calls) noexcept : calls_{ calls } {}

        result<sensor_step> produce(const composed_state& state) override
        {
            ++calls_;
            sensor_step step;
            step.ranges.push_back({ { .sensor_id = 0, .first = state.step_index, .end = state.step_index + 1 } });
            auto frame = network::encode_message(
                state.step_index, wh::host_status{ .step_index = state.step_index, .phase_elapsed_ms = 7 });
            REQUIRE(frame.has_value());
            step.samples.push_back({ .key = "test/sensor/0", .frame = std::move(*frame) });
            return step;
        }

    private:
        std::atomic<int>& calls_;
    };
} // namespace

TEST_CASE("Vehicle reports are checked, never corrected", "[world][unit]")
{
    protocol::vehicle_state previous;
    previous.simulation_time_ns = dt_ns;
    previous.linear_velocity = { 10.0, 0.0, 0.0 };
    const report_expectation expected{
        .step_index = 2, .simulation_time_ns = 2 * dt_ns, .delta_time_ns = dt_ns, .previous = previous
    };
    protocol::vehicle_state report = previous;
    report.simulation_time_ns = 2 * dt_ns;
    report.pose.position.x() = 0.2;
    CHECK_FALSE(check_vehicle_report(report, expected).has_value());

    // Within |v| Δt + max(0.5 m, 3 |v| Δt) = 0.2 + 0.6 m it's motion; beyond it a jump unless declared
    report.pose.position.x() = 0.79;
    CHECK_FALSE(check_vehicle_report(report, expected).has_value());
    report.pose.position.x() = 0.81;
    REQUIRE(check_vehicle_report(report, expected).has_value());
    CHECK_THAT(*check_vehicle_report(report, expected), ContainsSubstring("jumped"));
    report.discontinuity = true;
    CHECK_FALSE(check_vehicle_report(report, expected).has_value());

    // Step 0 reports the initial state
    const report_expectation first{ .step_index = 0, .delta_time_ns = dt_ns, .previous = protocol::vehicle_state{} };
    protocol::vehicle_state initial;
    CHECK_FALSE(check_vehicle_report(initial, first).has_value());
    initial.pose.position.y() = 0.01;
    REQUIRE(check_vehicle_report(initial, first).has_value());
    CHECK_THAT(*check_vehicle_report(initial, first), ContainsSubstring("isn't the initial state"));
}

TEST_CASE_METHOD(step_fixture, "100 steps give the same scene stream and step results twice", "[world][unit]")
{
    std::vector<std::vector<control::step_result>> results(2);
    std::vector<std::vector<recorded_message>> streams(2);
    for (std::size_t round = 0; round < 2; ++round)
    {
        sink_.clear();
        start();
        for (std::uint64_t k = 0; k < 100; ++k)
        {
            control::step_result result = step(k);
            REQUIRE(result.status == control::step_status::ok);
            results[round].push_back(std::move(result));
        }
        streams[round] = sink_.messages();
    }
    CHECK(wiring_.wirings() == 2);

    REQUIRE(results[0].size() == results[1].size());
    for (std::size_t k = 0; k < results[0].size(); ++k)
    {
        CHECK(same_results(results[0][k], results[1][k]));
    }
    CHECK(streams[0] == streams[1]);

    // One vehicle_state per step, the messages numbered from 0 after the load; the World's range first, then the
    // host's
    std::uint64_t next = 0;
    std::size_t vehicle_states = 0;
    for (std::uint64_t k = 0; k < 100; ++k)
    {
        const control::step_result& result = results[0][k];
        CHECK(result.step_index == k);
        REQUIRE(result.sources.size() == 2);
        CHECK(result.sources[0].source.empty());
        CHECK(result.sources[0].stream_first == next);
        REQUIRE(result.sources[0].stream_end > next);
        REQUIRE(result.sources[0].stream_end <= streams[0].size());
        std::size_t of_step = 0;
        for (; next < result.sources[0].stream_end; ++next)
        {
            CHECK(streams[0][next].sequence == next);
            of_step += streams[0][next].type == protocol::message_type::vehicle_state ? 1 : 0;
        }
        CHECK(of_step == 1);
        vehicle_states += of_step;
        CHECK(result.sources[1].source == "host-a");
        CHECK(result.sources[1].stream_first == 0); // fake_host_channel's default range
        CHECK(result.sources[1].stream_end == 1);
        REQUIRE(result.timings.size() == 2);
        CHECK(result.timings[0].process.empty());
        CHECK(result.timings[0].phases.size() >= 7);
        CHECK(result.timings[1].process == "host-a");
    }
    CHECK(next == streams[0].size());
    CHECK(vehicle_states == 100);

    // The vehicle drove 99 × 0.2 m along the route
    const auto state = executor_->current_state();
    REQUIRE(state != nullptr);
    CHECK(state->step_index == 99);
    REQUIRE(state->vehicles.size() == 1);
    const run_summary run = *executor_->summary();
    const double driven = (state->vehicles[0].state.pose.position - run.hosts[0].initial_state.pose.position).norm();
    CHECK(driven > 19.0);
    CHECK(driven <= 99 * 0.2 + 1e-6);
    CHECK(run.next_step == 100);
    CHECK(state->active_tiles != nullptr);
}

TEST_CASE_METHOD(step_fixture, "An invalid vehicle report is a host_fault with the violation", "[world][unit]")
{
    std::string expected;
    std::optional<protocol::vehicle_state> bad;
    protocol::vehicle_state template_state; // relative to the initial state
    template_state.simulation_time_ns = 2 * dt_ns;
    template_state.linear_velocity = { speed_mps, 0.0, 0.0 };
    template_state.speed = speed_mps;

    SECTION("A NaN")
    {
        bad = template_state;
        bad->pose.position.y() = std::numeric_limits<double>::quiet_NaN();
        expected = "pose.position isn't finite";
    }
    SECTION("A quaternion that isn't unit")
    {
        bad = template_state;
        bad->pose.orientation = Eigen::Quaternionf{ 1.0f, 0.01f, 0.0f, 0.0f };
        expected = "isn't a unit quaternion";
    }
    SECTION("A wrong time")
    {
        bad = template_state;
        bad->simulation_time_ns = 2 * dt_ns + 1;
        expected = "not at t_2";
    }
    SECTION("An undeclared jump")
    {
        bad = template_state;
        bad->pose.position.x() = 5.0;
        expected = "jumped";
    }

    // Steps 0 and 1 drive straight along x from the initial state; step 2 is the bad report
    start();
    const protocol::vehicle_state initial = executor_->summary()->hosts[0].initial_state;
    wiring_.on_channel = [&](std::size_t, fake_host_channel& channel)
    {
        channel.set_drive(
            [&, initial](const std::uint64_t k, const std::int64_t t_ns)
            {
                if (k == 0)
                {
                    return initial;
                }
                protocol::vehicle_state state = k == 2 ? *bad : template_state;
                state.pose.position += initial.pose.position;
                state.pose.orientation = k == 2 ? bad->pose.orientation : initial.pose.orientation;
                if (k != 2)
                {
                    state.simulation_time_ns = t_ns;
                    state.pose.position.x() += 0.2 * static_cast<double>(k);
                }
                return state;
            });
    };
    REQUIRE(step(0).status == control::step_status::ok);
    REQUIRE(step(1).status == control::step_status::ok);
    const control::step_result faulted = step(2);
    CHECK(faulted.status == control::step_status::host_fault);
    CHECK(faulted.fault.host_id == "host-a");
    CHECK_THAT(faulted.fault.message, ContainsSubstring(expected));
    // Nothing of step 2 was composed or published
    CHECK(executor_->current_state()->step_index == 1);
    CHECK(sink_.size() == step_0_messages + 1); // step 1's vehicle_state
}

TEST_CASE_METHOD(step_fixture, "Requests during advance k see state k−1, during observe k state k", "[world][unit]")
{
    std::mutex mutex;
    std::vector<std::string> seen;
    on_call_ = [&](const wh::host_phase phase, const std::uint64_t k)
    {
        const auto state = executor_->current_state();
        const std::scoped_lock lock{ mutex };
        seen.push_back(
            std::format(
                "{} {}: {}",
                phase == wh::host_phase::advance ? "advance" : "observe",
                k,
                state ? std::to_string(state->step_index) : "none"));
    };
    start();
    for (std::uint64_t k = 0; k < 3; ++k)
    {
        REQUIRE(step(k).status == control::step_status::ok);
    }
    const std::scoped_lock lock{ mutex };
    CHECK(
        seen ==
        std::vector<std::string>{
            "advance 0: none", "observe 0: 0", "advance 1: 0", "observe 1: 1", "advance 2: 1", "observe 2: 2" });
}

TEST_CASE_METHOD(
    step_fixture, "A retry re-publishes the last step's messages without calling a component", "[world][unit]")
{
    std::atomic<int> contact_calls{ 0 };
    std::atomic<int> sensor_calls{ 0 };
    wiring_.contacts = [&](const wired_run&) { return std::make_unique<counting_contacts>(contact_calls); };
    wiring_.sensors = [&](const wired_run&) { return std::make_unique<counting_sensors>(sensor_calls); };
    start();
    std::vector<control::step_result> results;
    for (std::uint64_t k = 0; k < 3; ++k)
    {
        results.push_back(step(k));
        REQUIRE(results.back().status == control::step_status::ok);
    }
    // Each step: its sample before observe, then its vehicle_state; step 0 the whole scene, and the kerb contact's
    // contact_start and left_drivable
    const std::vector<recorded_message> before = sink_.messages();
    REQUIRE(before.size() == 1 + step_0_messages + 1 + 2 + 2);
    CHECK(before[0].destination == "test/sensor/0");
    CHECK(before[step_0_messages + 1].destination == "scene/event");
    const std::size_t step_2 = before.size() - 2;
    CHECK(before[step_2].destination == "test/sensor/0");
    CHECK(before[step_2].sequence == 2);
    CHECK(before[step_2 + 1].destination == "scene/vehicle");
    CHECK(before[step_2 + 1].sequence == step_0_messages + 2);

    // What the host was told: the stages' sensor range and contact
    fake_host_channel& host = wiring_.channel(0);
    const auto observes = host.observe_requests();
    REQUIRE(observes.size() == 3);
    REQUIRE(observes[2].sensor_ranges.size() == 1);
    CHECK(observes[2].sensor_ranges[0] == wh::sensor_range{ .sensor_id = 0, .first = 2, .end = 3 });
    REQUIRE(observes[2].contacts.size() == 1);
    CHECK(observes[2].contacts[0].type == wh::contact_type::kerb);
    CHECK_FALSE(observes[2].on_drivable);
    REQUIRE(results[2].sensor_ranges.size() == 1);
    CHECK(results[2].sensor_ranges[0].host_id == "host-a");
    CHECK(results[2].sensor_ranges[0].first == 2);

    const std::size_t calls_before = host.calls().size();
    const control::step_result replayed = run(&step_executor::replay, 2);
    CHECK(same_results(replayed, results[2]));

    // The same two messages again, byte for byte, with their sequences
    const std::vector<recorded_message> after = sink_.messages();
    REQUIRE(after.size() == before.size() + 2);
    CHECK(after[before.size()] == before[step_2]);
    CHECK(after[before.size() + 1] == before[step_2 + 1]);
    // No stage ran again; the host got observe 2 again (it re-publishes from its cache), and no advance
    CHECK(contact_calls == 3);
    CHECK(sensor_calls == 3);
    const auto calls = host.calls();
    REQUIRE(calls.size() == calls_before + 1);
    CHECK(calls.back().phase == wh::host_phase::observe);
    CHECK(calls.back().step == 2);
    const auto observes_after = host.observe_requests();
    REQUIRE(observes_after.size() == 4);
    CHECK(observes_after[3].sensor_ranges == observes_after[2].sensor_ranges);
    CHECK(executor_->summary()->next_step == 3);

    // The run goes on from step 3
    CHECK(step(3).status == control::step_status::ok);
}

TEST_CASE_METHOD(step_fixture, "A resume after a silent host completes the step", "[world][unit]")
{
    start();
    const auto previous = wiring_.on_channel;
    wiring_.on_channel = [&](const std::size_t index, fake_host_channel& channel)
    {
        previous(index, channel);
        channel.script(
            wh::host_phase::observe,
            1,
            { .outcome = world::phase_outcome{ .kind = world::phase_outcome_kind::unresponsive,
                                               .message = "host-a silent for 5000 ms in observe 1" } });
    };
    REQUIRE(step(0).status == control::step_status::ok);
    const control::step_result silent = step(1);
    CHECK(silent.status == control::step_status::host_unresponsive);
    CHECK(silent.fault.host_id == "host-a");
    // State 1 was composed before observe
    CHECK(executor_->current_state()->step_index == 1);
    CHECK(sink_.size() == step_0_messages);

    const control::step_result resumed = run(&step_executor::resume, 1);
    CHECK(resumed.status == control::step_status::ok);
    CHECK(resumed.sources[0].stream_first == step_0_messages);
    CHECK(sink_.size() == step_0_messages + 1);
    const auto calls = wiring_.channel(0).calls();
    REQUIRE(calls.size() == 5); // advance 0, observe 0, advance 1, observe 1, then the retry
    CHECK(calls.back().retry);
    CHECK(step(2).status == control::step_status::ok);
}

TEST_CASE_METHOD(
    step_fixture, "The run's contact checker tells each host its contacts and drivable area", "[world][unit]")
{
    wiring_.contacts = [this](const wired_run& run) -> std::unique_ptr<contact_stage>
    { return contact_checker::for_run(*store_, run); };
    start(avis::tests::car_contact_mesh());
    for (std::uint64_t k = 0; k < 10; ++k)
    {
        REQUIRE(step(k).status == control::step_status::ok);
        // What observe k told the host is state k's
        const auto state = executor_->current_state();
        REQUIRE(state->step_index == k);
        const wh::observe_request observed = wiring_.channel(0).observe_requests().back();
        CHECK(observed.on_drivable == state->vehicles[0].on_drivable);
        CHECK(observed.contacts.size() == state->vehicles[0].contacts.size());
    }
    // On the drive's lane, on the road, touching nothing
    const auto state = executor_->current_state();
    CHECK(state->vehicles[0].on_drivable);
    CHECK_FALSE(state->vehicles[0].no_ground);
    CHECK(state->vehicles[0].contacts.empty());
}

TEST_CASE_METHOD(step_fixture, "A tile that fails during the contacts is a data_error", "[world][unit]")
{
    class failing_contacts final : public contact_stage
    {
    public:
        result<std::vector<vehicle_contacts>> check(const composed_state& /*state*/) override
        {
            return std::unexpected{ make_error(generic_error_kind::invalid_configuration, "the tile is corrupt") };
        }
    };
    wiring_.contacts = [](const wired_run&) { return std::make_unique<failing_contacts>(); };
    start();
    const control::step_result failed = step(0);
    CHECK(failed.status == control::step_status::data_error);
    CHECK_THAT(failed.fault.message, ContainsSubstring("the tile is corrupt"));
    CHECK(executor_->current_state() == nullptr);
    CHECK(sink_.size() == 0);
}

TEST_CASE_METHOD(step_fixture, "A subscribed sensor's samples go out before observe", "[world][unit]")
{
    REQUIRE(sensors::add_built_in_models(models_).has_value());
    wiring_.sensors = [&](const wired_run& run) -> std::unique_ptr<sensor_stage>
    {
        auto producer = sensors::sensor_producer::create(models_, run);
        REQUIRE(producer.has_value());
        return std::move(*producer);
    };
    (void)start(
        avis::tests::car_contact_mesh(),
        { { .name = "nav",
            .kind = wh::sensor_kind::gnss_imu,
            .model = "ideal_gnss_imu",
            .rate_hz = 10.0f,
            .kind_parameters = protocol::no_fields{} } });
    std::uint64_t sequence = 0;
    for (std::uint64_t k = 0; k < 11; ++k)
    {
        sink_.clear();
        const control::step_result result = step(k);
        REQUIRE(result.status == control::step_status::ok);
        const bool captures = k % 5 == 0;
        REQUIRE(result.sensor_ranges.size() == 1);
        CHECK(result.sensor_ranges[0].host_id == "host-a");
        CHECK(result.sensor_ranges[0].first == sequence);
        sequence += captures ? 1 : 0;
        CHECK(result.sensor_ranges[0].end == sequence);

        std::vector<recorded_message> samples;
        std::ranges::copy_if(
            sink_.messages(),
            std::back_inserter(samples),
            [](const recorded_message& m) { return m.type == protocol::message_type::gnss_imu_record; });
        REQUIRE(samples.size() == (captures ? 1 : 0));
        if (captures)
        {
            const auto record = network::decode_message<wh::gnss_imu_record>(samples[0].bytes);
            REQUIRE(record.has_value());
            CHECK(record->first.sequence == sequence - 1);
            CHECK(record->second.header.step_index == k);
            CHECK(record->second.position_run == executor_->current_state()->vehicles[0].state.pose.position);
            // A retry: the same bytes
            const std::vector<recorded_message> published = sink_.messages();
            sink_.clear();
            REQUIRE(run(&step_executor::replay, k).status == control::step_status::ok);
            CHECK(sink_.messages() == published);
        }
    }
}

TEST_CASE_METHOD(step_fixture, "A sensor's markers are on the scene stream", "[world][unit]")
{
    REQUIRE(sensors::add_built_in_models(models_).has_value());
    wiring_.sensors = [&](const wired_run& run) -> std::unique_ptr<sensor_stage>
    {
        auto producer = sensors::sensor_producer::create(models_, run);
        REQUIRE(producer.has_value());
        return std::move(*producer);
    };
    (void)start(
        avis::tests::car_contact_mesh(),
        { { .name = "nav",
            .kind = wh::sensor_kind::gnss_imu,
            .model = "ideal_gnss_imu",
            .kind_parameters = protocol::no_fields{} } });
    // At rest in state 0, at 10 m/s in state 1 without an acceleration
    REQUIRE(step(0).status == control::step_status::ok);
    sink_.clear();
    REQUIRE(step(1).status == control::step_status::ok);
    std::vector<protocol::timeline_event_entry> markers;
    for (const recorded_message& message : sink_.messages())
    {
        if (message.type == protocol::message_type::timeline_event)
        {
            auto events = network::decode_message<protocol::timeline_event>(message.bytes);
            REQUIRE(events.has_value());
            std::ranges::copy(events->second.events, std::back_inserter(markers));
        }
    }
    REQUIRE(markers.size() == 1);
    CHECK(markers[0].kind == protocol::timeline_event_kind::warning);
    CHECK(markers[0].name == "nav");
    CHECK_THAT(markers[0].message, ContainsSubstring("the reported acceleration"));
}
