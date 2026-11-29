// Loading a run (docs/tasks/20-driver-host.md §20.4): the host's service and step executor against task 13.13's fake
// World on loopback sessions, with the test as the Workbench.

#include "driver_host/host_service.h"
#include "driver_host/model/registry.h"
#include "driver_host/model_conversions.h"
#include "driver_host/placeholder_interfaces.h"
#include "driver_host/step_executor.h"
#include "driver_host/tile_payload_cache.h"
#include "helpers/fake_support.h"
#include "helpers/fake_world.h"
#include "helpers/network_fixture.h"
#include "helpers/temporary_directory.h"

#include "avis/geo/cell_id.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/host/discovery.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world/discovery.h"
#include "avis/runtime.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using namespace avis::driver_host;
using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace
{
    namespace tests = avis::tests;
    namespace keys = avis::network::keys;
    namespace protocol = avis::network::protocol;
    namespace control = avis::network::protocol::host;
    namespace pw = avis::network::protocol::world;
    namespace wh = avis::network::protocol::world_host;
    using control::load_status;
    using wh::host_state;

    constexpr std::string_view session_id = "0123456789abcdef";
    constexpr std::string_view host_id = "host-a";
    constexpr std::string_view world_id = "world-0";
    constexpr std::chrono::milliseconds call_timeout = 10s;

    // ---- The test model: it records what it was given, and fails when its parameters say so

    struct model_record
    {
        int instance = 0; // counted from 1
        double target_speed = 0.0;
        std::uint64_t seed = 0;
        std::int64_t timestep_ns = 0;
        std::uint32_t actuation_delay = 0;
        std::optional<std::string> route;
        unsigned threads = 0;
        model::run_frame frame;
        std::optional<model::vehicle_state> initial;
        std::size_t sensors_in_reset = 0;
        const model::context* context = nullptr;
        std::thread::id thread;
    };

    std::mutex record_mutex;
    model_record last_record;
    int created = 0;
    int destroyed = 0;
    std::atomic<std::thread::id> destroyed_on;
    std::atomic<int> alive_at_creation{ 0 }; // instances alive when the last one was created

    model_record record()
    {
        const std::scoped_lock lock{ record_mutex };
        return last_record;
    }

    int created_count()
    {
        const std::scoped_lock lock{ record_mutex };
        return created;
    }

    int destroyed_count()
    {
        const std::scoped_lock lock{ record_mutex };
        return destroyed;
    }

    class recording_model final : public model::driving_model
    {
    public:
        recording_model(model::context& context, const model::parameter_node& parameters) :
            context_{ context },
            failure_{ parameters.text("failure") }
        {
            const std::scoped_lock lock{ record_mutex };
            alive_at_creation = created - destroyed;
            last_record = { .instance = ++created,
                            .target_speed = parameters.number("target_speed"),
                            .seed = context.seed(),
                            .timestep_ns = context.timestep_ns(),
                            .actuation_delay = context.actuation_delay_steps(),
                            .route = context.route() ? std::optional<std::string>{ *context.route() } : std::nullopt,
                            .threads = context.suggested_thread_count(),
                            .frame = context.frame(),
                            .context = &context,
                            .thread = std::this_thread::get_id() };
        }

        ~recording_model() override
        {
            destroyed_on = std::this_thread::get_id();
            const std::scoped_lock lock{ record_mutex };
            ++destroyed;
        }

        avis::result<void> reset(const model::vehicle_state& initial) override
        {
            {
                const std::scoped_lock lock{ record_mutex };
                last_record.initial = initial;
                last_record.sensors_in_reset = context_.sensors().size();
            }
            if (failure_ == "ask_world") // no failure
            {
                const auto info = context_.world().world_info();
                const auto ground = context_.world().ground(std::vector{ Eigen::Vector3d{ 1.0, 2.0, 3.0 } });
                if (!info || info->name != "world-0" || !ground || ground->size() != 1)
                {
                    return std::unexpected{ make_error(avis::generic_error_kind::logic_error, "no answer") };
                }
            }
            if (failure_ == "reset_throws")
            {
                throw std::runtime_error{ "reset threw" };
            }
            if (failure_ == "reset_fails")
            {
                return std::unexpected{ make_error(avis::generic_error_kind::logic_error, "reset failed") };
            }
            return {};
        }

        avis::result<model::vehicle_state> advance(const model::advance_input&) override
        {
            return model::vehicle_state{};
        }

        avis::result<void> observe(const model::observation&) override
        {
            return {};
        }

    private:
        model::context& context_;
        std::string failure_;
    };

    std::unique_ptr<model::driving_model>
        create_recording(model::context& context, const model::parameter_node& parameters)
    {
        const std::string failure = parameters.text("failure");
        if (failure == "create_throws")
        {
            throw std::runtime_error{ "create threw" };
        }
        if (failure == "create_nothing")
        {
            return nullptr;
        }
        if (failure == "wrong_parameter")
        {
            (void)parameters.number("nowhere");
        }
        return std::make_unique<recording_model>(context, parameters);
    }

    constexpr model::model_info recording_info{
        .name = "recording",
        .version = "1",
        .parameters_schema = R"(avis_parameters: 1
fields:
  target_speed: { type: number, default: 8.0, minimum: 0.0, maximum: 40.0 }
  failure:
    type: enum
    values: [none, create_throws, create_nothing, wrong_parameter, reset_throws, reset_fails, ask_world]
    default: none
)",
        .create = create_recording,
    };

    // A model without parameters
    std::unique_ptr<model::driving_model> create_plain(model::context&, const model::parameter_node&)
    {
        class plain final : public model::driving_model
        {
            avis::result<void> reset(const model::vehicle_state&) override
            {
                return {};
            }
            avis::result<model::vehicle_state> advance(const model::advance_input&) override
            {
                return model::vehicle_state{};
            }
            avis::result<void> observe(const model::observation&) override
            {
                return {};
            }
        };
        return std::make_unique<plain>();
    }

    constexpr model::model_info plain_info{ .name = "plain", .version = "1", .create = create_plain };

    // ---- Host setups

    constexpr std::string_view sensors_text = R"(sensors:
  - { name: roof_lidar, kind: lidar, model: raycast_mesh, mount: [0.8, 0, 1.73, 0, 0, 90deg],
      kind_parameters: { encoding: float32, channels: [intensity, ring] }, parameters: { preset: hdl64e } }
  - { name: gnss, kind: gnss_imu, model: ideal_gnss_imu, rate_hz: 50, phase_ns: 1000 }
  - { name: front, kind: camera, model: rasterized_camera,
      kind_parameters: { width: 64, height: 32, format: rgb8, see_own_vehicle: true,
                         calibration: { model: mei, width: 64, height: 32, fx: 50, fy: 51, cx: 32, cy: 16, xi: 2.2 } } }
)";

    std::string setup_text(
        const std::string_view model = "{ name: recording, parameters: { target_speed: 12.5 } }",
        const std::string_view rest = sensors_text)
    {
        return "avis_host_setup: 1\nname: test\nvehicle:\n  contact_mesh: { file: contact.glb }\nmodel: " +
               std::string{ model } + "\n" + std::string{ rest };
    }

    bool has_diagnostic(
        const control::load_reply& reply,
        const std::string_view path,
        const std::string_view text,
        const protocol::severity severity = protocol::severity::error)
    {
        return std::ranges::any_of(
            reply.diagnostics,
            [&](const protocol::diagnostic& d)
            { return d.path == path && d.severity == severity && d.message.find(text) != std::string::npos; });
    }

    class load_fixture : public tests::network_fixture
    {
    protected:
        load_fixture()
        {
            open_sessions(1, 1);
            registry.add(recording_info);
            registry.add(plain_info);
            const std::scoped_lock lock{ record_mutex };
            last_record = {};
            created = 0;
            destroyed = 0;
        }

        ~load_fixture()
        {
            service.reset();
            executor.reset();
        }

        // The World and the host, bound to the session; the World has loaded the run and waits for the host
        void start(tests::fake_world_options options = {})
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
                              .steps = &no_output },
                  .tiles = &tiles,
                  .suggested_thread_count = 3 });
            REQUIRE(started_executor);
            executor = std::move(*started_executor);
            auto started = host_service::start(host(), *executor, avis::runtime::thread_pool(), { .host_id = "dh-1" });
            REQUIRE(started);
            service = std::move(*started);
            presence.emplace(
                tests::make_liveliness(workbench(), tests::checked_key(keys::workbench_liveliness(session_id))));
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
            load_world();
        }

        void load_world()
        {
            world_run = call<pw::load_reply>(
                keys::session_world_rpc(session_id, world_id, keys::world_method::load),
                pw::load_request{ .timestep_ns = 20'000'000,
                                  .hosts = { { .host_id = std::string{ host_id }, .visibility_group = "shared" } } });
            REQUIRE(world_run.status == pw::load_status::ok);
            REQUIRE(world_run.hosts.size() == 1);
        }

        template<typename Reply, typename Request>
        Reply call(avis::result<std::string> key, const Request& request)
        {
            return tests::call<Reply>(workbench(), tests::checked_key(std::move(key)), request, call_timeout);
        }

        std::string load_key() const
        {
            return tests::checked_key(keys::session_host_rpc(session_id, host_id, keys::host_method::load));
        }

        control::load_request request(std::string setup = setup_text()) const
        {
            const auto anchor =
                avis::geo::cell_id::containing({ .latitude_deg = 49.0, .longitude_deg = 8.4 }, avis::geo::anchor_level);
            return { .host_setup = std::move(setup),
                     .contact_mesh = { 1, 2, 3 },
                     .world_id = std::string{ world_id },
                     .host_index = 0,
                     .random_seed = 77,
                     .timestep_ns = 20'000'000,
                     .step_count = 10,
                     .run_frame = { .anchor_cell = anchor.value(), .origin_wgs84 = { 49.0, 8.4, 0.0 } },
                     .vehicle_entity = world_run.hosts.at(0).vehicle_entity,
                     .initial_state = world_run.hosts.at(0).initial_state,
                     .route = "recorded_drive" };
        }

        control::load_reply load(const control::load_request& load)
        {
            return call<control::load_reply>(
                keys::session_host_rpc(session_id, host_id, keys::host_method::load), load);
        }

        control::load_reply load(std::string setup)
        {
            return load(request(std::move(setup)));
        }

        model::model_registry registry;
        tests::temporary_directory cache_directory;
        tile_payload_cache tiles{ cache_directory.path(), 1 << 20 };
        placeholder_output no_output;
        std::unique_ptr<tests::fake_world> world_process;
        std::unique_ptr<step_executor> executor;
        std::unique_ptr<host_service> service;
        std::optional<avis::network::liveliness_token> presence;
        pw::load_reply world_run;
    };
} // namespace

TEST_CASE_METHOD(load_fixture, "a load creates the model, registers the vehicle and subscribes", "[driver_host]")
{
    start();
    control::load_request wanted =
        request(setup_text() + "actuation_delay: 2\nprivileged: { world_geometry: false }\n");
    wanted.display_model = { 4, 5 };
    const control::load_reply reply = load(wanted);
    INFO(reply.message);
    REQUIRE(reply.status == load_status::ok);
    CHECK(reply.diagnostics.empty());
    CHECK(service->state() == host_state::ready);

    // The order of 02a §3.1
    CHECK(
        world_process->registration_requests() ==
        std::vector<std::string>{ "register_vehicle host-a", "subscribe host-a" });
    CHECK(tests::wait_for([&] { return world_process->state() == protocol::world_state::ready; }));

    // The model: merged parameters, the run's facts, the initial state, no sensors yet in reset
    CHECK(reply.effective_parameters == "target_speed: 12.5\nfailure: none");
    const model_record seen = record();
    CHECK(seen.instance == 1);
    CHECK(seen.target_speed == 12.5);
    CHECK(seen.seed == 77);
    CHECK(seen.timestep_ns == 20'000'000);
    CHECK(seen.actuation_delay == 2);
    CHECK(seen.route == "recorded_drive");
    CHECK(seen.threads == 3);
    CHECK(seen.frame.anchor.value() == wanted.run_frame.anchor_cell);
    CHECK(seen.frame.origin_wgs84.longitude_deg == 8.4);
    REQUIRE(seen.initial);
    CHECK(*seen.initial == from_protocol(wanted.initial_state));
    CHECK(seen.sensors_in_reset == 0);

    const auto registration = world_process->last_registration();
    REQUIRE(registration);
    CHECK(registration->world_host_api_major == avis::network::world_host_api.major);
    CHECK(registration->contact_mesh == wanted.contact_mesh);
    CHECK(registration->display_model == wanted.display_model);
    CHECK_FALSE(registration->privileged.world_geometry);
    CHECK(registration->privileged.ideal_objects);

    // The subscriptions, from the setup
    const auto subscription = world_process->last_subscription();
    REQUIRE(subscription);
    REQUIRE(subscription->sensors.size() == 3);
    const wh::sensor_subscription& lidar = subscription->sensors[0];
    CHECK(lidar.name == "roof_lidar");
    CHECK(lidar.kind == wh::sensor_kind::lidar);
    CHECK(lidar.model == "raycast_mesh");
    CHECK(lidar.mount.position == Eigen::Vector3d{ 0.8, 0.0, 1.73 });
    CHECK_THAT((lidar.mount.orientation * Eigen::Vector3f::UnitX()).y(), WithinAbs(1.0, 1e-6)); // yaw 90°
    CHECK_FALSE(lidar.rate_hz);
    CHECK(lidar.parameters == "preset: hdl64e");
    const auto& lidar_parameters = std::get<wh::lidar_kind_parameters>(lidar.kind_parameters);
    CHECK(lidar_parameters.encoding == wh::lidar_encoding::float32);
    CHECK(lidar_parameters.channels == (wh::lidar_channels::intensity | wh::lidar_channels::ring));
    CHECK(subscription->sensors[1].rate_hz == 50.0f);
    CHECK(subscription->sensors[1].phase_ns == 1000);

    // The reply: the World's effective sensors
    REQUIRE(reply.sensors.size() == 3);
    CHECK(reply.sensors[0].name == "roof_lidar");
    CHECK(reply.sensors[0].kind == wh::sensor_kind::lidar);
    CHECK(reply.sensors[0].effective_parameters == "preset: hdl64e");
    CHECK_FALSE(reply.sensors[0].calibration);
    CHECK(reply.sensors[1].sensor_id == 1);
    REQUIRE(reply.sensors[2].calibration);
    CHECK(reply.sensors[2].calibration->model == wh::camera_model::mei);
    CHECK(reply.sensors[2].calibration->fy == 51.0);
    CHECK(reply.sensors[2].calibration->xi == 2.2);
    const std::vector<std::string> sensor_keys = world_process->sensor_keys(std::string{ host_id });
    CHECK(reply.sensors[2].key == sensor_keys.at(2));
    CHECK(reply.privileged == std::vector<std::string>{ "ideal_objects" });

    // The model sees the sensors from now on
    const std::span<const model::sensor_info> sensors = seen.context->sensors();
    REQUIRE(sensors.size() == 3);
    CHECK(sensors[0].name == "roof_lidar");
    CHECK(sensors[0].effective_parameters == "preset: hdl64e");
    CHECK(sensors[1].kind == model::sensor_kind::gnss_imu);
    REQUIRE(sensors[2].calibration);
    CHECK(sensors[2].calibration->model == model::camera_model::mei);

    const run_progress progress = executor->progress();
    CHECK(progress.phase == wh::host_phase::loading);
}

TEST_CASE_METHOD(load_fixture, "a model without parameters, and a host without sensors", "[driver_host]")
{
    start();
    const control::load_reply reply = load(setup_text("{ name: plain }", ""));
    INFO(reply.message);
    REQUIRE(reply.status == load_status::ok);
    CHECK(reply.sensors.empty());
    CHECK(reply.privileged == std::vector<std::string>{ "ideal_objects", "world_geometry" });

    // An empty subscription still completes the registration
    CHECK(world_process->registration_requests().back() == "subscribe host-a");
    CHECK(tests::wait_for([&] { return world_process->state() == protocol::world_state::ready; }));
}

TEST_CASE_METHOD(load_fixture, "a model asks the World while it loads", "[driver_host]")
{
    tests::fake_world_options options;
    options.world_info = [this] { return wh::world_info_reply{ .name = "world-0", .run_frame = request().run_frame }; };
    start(std::move(options));
    const control::load_reply reply = load(setup_text("{ name: recording, parameters: { failure: ask_world } }", ""));
    INFO(reply.message);
    REQUIRE(reply.status == load_status::ok);
    const auto requests = world_process->requests();
    REQUIRE(requests.size() == 2);
    for (std::uint32_t i = 0; i < 2; ++i)
    {
        CHECK(requests[i].prefix.host_id == host_id);
        CHECK(requests[i].prefix.step_index == 0);
        CHECK(requests[i].prefix.request_index == i);
    }
}

TEST_CASE_METHOD(load_fixture, "a load that fails before the World is asked", "[driver_host]")
{
    start();

    const auto check = [&](const control::load_reply& reply, const load_status status)
    {
        INFO(reply.message);
        CHECK(reply.status == status);
        CHECK_FALSE(reply.message.empty());
        CHECK(reply.sensors.empty());
        CHECK(service->state() == host_state::connected);
        CHECK(world_process->registration_requests().empty());
        CHECK(destroyed_count() == created_count());
    };

    SECTION("an unknown model")
    {
        const auto reply = load(setup_text("{ name: nobody }"));
        check(reply, load_status::model_not_found);
        CHECK(has_diagnostic(reply, "host.model.name", "'nobody'"));
    }
    SECTION("a parameter out of range")
    {
        const auto reply = load(setup_text("{ name: recording, parameters: { target_speed: 45, extra: 1 } }"));
        check(reply, load_status::invalid_parameters);
        CHECK(has_diagnostic(reply, "host.model.parameters.target_speed", "40"));
        CHECK(has_diagnostic(reply, "host.model.parameters.extra", "", protocol::severity::warning));
        CHECK(created_count() == 0);
    }
    SECTION("a setup that doesn't parse")
    {
        const auto reply = load(std::string{ "avis_world_setup: 1\n" });
        check(reply, load_status::invalid_setup);
        CHECK_FALSE(reply.diagnostics.empty());
    }
    SECTION("two sensors with one name")
    {
        const auto reply = load(setup_text(
            "{ name: recording }",
            "sensors:\n  - { name: a, kind: lidar, model: m }\n  - { name: a, kind: lidar, model: m }\n"));
        check(reply, load_status::invalid_setup);
        CHECK(has_diagnostic(reply, "host.sensors[1].name", "'a'"));
    }
    SECTION("an unknown name in the kind parameters")
    {
        const auto reply = load(setup_text(
            "{ name: recording }",
            "sensors:\n  - { name: a, kind: lidar, model: m, kind_parameters: { encoding: zip, channels: [smell] } }\n"
            "  - { name: b, kind: camera, model: m, kind_parameters: { calibration: { model: mei, fx: lots } } }\n"));
        check(reply, load_status::invalid_setup);
        CHECK(has_diagnostic(reply, "host.sensors[0].kind_parameters.encoding", "float32, quantized16"));
        CHECK(has_diagnostic(reply, "host.sensors[0].kind_parameters.channels", "'smell'"));
        CHECK(has_diagnostic(reply, "host.sensors[1].kind_parameters.calibration.fx", "number"));
    }
    SECTION("no contact mesh")
    {
        control::load_request wanted = request();
        wanted.contact_mesh.clear();
        const auto reply = load(wanted);
        check(reply, load_status::invalid_setup);
        CHECK(has_diagnostic(reply, "host.vehicle.contact_mesh", "no contact mesh"));
    }
    SECTION("a run frame that isn't one, and a pose that isn't finite")
    {
        control::load_request wanted = request();
        wanted.run_frame.anchor_cell = 0;
        wanted.initial_state.pose.position.x() = std::numeric_limits<double>::quiet_NaN();
        const auto reply = load(wanted);
        check(reply, load_status::invalid_setup);
        CHECK(has_diagnostic(reply, "", "level-16"));
        CHECK(has_diagnostic(reply, "", "initial pose"));
    }
    SECTION("a model that fails")
    {
        for (const auto& [failure, text] : { std::pair{ "create_throws", "create threw" },
                                             std::pair{ "create_nothing", "no instance" },
                                             std::pair{ "wrong_parameter", "nowhere" },
                                             std::pair{ "reset_throws", "reset threw" },
                                             std::pair{ "reset_fails", "reset failed" } })
        {
            const auto reply =
                load(setup_text(std::string{ "{ name: recording, parameters: { failure: " } + failure + " } }"));
            check(reply, load_status::load_failed);
            CHECK_THAT(reply.message, ContainsSubstring(text) && ContainsSubstring("'recording'"));
        }
    }

    // The host is as good as new
    CHECK(load(request()).status == load_status::ok);
}

TEST_CASE_METHOD(load_fixture, "unknown parameters warn and pass", "[driver_host]")
{
    start();
    const auto reply = load(setup_text("{ name: recording, parameters: { extra: 1 } }"));
    REQUIRE(reply.status == load_status::ok);
    CHECK(has_diagnostic(reply, "host.model.parameters.extra", "", protocol::severity::warning));
    CHECK_THAT(reply.effective_parameters, ContainsSubstring("extra: 1"));
    CHECK(record().target_speed == 8.0);
}

TEST_CASE_METHOD(load_fixture, "a World that refuses the host", "[driver_host]")
{
    tests::fake_world_options options;
    std::string expected;
    const protocol::diagnostic reason{ .severity = protocol::severity::error,
                                       .path = "host-a.sensors[0].model",
                                       .message = "no such model" };

    SECTION("an incompatible API")
    {
        options.register_refusal = wh::register_status::version_mismatch;
        options.register_diagnostics = { reason };
        expected = "API";
    }
    SECTION("not expected")
    {
        options.register_refusal = wh::register_status::not_expected;
        options.register_diagnostics = { reason };
        expected = "'host-a'";
    }
    SECTION("a bad mesh")
    {
        options.register_refusal = wh::register_status::invalid_mesh;
        options.register_diagnostics = { reason };
        expected = "mesh";
    }
    SECTION("a sensor")
    {
        options.subscribe_refusal = std::vector{ reason };
        expected = "sensors";
    }
    start(std::move(options));
    const auto reply = load(request());
    CHECK(reply.status == load_status::world_refused);
    CHECK_THAT(reply.message, ContainsSubstring(expected) && ContainsSubstring("world-0"));
    CHECK(has_diagnostic(reply, reason.path, reason.message));
    CHECK(reply.sensors.empty());
    CHECK(service->state() == host_state::connected);
    CHECK(created_count() == 1);
    CHECK(destroyed_count() == 1);
}

TEST_CASE_METHOD(load_fixture, "the World's warnings are in the load's reply", "[driver_host]")
{
    tests::fake_world_options options;
    options.register_diagnostics = { { .severity = protocol::severity::warning,
                                       .path = "host-a.vehicle.display_model",
                                       .message = "larger than the contact mesh" } };
    start(std::move(options));
    const auto reply = load(request());
    CHECK(reply.status == load_status::ok);
    CHECK(has_diagnostic(
        reply, "host-a.vehicle.display_model", "larger than the contact mesh", protocol::severity::warning));
}

TEST_CASE_METHOD(load_fixture, "a World that isn't there, or has another run", "[driver_host]")
{
    start();
    control::load_request wanted = request();
    SECTION("no such World")
    {
        wanted.world_id = "world-9";
    }
    SECTION("another vehicle")
    {
        wanted.vehicle_entity += 1;
    }
    const auto reply = load(wanted);
    INFO(reply.message);
    CHECK(reply.status == load_status::load_failed);
    CHECK_FALSE(reply.message.empty());
    CHECK(service->state() == host_state::connected);
    CHECK(destroyed_count() == 1);
}

TEST_CASE_METHOD(load_fixture, "a reload and an unload", "[driver_host]")
{
    start();
    REQUIRE(load(request()).status == load_status::ok);
    const model_record first = record();

    SECTION("a reload is a fresh instance, made when the old one is gone")
    {
        load_world(); // the World's run is new too: it expects the host again
        const auto reply = load(setup_text("{ name: recording, parameters: { target_speed: 3 } }"));
        INFO(reply.message);
        REQUIRE(reply.status == load_status::ok);
        CHECK(created_count() == 2);
        CHECK(destroyed_count() == 1);
        CHECK(alive_at_creation == 0);
        CHECK(record().target_speed == 3.0);
        CHECK(service->state() == host_state::ready);
        CHECK(world_process->registration_requests().size() == 4);
    }

    SECTION("a reload that fails leaves no run")
    {
        CHECK(load(setup_text("{ name: nobody }")).status == load_status::model_not_found);
        CHECK(service->state() == host_state::connected);
        CHECK(destroyed_count() == 1);
    }

    SECTION("unload destroys the model on the step executor; the host stays bound")
    {
        const auto reply = call<control::unload_reply>(
            keys::session_host_rpc(session_id, host_id, keys::host_method::unload), control::unload_request{});
        CHECK(reply.status == protocol::reply_status::ok);
        CHECK(destroyed_count() == 1);
        CHECK(destroyed_on.load() == first.thread);
        CHECK(service->state() == host_state::connected);
        CHECK(service->binding().host_id == host_id);
    }

    SECTION("the process's end destroys it there too")
    {
        service.reset();
        executor.reset();
        CHECK(destroyed_count() == 1);
        CHECK(destroyed_on.load() == first.thread);
    }
}

TEST_CASE_METHOD(load_fixture, "the process ends while the World doesn't answer", "[driver_host]")
{
    tests::fake_world_options options;
    options.answer_subscribe = false;
    start(std::move(options));
    const auto pending = tests::pending_reply::start(workbench(), load_key(), tests::encode_frame(0, request()), 60s);
    REQUIRE(tests::wait_for([&] { return world_process->registration_requests().size() == 2; }));
    CHECK(service->state() == host_state::loading);
    CHECK_FALSE(pending->done());

    // Neither waits for the World's answer
    const auto start_time = std::chrono::steady_clock::now();
    service.reset();
    executor.reset();
    CHECK(std::chrono::steady_clock::now() - start_time < 5s);
    CHECK(destroyed_count() == created_count());
    pending->wait_for(5s);
}

TEST_CASE("a run frame converts for the model, or says why it can't", "[driver_host][unit]")
{
    const auto anchor =
        avis::geo::cell_id::containing({ .latitude_deg = 49.0, .longitude_deg = 8.4 }, avis::geo::anchor_level);
    protocol::run_frame frame{ .anchor_cell = anchor.value(),
                               .origin_wgs84 = { 49.0, 8.4, 110.0 },
                               .datum = { .realisation = 0, .epoch = 2015.0 } };
    const auto converted = from_protocol(frame);
    REQUIRE(converted);
    CHECK(converted->anchor == anchor);
    CHECK(converted->origin_wgs84.latitude_deg == 49.0);
    CHECK(converted->origin_wgs84.height_m == 110.0);
    CHECK(converted->datum.epoch == 2015.0);

    SECTION("a coarser cell")
    {
        frame.anchor_cell = anchor.parent().value();
    }
    SECTION("an unknown datum")
    {
        frame.datum.realisation = 1;
    }
    SECTION("an origin that isn't finite")
    {
        frame.origin_wgs84.y() = std::numeric_limits<double>::infinity();
    }
    CHECK_FALSE(from_protocol(frame).has_value());
}
