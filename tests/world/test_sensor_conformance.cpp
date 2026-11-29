// The sensor models' conformance suite (docs/tasks/19-world.md §19.11, docs/design/05-world.md §8): every built-in
// model, on the synthetic world, gives the same bytes twice, reports what it will deliver for a request it can't
// honour, and has a schema that parses. Then the sensor_producer that runs them: headers, sequences and ranges, no_data
// for a capture that gave nothing, markers, and failures. The GPU models' part is [gpu].

#include "helpers/runtime_fixture.h"
#include "world/gpu_sensors.h"
#include "world/recorded_pack.h"
#include "world/sensor_bench.h"
#include "world/sensors/built_in_models.h"
#include "world/world_store.h"

#include "avis/network/framing.h"
#include "avis/runtime.h"
#include "avis/simulation/parameter_schema.h"
#include "avis/world_asset/world_asset_pack.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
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
    namespace wh = network::protocol::world_host;
    using avis::tests::decoded;
    using avis::tests::sensor_bench;

    sensors::sensor_model_registry built_in_models(const std::optional<sensors::raycast_mesh_gpu>& raycast_mesh = {})
    {
        sensors::sensor_model_registry registry;
        REQUIRE(sensors::add_built_in_models(registry, raycast_mesh, { AVIS_TEST_DATASET_DIRECTORY }).has_value());
        return registry;
    }

    bool needs_gpu(const wh::sensor_model_info& info)
    {
        return info.name == "raycast_mesh";
    }

    wh::sensor_subscription subscription(const wh::sensor_model_info& info, std::string name = "sensor")
    {
        return { .name = std::move(name),
                 .kind = info.kind,
                 .model = info.name,
                 .pose_binding = info.pose_bindings.at(0),
                 .kind_parameters = wh::default_kind_parameters(info.kind) };
    }

    // Driving east at 5 m/s
    protocol::vehicle_state driving(const sensor_bench& bench, const std::uint64_t step)
    {
        protocol::vehicle_state vehicle;
        vehicle.pose.position = bench.road() + Eigen::Vector3d{ 0.1 * static_cast<double>(step), 0.0, 0.0 };
        vehicle.linear_velocity = { 5.0, 0.0, 0.0 };
        vehicle.speed = 5.0;
        return vehicle;
    }

    runtime_configuration conformance_runtime_configuration()
    {
        runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 4;
        return configuration;
    }

    // The bench with the whole synthetic world active
    class conformance_fixture
    {
    protected:
        explicit conformance_fixture(const bool gpu = false) :
            runtime_{ conformance_runtime_configuration() },
            gpu_{ gpu ? std::make_unique<avis::tests::gpu_sensors>() : nullptr },
            models_{ gpu ? built_in_models(gpu_->raycast_mesh()) : built_in_models() }
        {
            avis::tests::play_straight_drive(bench_);
            if (gpu_)
            {
                bench_.gpu = [this](const wired_run& run) { return gpu_->scene(run); };
            }
            auto created = world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
            REQUIRE(created.has_value());
            store_ = std::move(*created);
            auto pack =
                world_asset::world_asset_pack::open(std::filesystem::path{ AVIS_TEST_WORLDS_DIRECTORY } / "synthetic");
            REQUIRE(pack.has_value());
            store_->open(std::move(*pack), bench_.frame());
            store_->set_active_radius(100.0);
            const std::vector<active_centre> centres{ { .position = bench_.road() } };
            std::promise<result<void>> done;
            store_->ensure_active(centres, [&done](result<void> outcome) { done.set_value(std::move(outcome)); });
            REQUIRE(done.get_future().get().has_value());
            bench_.active_tiles = store_->active();
        }

        // The bytes of `steps` steps' samples
        std::vector<std::vector<std::byte>> samples(const std::uint64_t steps)
        {
            auto producer = bench_.producer();
            REQUIRE(producer.has_value());
            std::vector<std::vector<std::byte>> bytes;
            for (std::uint64_t k = 0; k < steps; ++k)
            {
                auto step = (*producer)->produce(bench_.state(k, driving(bench_, k)));
                REQUIRE(step.has_value());
                for (const produced_sample& sample : step->samples)
                {
                    bytes.emplace_back(sample.frame.span().begin(), sample.frame.span().end());
                }
            }
            return bytes;
        }

        void check(const wh::sensor_model_info& info);

        avis::runtime runtime_;
        std::unique_ptr<avis::tests::gpu_sensors> gpu_;
        sensors::sensor_model_registry models_;
        sensor_bench bench_{ models_ };
        std::unique_ptr<world_store> store_;
    };

    class gpu_conformance_fixture : public conformance_fixture
    {
    protected:
        gpu_conformance_fixture() : conformance_fixture{ true } {}
    };

    // ---- A model that does what a test says

    using script = std::function<result<sensors::sensor_output>(const sensors::sensor_capture& capture)>;

    class scripted_model final : public sensors::cpu_sensor_model
    {
    public:
        explicit scripted_model(script script) : script_{ std::move(script) } {}

        result<sensors::sensor_output> produce(const sensors::sensor_capture& capture) override
        {
            return script_(capture);
        }

    private:
        script script_;
    };

    class never_recording_model final : public sensors::gpu_sensor_model
    {
    public:
        result<void> record_gpu_work(const sensors::sensor_capture&, const sensors::sensor_pass&) override
        {
            return {};
        }

        result<sensors::sensor_output> finish(const sensors::sensor_capture&) override
        {
            return sensors::sensor_output{};
        }
    };

    sensors::sensor_model_descriptor scripted(const std::string& name, const wh::sensor_kind kind, script script)
    {
        sensors::sensor_model_descriptor descriptor;
        descriptor.info = { .name = name,
                            .version = "1",
                            .kind = kind,
                            .pose_bindings = { wh::pose_binding::vehicle, wh::pose_binding::world },
                            .default_rate_hz = 50.0F };
        descriptor.create = [script =
                                 std::move(script)](const sensors::sensor_creation&) -> result<sensors::sensor_model>
        {
            std::unique_ptr<sensors::cpu_sensor_model> model = std::make_unique<scripted_model>(script);
            return sensors::sensor_model{ std::move(model) };
        };
        return descriptor;
    }

    sensors::sensor_output navigation()
    {
        sensors::sensor_output output;
        output.payload = wh::gnss_imu_record{};
        return output;
    }

    void conformance_fixture::check(const wh::sensor_model_info& info)
    {
        DYNAMIC_SECTION(info.name << ": its catalogue entry is complete and its schema parses")
        {
            CHECK_FALSE(info.version.empty());
            CHECK_FALSE(info.pose_bindings.empty());
            CHECK(info.default_rate_hz > 0.0F);
            CHECK(simulation::parse_parameter_schema(info.parameters_schema).has_value());
            CHECK(models_.find(info.name)->descriptor.create);
        }
        DYNAMIC_SECTION(info.name << ": the same inputs give the same bytes twice")
        {
            (void)bench_.subscribe({ subscription(info) });
            const auto first = samples(10);
            CHECK(first.size() > 0);
            CHECK(first == samples(10));

            // A sample depends on no other subscription
            (void)bench_.subscribe({ subscription(info), subscription(info, "another") });
            const auto both = samples(10);
            REQUIRE(both.size() == 2 * first.size());
            for (std::size_t i = 0; i < first.size(); ++i)
            {
                CHECK(both[2 * i] == first[i]);
            }
        }
        DYNAMIC_SECTION(info.name << ": what it will deliver is reported")
        {
            wh::sensor_subscription request = subscription(info);
            request.rate_hz = 1e6F;
            request.parameters = "not_a_parameter: 1\n";
            const subscription_outcome outcome = bench_.subscribe({ request });
            const wh::subscribed_sensor& sensor = outcome.reply.sensors.at(0);
            CHECK_THAT(sensor.effective_parameters, ContainsSubstring("rate_hz: 50\n"));
            CHECK(
                std::ranges::count(sensor.diagnostics, protocol::severity::warning, &protocol::diagnostic::severity) >=
                2);
            // It's created from what it reported
            CHECK(bench_.producer().has_value());
        }
        DYNAMIC_SECTION(info.name << ": every capture due is published, at its step and pose")
        {
            wh::sensor_subscription request = subscription(info);
            request.rate_hz = 10.0F;
            request.mount.position = { 1.0, 0.0, 1.5 };
            (void)bench_.subscribe({ request });
            auto producer = bench_.producer();
            REQUIRE(producer.has_value());
            std::uint64_t sequence = 0;
            for (std::uint64_t k = 0; k < 11; ++k)
            {
                auto step = (*producer)->produce(bench_.state(k, driving(bench_, k)));
                REQUIRE(step.has_value());
                const bool is_due = k % 5 == 0;
                CHECK(step->samples.size() == (is_due ? 1 : 0));
                REQUIRE(step->ranges.size() == 1);
                CHECK(
                    step->ranges[0] == std::vector{ wh::sensor_range{
                                           .sensor_id = 0, .first = sequence, .end = sequence + (is_due ? 1 : 0) } });
                sequence += is_due ? 1 : 0;
            }
        }
    }
} // namespace

TEST_CASE_METHOD(conformance_fixture, "Every CPU sensor model conforms", "[world][unit]")
{
    const std::vector<wh::sensor_model_info> catalogue = models_.catalogue();
    REQUIRE_FALSE(catalogue.empty());
    for (const wh::sensor_model_info& info : catalogue)
    {
        if (!needs_gpu(info))
        {
            check(info);
        }
    }
    // Advertised without a GPU, but a run can't have it
    (void)bench_.subscribe({ subscription(models_.find("raycast_mesh")->descriptor.info) });
    const auto producer = bench_.producer();
    REQUIRE_FALSE(producer.has_value());
    CHECK_THAT(producer.error().message, ContainsSubstring("needs a GPU with DXR 1.1"));
}

TEST_CASE_METHOD(gpu_conformance_fixture, "Every GPU sensor model conforms", "[world][gpu]")
{
    for (const wh::sensor_model_info& info : models_.catalogue())
    {
        if (needs_gpu(info))
        {
            check(info);
        }
    }
}

TEST_CASE("The sensor producer fills headers and poses", "[world][unit]")
{
    std::vector<geo::rigid_transform> poses;
    std::vector<bool> had_previous;
    sensors::sensor_model_registry models;
    REQUIRE(models
                .add(scripted(
                    "nav",
                    wh::sensor_kind::gnss_imu,
                    [&](const sensors::sensor_capture& capture)
                    {
                        poses.push_back(capture.pose);
                        had_previous.push_back(
                            capture.previous != nullptr &&
                            capture.previous->step_index + 1 == capture.state.step_index);
                        return navigation();
                    }))
                .has_value());
    sensor_bench bench{ models };
    wh::sensor_subscription on_vehicle = subscription(models.catalogue()[0], "on_vehicle");
    on_vehicle.mount.position = { 2.0, 0.0, 1.0 };
    wh::sensor_subscription in_world = subscription(models.catalogue()[0], "in_world");
    in_world.pose_binding = wh::pose_binding::world;
    in_world.mount.position = { 7.0, 8.0, 9.0 };
    in_world.rate_hz = 25.0F;
    const subscription_outcome outcome = bench.subscribe({ on_vehicle, in_world });
    auto producer = bench.producer();
    REQUIRE(producer.has_value());

    protocol::vehicle_state vehicle;
    vehicle.pose.position = { 100.0, 50.0, 0.0 };
    vehicle.pose.orientation = Eigen::AngleAxisf{ 1.5707964F, Eigen::Vector3f::UnitZ() };
    auto step = (*producer)->produce(bench.state(0, vehicle));
    REQUIRE(step.has_value());
    REQUIRE(step->samples.size() == 2);
    const auto first = decoded<wh::gnss_imu_record>(step->samples[0]);
    const auto second = decoded<wh::gnss_imu_record>(step->samples[1]);
    CHECK(step->samples[0].key == outcome.sensors[0].key);
    CHECK(step->samples[1].key == outcome.sensors[1].key);
    CHECK(first.header.sensor_id == 0);
    CHECK(second.header.sensor_id == 1);
    CHECK(first.header.model == "nav");
    CHECK(first.header.sensor_pose.position.isApprox(Eigen::Vector3d{ 100.0, 52.0, 1.0 }, 1e-6));
    CHECK(second.header.sensor_pose.position == Eigen::Vector3d{ 7.0, 8.0, 9.0 });
    CHECK(poses[0].translation == first.header.sensor_pose.position);

    // Step 1: only the 50 Hz sensor
    step = (*producer)->produce(bench.state(1, vehicle));
    REQUIRE(step.has_value());
    REQUIRE(step->samples.size() == 1);
    const auto third = decoded<wh::gnss_imu_record>(step->samples[0]);
    CHECK(third.header.step_index == 1);
    CHECK(third.header.capture_time_ns == avis::tests::bench_step_ns);
    CHECK(step->ranges[0][0] == wh::sensor_range{ .sensor_id = 0, .first = 1, .end = 2 });
    CHECK(step->ranges[0][1] == wh::sensor_range{ .sensor_id = 1, .first = 1, .end = 1 });
    CHECK(had_previous == std::vector{ false, false, true });
}

TEST_CASE("A capture that gives nothing is published as no_data", "[world][unit]")
{
    const auto kind = GENERATE(wh::sensor_kind::camera, wh::sensor_kind::lidar, wh::sensor_kind::gnss_imu);
    sensors::sensor_model_registry models;
    REQUIRE(models.add(scripted("empty", kind, [](const sensors::sensor_capture&) { return sensors::sensor_output{}; }))
                .has_value());
    sensor_bench bench{ models };
    (void)bench.subscribe({ subscription(models.catalogue()[0]) });
    auto producer = bench.producer();
    REQUIRE(producer.has_value());
    for (std::uint64_t k = 0; k < 3; ++k)
    {
        auto step = (*producer)->produce(bench.state(k, {}));
        REQUIRE(step.has_value());
        REQUIRE(step->samples.size() == 1);
        const wh::sensor_sample_header header =
            kind == wh::sensor_kind::camera ? decoded<wh::camera_image>(step->samples[0]).header :
            kind == wh::sensor_kind::lidar  ? decoded<wh::lidar_points>(step->samples[0]).header :
                                              decoded<wh::gnss_imu_record>(step->samples[0]).header;
        CHECK(header.status == wh::sample_status::no_data);
        CHECK(step->ranges[0][0] == wh::sensor_range{ .sensor_id = 0, .first = k, .end = k + 1 });
        // One marker, when it starts
        CHECK(step->events.size() == (k == 0 ? 1 : 0));
        if (k == 0)
        {
            CHECK(step->events[0].kind == protocol::timeline_event_kind::sensor_no_data);
            CHECK(step->events[0].name == "sensor");
            CHECK(step->events[0].host_id == "host-a");
        }
    }
}

TEST_CASE("Degraded samples and warnings are markers, and failures move nothing", "[world][unit]")
{
    bool fail = false;
    sensors::sensor_model_registry models;
    REQUIRE(models
                .add(scripted(
                    "nav",
                    wh::sensor_kind::gnss_imu,
                    [&](const sensors::sensor_capture& capture) -> result<sensors::sensor_output>
                    {
                        if (fail)
                        {
                            return std::unexpected{ make_error(generic_error_kind::logic_error, "broken") };
                        }
                        sensors::sensor_output output = navigation();
                        if (capture.state.step_index == 1)
                        {
                            output.status = wh::sample_status::degraded;
                            output.status_message = "off the recording";
                            output.warnings = { "odd" };
                        }
                        return output;
                    }))
                .has_value());
    REQUIRE(
        models
            .add(scripted("wrong", wh::sensor_kind::lidar, [](const sensors::sensor_capture&) { return navigation(); }))
            .has_value());
    sensors::sensor_model_descriptor gpu = scripted("gpu", wh::sensor_kind::lidar, {});
    gpu.create = [](const sensors::sensor_creation&) -> result<sensors::sensor_model>
    {
        std::unique_ptr<sensors::gpu_sensor_model> model = std::make_unique<never_recording_model>();
        return sensors::sensor_model{ std::move(model) };
    };
    REQUIRE(models.add(std::move(gpu)).has_value());
    sensors::sensor_model_descriptor catalogue_only = scripted("catalogue_only", wh::sensor_kind::lidar, {});
    catalogue_only.create = nullptr;
    REQUIRE(models.add(std::move(catalogue_only)).has_value());

    sensor_bench bench{ models };
    (void)bench.subscribe({ subscription(models.find("nav")->descriptor.info) });
    auto producer = bench.producer();
    REQUIRE(producer.has_value());
    CHECK((*producer)->produce(bench.state(0, {}))->events.empty());
    auto step = (*producer)->produce(bench.state(1, {}));
    REQUIRE(step.has_value());
    REQUIRE(step->events.size() == 2);
    CHECK(step->events[0].kind == protocol::timeline_event_kind::sensor_degraded);
    CHECK_THAT(step->events[0].message, ContainsSubstring("off the recording"));
    CHECK(step->events[1].kind == protocol::timeline_event_kind::warning);
    CHECK_THAT(step->events[1].message, ContainsSubstring("odd"));
    CHECK(decoded<wh::gnss_imu_record>(step->samples[0]).header.status == wh::sample_status::degraded);

    fail = true;
    const auto failed = (*producer)->produce(bench.state(2, {}));
    REQUIRE_FALSE(failed.has_value());
    CHECK_THAT(failed.error().message, ContainsSubstring("host-a") && ContainsSubstring("broken"));
    fail = false;
    step = (*producer)->produce(bench.state(2, {}));
    REQUIRE(step.has_value());
    CHECK(step->ranges[0][0] == wh::sensor_range{ .sensor_id = 0, .first = 2, .end = 3 });

    // A payload of another kind than the sensor's
    (void)bench.subscribe({ subscription(models.find("wrong")->descriptor.info) });
    producer = bench.producer();
    REQUIRE(producer.has_value());
    CHECK_FALSE((*producer)->produce(bench.state(0, {})).has_value());

    for (const std::string name : { "gpu", "catalogue_only" })
    {
        CAPTURE(name);
        (void)bench.subscribe({ subscription(models.find(name)->descriptor.info) });
        CHECK_FALSE(bench.producer().has_value());
    }
}

TEST_CASE("A model's resolve says what a subscription will deliver", "[world][unit]")
{
    sensors::sensor_model_registry models;
    std::string created_from;
    sensors::sensor_model_descriptor camera = scripted(
        "camera", wh::sensor_kind::camera, [](const sensors::sensor_capture&) { return sensors::sensor_output{}; });
    camera.resolve = [](const wh::kind_parameters&, const std::string_view, const world_asset::manifest&)
    {
        return sensors::effective_sensor{ .parameters = "quality: low\n",
                                          .calibration = wh::camera_calibration{ .width = 640, .height = 480 },
                                          .warnings = { "delivers 640 × 480" } };
    };
    REQUIRE(models.add(std::move(camera)).has_value());
    sensor_bench bench{ models };
    wh::sensor_subscription request = subscription(models.catalogue()[0]);
    request.kind_parameters = wh::camera_kind_parameters{ .width = 9999, .height = 9999 };
    const subscription_outcome outcome = bench.subscribe({ request });
    const wh::subscribed_sensor& sensor = outcome.reply.sensors.at(0);
    CHECK_THAT(sensor.effective_parameters, ContainsSubstring("  quality: low"));
    REQUIRE(sensor.calibration.has_value());
    CHECK(sensor.calibration->width == 640);
    REQUIRE(outcome.sensors[0].calibration.has_value()); // what the World publishes (05 §9)
    CHECK(outcome.sensors[0].calibration->width == 640);
    REQUIRE(sensor.diagnostics.size() == 1);
    CHECK(sensor.diagnostics[0].severity == protocol::severity::warning);
    CHECK_THAT(sensor.diagnostics[0].message, ContainsSubstring("640"));
    CHECK_THAT(outcome.sensors[0].parameters, ContainsSubstring("quality: low"));
}
