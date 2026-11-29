// The lockstep samples over Zenoh (docs/tasks/19-world.md §19.13, docs/design/02a-world-host-protocol.md §5, §3.5): on
// loopback sessions, with and without shared memory, a 10 Hz lidar of a run at 20 ms steps publishes on every fifth
// step and its ranges match the samples received; a retry, and a resume of a pending observe, publish the same samples
// with the same sequences. The lidar is recorded_frames, so the test needs no GPU.

#include "helpers/network_fixture.h"
#include "helpers/temporary_directory.h"
#include "world/recorded_pack.h"
#include "world/recording_scene_sink.h"
#include "world/routes.h"
#include "world/sensors/built_in_models.h"
#include "world/sensors/sample_publisher.h"
#include "world/sensors/sensor_producer.h"
#include "world/step_executor.h"
#include "world/synthetic_world.h"
#include "world/world_store.h"

#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"
#include "avis/runtime.h"
#include "avis/scene/assets/asset_cache.h"

// White-box: how many payloads went through shared memory
#include "avis/network/shared_memory.h"
#include "avis/network/zenoh_glue.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cstdint>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;

namespace
{
    namespace protocol = network::protocol;
    namespace control = network::protocol::world;
    namespace wh = network::protocol::world_host;
    using avis::tests::fake_host_channel;

    constexpr std::string_view session = "0123456789abcdef";
    constexpr std::int64_t dt_ns = avis::tests::synthetic_step_ns;

    runtime_configuration publishing_runtime_configuration()
    {
        runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 4; // the store's two loaders, the executor, and one to spare
        return configuration;
    }

    // What a host's subscriber receives, in order
    class received_samples
    {
    public:
        void add(const std::span<const std::byte> payload)
        {
            const std::scoped_lock lock{ mutex_ };
            frames_.emplace_back(payload.begin(), payload.end());
        }

        std::vector<std::vector<std::byte>> frames() const
        {
            const std::scoped_lock lock{ mutex_ };
            return frames_;
        }

        bool wait_for_count(const std::size_t count) const
        {
            return avis::tests::wait_for([&] { return frames().size() >= count; });
        }

    private:
        mutable std::mutex mutex_;
        std::vector<std::vector<std::byte>> frames_;
    };

    // A run on the synthetic world whose main drive has a recorded lidar, its host driving as recorded, its samples
    // published to a host's session
    class publishing_fixture : public avis::tests::network_fixture
    {
    protected:
        publishing_fixture() : network_fixture{ publishing_runtime_configuration() } {}

        ~publishing_fixture()
        {
            subscriber_.reset();
            executor_.reset();
            store_.reset();
            cache_.reset();
        }

        void start(const bool shared_memory)
        {
            open_sessions(
                1,
                1,
                [&](const avis::tests::loopback_role role, std::size_t, network::session_configuration& configuration)
                {
                    configuration.shared_memory.enabled =
                        shared_memory && role != avis::tests::loopback_role::workbench;
                    configuration.shared_memory.provider_size = std::size_t{ 16 } << 20;
                });

            const world_asset::manifest manifest = avis::tests::synthetic_manifest();
            std::vector<avis::tests::recorded_sweep> sweeps;
            for (int i = 0; i < 20; ++i)
            {
                dataset::lidar_sweep sweep;
                for (int p = 0; p < 2'000; ++p)
                {
                    sweep.positions.emplace_back(static_cast<float>(i), static_cast<float>(p) * 0.01F, 1.0F);
                }
                sweeps.push_back({ manifest.main_drive().window.start_ns + i * 100'000'000LL, std::move(sweep) });
            }
            avis::tests::write_recording(directory_.path(), manifest.main_drive().recording_id, { "roof" }, sweeps);
            REQUIRE(sensors::add_built_in_models(models_, {}, { directory_.path() }).has_value());

            auto store = world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
            REQUIRE(store.has_value());
            store_ = std::move(*store);
            cache_ = std::make_unique<scene::asset_cache>(avis::runtime::io_context());
            auto executor = step_executor::create(
                avis::runtime::thread_pool(),
                *store_,
                *store_,
                models_,
                *cache_,
                wiring_,
                { .world_id = "world-0",
                  .worlds = { { .world_id = "synthetic", .directory = avis::tests::synthetic_directory() } },
                  .gpu_supported = true,
                  .mesh_directory = directory_.path() / "vehicles" });
            REQUIRE(executor.has_value());
            executor_ = std::move(*executor);

            auto subscriber = host().declare_subscriber(
                std::format("avis/{}/world/world-0/sensor/host-a/*", session),
                [this](const network::message_view& sample) { received_.add(sample.payload()); });
            REQUIRE(subscriber.has_value());
            subscriber_.emplace(std::move(*subscriber));
            avis::tests::wait_until_declarations_arrive(host(), world());

            load();
        }

        using operation = void (step_executor::*)(control::step_request, run_executor::step_completion);

        control::step_result run(const operation op, const std::uint64_t k)
        {
            std::promise<control::step_result> stepped;
            (executor_.get()->*op)(
                { .step_index = k, .simulation_time_ns = static_cast<std::int64_t>(k) * dt_ns, .delta_time_ns = dt_ns },
                [&stepped](control::step_result result) { stepped.set_value(std::move(result)); });
            return stepped.get_future().get();
        }

        control::step_result step(const std::uint64_t k)
        {
            return run(&step_executor::step, k);
        }

        avis::tests::temporary_directory directory_;
        sensors::sensor_model_registry models_;
        std::unique_ptr<world_store> store_;
        std::unique_ptr<scene::asset_cache> cache_;
        avis::tests::recording_scene_sink sink_;
        avis::tests::fake_step_wiring wiring_{ sink_ };
        std::function<void(fake_host_channel& channel)> script_; // set before start()
        std::unique_ptr<step_executor> executor_;
        received_samples received_;
        std::optional<network::subscriber> subscriber_;

    private:
        void load()
        {
            std::promise<control::load_reply> replied;
            executor_->load(
                std::string{ session },
                avis::tests::synthetic_load_request(
                    { avis::tests::synthetic_host("host-a", 0, "recorded_start") },
                    avis::tests::synthetic_setup_text(
                        "  - { name: recorded_start, on_route: recorded_drive, at: 0m }\n")),
                [&replied](control::load_reply reply) { replied.set_value(std::move(reply)); });
            REQUIRE(replied.get_future().get().status == control::load_status::ok);
            REQUIRE(
                executor_
                    ->register_vehicle(
                        { .host_id = "host-a",
                          .world_host_api_major = network::world_host_api.major,
                          .world_host_api_minor = network::world_host_api.minor,
                          .contact_mesh = avis::tests::car_contact_mesh() })
                    .status == wh::register_status::ok);
            wh::sensor_subscription lidar{ .name = "roof",
                                           .kind = wh::sensor_kind::lidar,
                                           .model = "recorded_frames",
                                           .rate_hz = 10.0F,
                                           .kind_parameters = wh::lidar_kind_parameters{} };
            lidar.mount.position = { 0.0, 0.0, 1.8 };
            REQUIRE(
                executor_->subscribe({ .host_id = "host-a", .sensors = { std::move(lidar) } }).status ==
                wh::subscribe_status::ok);
            REQUIRE(executor_->wait_first_active_set().has_value());

            const run_summary summary = *executor_->summary();
            wiring_.on_channel = [this,
                                  initial = summary.hosts[0].initial_state,
                                  timed = make_run_route(avis::tests::synthetic_drive(), summary.frame, 0).route.timed,
                                  start = avis::tests::synthetic_manifest().main_drive().window.start_ns](
                                     std::size_t, fake_host_channel& channel)
            {
                channel.set_drive(
                    [=](const std::uint64_t k, const std::int64_t t_ns)
                    {
                        protocol::vehicle_state state = initial;
                        if (k > 0)
                        {
                            const auto pose = world_asset::pose_at(timed, start + t_ns);
                            REQUIRE(pose.has_value());
                            state.simulation_time_ns = t_ns;
                            state.pose = { .position = pose->translation,
                                           .orientation = pose->rotation.cast<float>().normalized() };
                            state.linear_velocity = { 8.0, 0.0, 0.0 };
                            state.speed = 8.0;
                        }
                        return state;
                    });
                if (script_)
                {
                    script_(channel);
                }
            };
            wiring_.sensors = [this](const wired_run& run) -> std::unique_ptr<sensor_stage>
            {
                auto producer = sensors::sensor_producer::create(models_, run);
                REQUIRE(producer.has_value());
                return std::move(*producer);
            };
            wiring_.samples = [this](const wired_run& run) -> std::unique_ptr<sample_sink>
            {
                auto publisher = sensors::sample_publisher::create(world(), run);
                REQUIRE(publisher.has_value());
                return std::move(*publisher);
            };
        }
    };

    std::uint64_t allocated_in_shared_memory()
    {
        return network::detail::shared_memory_statistics().allocated.load();
    }
} // namespace

TEST_CASE_METHOD(publishing_fixture, "A lidar's ranges match the samples a host receives", "[world]")
{
    const bool shared_memory = GENERATE(false, true);
    CAPTURE(shared_memory);
    if (shared_memory && !network::detail::zenoh_has_shared_memory)
    {
        SKIP("the vendored zenoh-c was built without shared memory");
    }
    start(shared_memory);
    const std::uint64_t allocated_before = allocated_in_shared_memory();

    std::uint64_t next = 0;
    for (std::uint64_t k = 0; k <= 10; ++k)
    {
        CAPTURE(k);
        const control::step_result result = step(k);
        REQUIRE(result.status == control::step_status::ok);
        REQUIRE(result.sensor_ranges.size() == 1);
        const bool captures = k % 5 == 0;
        CHECK(result.sensor_ranges[0].first == next);
        CHECK(result.sensor_ranges[0].end == next + (captures ? 1 : 0));
        next = result.sensor_ranges[0].end;
        REQUIRE(received_.wait_for_count(next));
        const auto frames = received_.frames();
        REQUIRE(frames.size() == next);
        if (captures)
        {
            const auto sample = network::decode_message<wh::lidar_points>(frames.back());
            REQUIRE(sample.has_value());
            CHECK(sample->first.sequence == next - 1);
            CHECK(sample->second.header.step_index == k);
            INFO(sample->second.header.status_message);
            CHECK(sample->second.header.status == wh::sample_status::ok);
            CHECK(sample->second.point_count == 2'000);
        }
    }
    CHECK(next == 3);
    CHECK(allocated_in_shared_memory() - allocated_before == (shared_memory ? 3 : 0));

    // A retry: the same bytes, the same sequence, nothing else
    const auto before = received_.frames();
    REQUIRE(run(&step_executor::replay, 10).status == control::step_status::ok);
    REQUIRE(received_.wait_for_count(4));
    REQUIRE(received_.frames().size() == 4);
    CHECK(received_.frames().back() == before.back());
    // and the next capture goes on from there
    for (std::uint64_t k = 11; k <= 15; ++k)
    {
        REQUIRE(step(k).status == control::step_status::ok);
    }
    REQUIRE(received_.wait_for_count(5));
    const auto header = network::decode_header(received_.frames().back());
    REQUIRE(header.has_value());
    CHECK(header->sequence == 3);
}

TEST_CASE_METHOD(publishing_fixture, "A resumed observe publishes its samples again", "[world]")
{
    script_ = [](fake_host_channel& channel)
    {
        channel.script(
            wh::host_phase::observe,
            5,
            { .outcome = world::phase_outcome{ .kind = world::phase_outcome_kind::unresponsive,
                                               .message = "host-a silent for 5000 ms in observe 5" } });
    };
    start(false);
    for (std::uint64_t k = 0; k < 5; ++k)
    {
        REQUIRE(step(k).status == control::step_status::ok);
    }
    CHECK(step(5).status == control::step_status::host_unresponsive);
    REQUIRE(received_.wait_for_count(2));
    REQUIRE(run(&step_executor::resume, 5).status == control::step_status::ok);
    REQUIRE(received_.wait_for_count(3));
    const auto frames = received_.frames();
    REQUIRE(frames.size() == 3);
    CHECK(frames[2] == frames[1]);
    CHECK(frames[1] != frames[0]);
}

TEST_CASE_METHOD(publishing_fixture, "A sample of no sensor of the run is dropped", "[world]")
{
    open_sessions();
    auto publisher = sensors::sample_publisher::create(world(), wired_run{});
    REQUIRE(publisher.has_value());
    const std::vector<std::byte> frame(8);
    (*publisher)->publish("avis/0123456789abcdef/world/world-0/sensor/host-a/0", frame);

    // A key that makes no publisher
    const std::vector<run_sensor> bad{ { .name = "bad", .key = "not//a key" } };
    const std::vector<wired_host> hosts{ { .sensors = bad } };
    CHECK_FALSE(sensors::sample_publisher::create(world(), wired_run{ .hosts = hosts }).has_value());
}

TEST_CASE("An image is raw for a local host and qoi across a LAN where it can be", "[world][unit]")
{
    using wh::image_encoding;
    using wh::pixel_format;
    for (const pixel_format format : { pixel_format::rgb8,
                                       pixel_format::rgba8,
                                       pixel_format::gray8,
                                       pixel_format::depth_f32,
                                       pixel_format::label_u16 })
    {
        CHECK(sensors::image_encoding_for(true, format) == image_encoding::raw);
        const bool has_qoi = format == pixel_format::rgb8 || format == pixel_format::rgba8;
        CHECK(sensors::image_encoding_for(false, format) == (has_qoi ? image_encoding::qoi : image_encoding::raw));
    }
}
