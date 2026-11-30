// The World's start-up and service (docs/tasks/19-world.md §19.2, §19.3): the gpu_report describe sends, gpu.adapter's
// resolution, world_root starting and stopping on the development GPU and on WARP with its shaders; then the service
// on loopback sessions with a scripted executor: describe in every state, the binding, every row of 02 §7.1's table,
// and the world_status heartbeat.

#include "helpers/fake_support.h"
#include "helpers/log_capture.h"
#include "helpers/network_fixture.h"
#include "helpers/network_ports.h"
#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"
#include "world/run_executor.h"
#include "world/world_configuration.h"
#include "world/world_root.h"
#include "world/world_service.h"

#include "avis/io/error.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/diagnostics.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/rhi/error.h"
#include "avis/rhi/render_hardware_interface.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace avis::world;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;
namespace protocol = avis::network::protocol::world;

namespace
{
    // Without multicast scouting, so a test's World isn't seen on the network
    world_root_options test_options()
    {
        avis::network::session_configuration zenoh;
        zenoh.scouting.multicast_enabled = false;
        zenoh.scouting.autoconnect = std::vector<std::string>{};
        return { .shader_directory = AVIS_TEST_WORLD_SHADER_DIRECTORY, .debug_layer = true, .zenoh = zenoh };
    }

    // A runtime with room for world_root's long-running threads: the service, the step executor, two request threads,
    // the diagnostics, the world store's two loaders and the GPU completion thread
    avis::runtime_configuration root_runtime_configuration()
    {
        avis::runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 8;
        return configuration;
    }

    class root_fixture : public avis::tests::runtime_fixture
    {
    protected:
        root_fixture() : runtime_fixture{ root_runtime_configuration() } {}
    };

    class root_network_fixture : public avis::tests::network_fixture
    {
    protected:
        root_network_fixture() : network_fixture{ root_runtime_configuration() } {}
    };

    // The "rhi" logger's errors and warnings (a D3D12 validation message included) while a world_root lives and dies
    std::vector<std::string> problems(const avis::tests::log_capture& capture)
    {
        std::vector<std::string> found;
        for (const std::string& line : capture.lines())
        {
            if (line.starts_with("[error]") || line.starts_with("[critical]"))
            {
                found.push_back(line);
            }
        }
        return found;
    }

    std::optional<avis::rhi::adapter_description> warp()
    {
        const auto adapters = avis::rhi::enumerate_adapters(true);
        if (!adapters)
        {
            return std::nullopt;
        }
        const auto found = std::ranges::find_if(
            *adapters, [](const avis::rhi::adapter_description& adapter) { return adapter.software_adapter; });
        return found == adapters->end() ? std::nullopt : std::optional{ *found };
    }

    const std::vector<avis::rhi::adapter_description> listed_adapters{
        { .name = "NVIDIA GeForce RTX 4080", .luid = { .low = 0x1a2b3, .high = 0 } },
        { .name = "AMD Radeon RX 7900", .luid = { .low = 0x55, .high = 1 } },
        { .name = "Microsoft Basic Render Driver", .luid = { .low = 0x99, .high = 0 }, .software_adapter = true },
    };
} // namespace

TEST_CASE("the gpu report says which of the World's features the GPU has", "[world][unit]")
{
    avis::rhi::hardware_capabilities capabilities;
    capabilities.adapter_name = "Some GPU";

    SECTION("DXR 1.1: every feature")
    {
        capabilities.raytracing = avis::rhi::raytracing_tier::tier_1_1;
        const gpu_report report = make_gpu_report(capabilities);
        CHECK(report.features_ok());
        CHECK(report.missing.empty());
        const protocol::gpu_info info = report.to_protocol();
        CHECK(info.adapter_name == "Some GPU");
        CHECK(info.supported());
    }

    SECTION("without DXR 1.1 the report names what's missing")
    {
        for (const auto tier : { avis::rhi::raytracing_tier::none, avis::rhi::raytracing_tier::tier_1_0 })
        {
            capabilities.raytracing = tier;
            const gpu_report report = make_gpu_report(capabilities);
            CHECK_FALSE(report.features_ok());
            CHECK_FALSE(report.to_protocol().supported());
            CHECK(
                report.features == (protocol::gpu_features::shader_model_6_6 | protocol::gpu_features::bindless_tier_3 |
                                    protocol::gpu_features::enhanced_barriers));
            REQUIRE(report.missing.size() == 1);
            CHECK_THAT(report.missing[0], StartsWith("DXR 1.1 (ray tracing tier 1.1): the adapter has "));
            CHECK_THAT(report.missing[0], ContainsSubstring(std::string{ avis::rhi::to_string(tier) }));
        }
    }

    SECTION("no adapter passed the capability gate")
    {
        const gpu_report report = make_gpu_report(
            avis::rhi::make_error(avis::rhi::error_kind::unsupported_hardware, "no adapter has enhanced barriers"));
        CHECK(report.adapter_name.empty());
        CHECK(report.features == protocol::gpu_features::none);
        REQUIRE(report.missing.size() == 1);
        CHECK_THAT(report.missing[0], ContainsSubstring("no adapter has enhanced barriers"));
    }
}

TEST_CASE("gpu.adapter resolves to an adapter configuration", "[world][unit]")
{
    const auto automatic = resolve_adapter("auto", listed_adapters);
    REQUIRE(automatic);
    CHECK_FALSE(automatic->adapter);
    CHECK(automatic->preference == avis::rhi::adapter_preference::prefer_raytracing);
    CHECK_FALSE(automatic->allow_software_adapter);

    const auto by_luid = resolve_adapter("00000001:00000055", listed_adapters);
    REQUIRE(by_luid);
    CHECK(by_luid->adapter == avis::rhi::adapter_luid{ .low = 0x55, .high = 1 });
    CHECK(resolve_adapter("0:1A2B3", listed_adapters)->adapter == listed_adapters[0].luid);

    const auto by_name = resolve_adapter("rtx 40", listed_adapters);
    REQUIRE(by_name);
    CHECK(by_name->adapter == listed_adapters[0].luid);
    CHECK_FALSE(by_name->allow_software_adapter);

    // Named, WARP is allowed
    const auto software = resolve_adapter("Basic Render", listed_adapters);
    REQUIRE(software);
    CHECK(software->adapter == listed_adapters[2].luid);
    CHECK(software->allow_software_adapter);

    // The first match wins
    CHECK(resolve_adapter("r", listed_adapters)->adapter == listed_adapters[0].luid);

    const auto unknown = resolve_adapter("Intel Arc", listed_adapters);
    REQUIRE_FALSE(unknown);
    CHECK(unknown.error().code == static_cast<std::int32_t>(avis::generic_error_kind::invalid_configuration));
    CHECK_THAT(
        unknown.error().message,
        StartsWith(
            "gpu.adapter: no adapter's name contains 'Intel Arc'; there are 'NVIDIA GeForce RTX 4080' "
            "(00000000:0001A2B3), 'AMD Radeon RX 7900' (00000001:00000055), 'Microsoft Basic Render Driver' "
            "(00000000:00000099, software)"));
    const auto missing_luid = resolve_adapter("00000002:00000001", listed_adapters);
    REQUIRE_FALSE(missing_luid);
    CHECK_THAT(missing_luid.error().message, StartsWith("gpu.adapter: no adapter has the LUID 00000002:00000001"));
    CHECK_THAT(resolve_adapter("x", {}).error().message, ContainsSubstring("there are none"));
}

TEST_CASE("the adapters are listed before any device exists", "[world][gpu]")
{
    const auto hardware = avis::rhi::enumerate_adapters();
    REQUIRE(hardware);
    CHECK(std::ranges::none_of(*hardware, &avis::rhi::adapter_description::software_adapter));
    const auto all = avis::rhi::enumerate_adapters(true);
    REQUIRE(all);
    CHECK(all->size() == hardware->size() + 1);
    REQUIRE(warp());
    CHECK(all->back().software_adapter);
}

TEST_CASE_METHOD(root_fixture, "world_root starts and stops on the development GPU", "[world][gpu]")
{
    const avis::tests::log_capture rhi_log{ "rhi" };
    {
        auto root = world_root::create(world_configuration{}, test_options());
        REQUIRE(root);
        REQUIRE((*root)->device() != nullptr);
        const gpu_report& report = (*root)->gpu();
        CHECK(report.adapter_name == (*root)->device()->capabilities().adapter_name);
        CHECK(
            report.features_ok() ==
            ((*root)->device()->capabilities().raytracing == avis::rhi::raytracing_tier::tier_1_1));
        CHECK(report.features_ok() == report.missing.empty());
        // The lidar's
        CHECK((*root)->shaders().size() == 1);
    }
    CHECK(problems(rhi_log).empty());
}

TEST_CASE_METHOD(root_fixture, "world_root starts and stops on WARP", "[world][gpu]")
{
    const auto software = warp();
    REQUIRE(software);
    world_configuration configuration;
    configuration.gpu.adapter = "Microsoft Basic Render Driver";

    const avis::tests::log_capture rhi_log{ "rhi" };
    {
        auto root = world_root::create(configuration, test_options());
        REQUIRE(root);
        REQUIRE((*root)->device() != nullptr);
        CHECK((*root)->device()->capabilities().software_adapter);
        CHECK((*root)->device()->capabilities().luid == software->luid);
        const gpu_report& report = (*root)->gpu();
        CHECK(report.adapter_name == software->name);
        // From task 17: Windows 11 build 26300's WARP has tier 1.1, so the missing-DXR case is the report's unit test
        // above
        CHECK(
            report.features_ok() ==
            ((*root)->device()->capabilities().raytracing == avis::rhi::raytracing_tier::tier_1_1));
    }
    CHECK(problems(rhi_log).empty());
}

TEST_CASE_METHOD(root_fixture, "world_root refuses a missing adapter or broken shaders", "[world][gpu]")
{
    SECTION("gpu.adapter names no adapter")
    {
        world_configuration configuration;
        configuration.gpu.adapter = "no such adapter, surely";
        const auto root = world_root::create(configuration, test_options());
        REQUIRE_FALSE(root);
        CHECK(root.error().code == static_cast<std::int32_t>(avis::generic_error_kind::invalid_configuration));
        CHECK_THAT(root.error().message, StartsWith("gpu.adapter: no adapter's name contains"));
    }

    const avis::tests::temporary_directory directory;
    world_root_options options = test_options();
    options.shader_directory = directory.path();

    SECTION("a missing manifest is a startup error naming the directory")
    {
        const auto root = world_root::create(world_configuration{}, options);
        REQUIRE_FALSE(root);
        CHECK(avis::io::is_error(root.error(), avis::io::error_kind::not_found));
        CHECK_THAT(
            root.error().message,
            StartsWith(
                "the World's shaders could not be loaded: manifest.yaml not found in " +
                directory.path().generic_string() + "; was the World built and deployed with its shaders?"));
    }

    SECTION("a broken manifest is its parse error")
    {
        std::ofstream{ directory.file("manifest.yaml") } << "avis_shader_manifest: 2\nshaders: {}\n";
        const auto root = world_root::create(world_configuration{}, options);
        REQUIRE_FALSE(root);
        CHECK(root.error().domain == avis::error_domain::parse);
        CHECK_THAT(root.error().message, ContainsSubstring("manifest.yaml:2:10: shaders: "));
    }
}

// ---- The service (task 19.3): loopback sessions, with the executor replaced by a scripted one

namespace
{
    namespace keys = avis::network::keys;
    namespace control = avis::network::protocol::world;
    using avis::network::protocol::world_state;
    using namespace std::chrono_literals;

    constexpr std::string_view world_id = "world-0";
    constexpr std::chrono::milliseconds call_timeout = 10s;

    // A run that does what its script says, on its own thread, and counts what it was asked
    class scripted_executor final : public run_executor
    {
    public:
        struct step_script
        {
            std::chrono::milliseconds delay{ 0 };
            control::step_status status = control::step_status::ok;
        };

        ~scripted_executor() override
        {
            join();
        }

        // ---- The script, set by the test

        void script(const std::uint64_t step, const step_script script)
        {
            const std::scoped_lock lock{ mutex_ };
            scripts_[step] = script;
        }

        void script_resume(const control::step_status status)
        {
            const std::scoped_lock lock{ mutex_ };
            resume_status_ = status;
        }

        void set_load(
            const std::chrono::milliseconds delay, const control::load_status status = control::load_status::ok)
        {
            const std::scoped_lock lock{ mutex_ };
            load_delay_ = delay;
            load_status_ = status;
        }

        std::atomic<std::uint64_t> step_count{ 5 };
        std::atomic<bool> ready{ true };

        // ---- What happened

        int executions(const std::uint64_t step) const
        {
            const std::scoped_lock lock{ mutex_ };
            const auto found = executions_.find(step);
            return found == executions_.end() ? 0 : found->second;
        }

        std::atomic<int> loads{ 0 };
        std::atomic<int> resumes{ 0 };
        std::atomic<int> replays{ 0 };
        std::atomic<int> unloads{ 0 };

        // ---- run_executor

        void load(std::string session, control::load_request, load_completion done) override
        {
            ++loads;
            {
                const std::scoped_lock lock{ mutex_ };
                load_session_ = std::move(session);
            }
            std::chrono::milliseconds delay;
            control::load_status status;
            {
                const std::scoped_lock lock{ mutex_ };
                executions_.clear();
                delay = load_delay_;
                status = load_status_;
            }
            const std::uint64_t count = step_count.load();
            run(delay,
                [status, count, done = std::move(done)]() mutable
                { done(control::load_reply{ .status = status, .step_count = count }); });
        }

        void step(control::step_request request, step_completion done) override
        {
            step_script script;
            {
                const std::scoped_lock lock{ mutex_ };
                ++executions_[request.step_index];
                if (const auto found = scripts_.find(request.step_index); found != scripts_.end())
                {
                    script = found->second;
                }
            }
            if (request.step_index + 1 == step_count.load() && script.status == control::step_status::ok)
            {
                script.status = control::step_status::end_of_data;
            }
            run(script.delay,
                [request, script, done = std::move(done)]() mutable
                { done(control::step_result{ .step_index = request.step_index, .status = script.status }); });
        }

        void resume(control::step_request request, step_completion done) override
        {
            ++resumes;
            control::step_status status;
            {
                const std::scoped_lock lock{ mutex_ };
                status = resume_status_;
            }
            run(0ms,
                [request, status, done = std::move(done)]() mutable
                { done(control::step_result{ .step_index = request.step_index, .status = status }); });
        }

        void replay(control::step_request request, step_completion done) override
        {
            ++replays;
            // A result the service must not use: it answers with the cached one
            run(0ms,
                [request, done = std::move(done)]() mutable
                {
                    done(
                        control::step_result{ .step_index = request.step_index,
                                              .status = control::step_status::world_fault });
                });
        }

        void unload() override
        {
            ++unloads;
        }

        // A registration is ok and a subscription makes the run ready, as a host completing its load would
        avis::network::protocol::world_host::register_vehicle_reply
            register_vehicle(avis::network::protocol::world_host::register_vehicle_request request) override
        {
            ++registrations;
            const std::scoped_lock lock{ mutex_ };
            registered_.push_back(request.host_id);
            return { .status = avis::network::protocol::world_host::register_status::ok, .vehicle_entity = 7 };
        }

        avis::network::protocol::world_host::subscribe_reply
            subscribe(avis::network::protocol::world_host::subscribe_request) override
        {
            ++subscriptions;
            ready = true;
            return {};
        }

        std::atomic<int> registrations{ 0 };
        std::atomic<int> subscriptions{ 0 };

        std::vector<std::string> registered() const
        {
            const std::scoped_lock lock{ mutex_ };
            return registered_;
        }

        std::string load_session() const
        {
            const std::scoped_lock lock{ mutex_ };
            return load_session_;
        }

        bool hosts_ready() const override
        {
            return ready.load();
        }

        run_progress progress() const override
        {
            return { .phase = avis::network::protocol::world_phase::advance,
                     .waiting_for = {
                         { .host_id = "host-a", .phase = avis::network::protocol::host_wait_phase::advance } } };
        }

    private:
        void join()
        {
            if (worker_.joinable())
            {
                worker_.join();
            }
        }

        void run(const std::chrono::milliseconds delay, std::move_only_function<void()> work)
        {
            join();
            worker_ = std::thread{ [delay, work = std::move(work)]() mutable
                                   {
                                       std::this_thread::sleep_for(delay);
                                       work();
                                   } };
        }

        mutable std::mutex mutex_;
        std::map<std::uint64_t, step_script> scripts_;
        std::map<std::uint64_t, int> executions_;
        control::step_status resume_status_ = control::step_status::ok;
        std::chrono::milliseconds load_delay_{ 0 };
        control::load_status load_status_ = control::load_status::ok;
        std::vector<std::string> registered_;
        std::string load_session_;
        std::thread worker_;
    };

    world_description test_description()
    {
        world_description description{ .world_id = std::string{ world_id },
                                       .world_version = "1.0.0",
                                       .host_name = "test" };
        description.worlds.push_back(
            { .world_id = "synthetic", .name = "Synthetic", .manifest_hash = "0123456789abcdef" });
        description.gpu = { .adapter_name = "Test GPU", .features = protocol::required_gpu_features };
        description.debug_mode = { .enabled = true, .lease_ms = 3'600'000 };
        return description;
    }

    // The Workbench's side of the protocol, on its session
    class workbench_side
    {
    public:
        workbench_side(avis::network::session& session, std::string session_id) :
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
                avis::tests::checked_key(keys::world_rpc(world_id, keys::discovery_method::describe)),
                control::describe_request{ .protocol_major = 1 },
                call_timeout);
        }

        control::connect_reply connect(const std::uint16_t major = avis::network::workbench_world_protocol.major) const
        {
            return avis::tests::call<control::connect_reply>(
                session_,
                avis::tests::checked_key(keys::world_rpc(world_id, keys::discovery_method::connect)),
                control::connect_request{
                    .protocol_major = major, .workbench_version = "test", .session_id = session_id_ },
                call_timeout);
        }

        std::string rpc(const keys::world_method method) const
        {
            return avis::tests::checked_key(keys::session_world_rpc(session_id_, world_id, method));
        }

        control::load_reply load() const
        {
            return avis::tests::call<control::load_reply>(
                session_, rpc(keys::world_method::load), load_request(), call_timeout);
        }

        std::shared_ptr<avis::tests::pending_reply> load_later() const
        {
            return avis::tests::pending_reply::start(
                session_, rpc(keys::world_method::load), avis::tests::encode_frame(0, load_request()), call_timeout);
        }

        control::step_result step(const std::uint64_t k) const
        {
            return avis::tests::call<control::step_result>(
                session_, rpc(keys::world_method::step), step_request(k), call_timeout, k);
        }

        std::shared_ptr<avis::tests::pending_reply> step_later(const std::uint64_t k) const
        {
            return avis::tests::pending_reply::start(
                session_, rpc(keys::world_method::step), avis::tests::encode_frame(k, step_request(k)), call_timeout);
        }

        control::unload_reply unload() const
        {
            return avis::tests::call<control::unload_reply>(
                session_, rpc(keys::world_method::unload), control::unload_request{}, call_timeout);
        }

        // unload or disconnect, answered later
        std::shared_ptr<avis::tests::pending_reply> later(const keys::world_method method) const
        {
            return avis::tests::pending_reply::start(
                session_,
                rpc(method),
                method == keys::world_method::unload ? avis::tests::encode_frame(0, control::unload_request{}) :
                                                       avis::tests::encode_frame(0, control::disconnect_request{}),
                call_timeout);
        }

        // A host's registration, sent from the Workbench's session (any session may query the keys)
        avis::network::protocol::world_host::register_vehicle_reply register_vehicle(const std::string& host) const
        {
            return avis::tests::call<avis::network::protocol::world_host::register_vehicle_reply>(
                session_,
                rpc(keys::world_method::register_vehicle),
                avis::network::protocol::world_host::register_vehicle_request{ .host_id = host,
                                                                               .world_host_api_major =
                                                                                   avis::network::world_host_api.major,
                                                                               .contact_mesh = { 1, 2, 3 } },
                call_timeout);
        }

        avis::network::protocol::world_host::subscribe_reply subscribe(const std::string& host) const
        {
            return avis::tests::call<avis::network::protocol::world_host::subscribe_reply>(
                session_,
                rpc(keys::world_method::subscribe),
                avis::network::protocol::world_host::subscribe_request{ .host_id = host },
                call_timeout);
        }

        control::disconnect_reply disconnect() const
        {
            return avis::tests::call<control::disconnect_reply>(
                session_, rpc(keys::world_method::disconnect), control::disconnect_request{}, call_timeout);
        }

        const std::string& session_id() const noexcept
        {
            return session_id_;
        }

    private:
        static control::load_request load_request()
        {
            return { .scenario_name = "test", .timestep_ns = 100'000'000 };
        }

        static control::step_request step_request(const std::uint64_t k)
        {
            return { .step_index = k,
                     .simulation_time_ns = static_cast<std::int64_t>(k) * 100'000'000,
                     .delta_time_ns = 100'000'000 };
        }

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
        service_fixture() : sessions_open{ (open_sessions(1, 0), true) }, bench{ workbench(), "0123456789abcdef" } {}

        ~service_fixture()
        {
            service.reset();
        }

        // Starts the service on the World's session, and waits until the Workbench knows its declarations
        void start(const world_service_options options = {})
        {
            auto started =
                world_service::start(world(), executor, avis::runtime::thread_pool(), test_description(), options);
            REQUIRE(started);
            service = std::move(*started);
            settle();
        }

        // The Workbench appears and connects; waits until it knows the session-scoped queryables
        void bind()
        {
            bench.appear();
            REQUIRE(bench.connect().status == avis::network::protocol::connect_status::ok);
            settle();
        }

        // Loaded, and ready for step 0
        void load_ready()
        {
            REQUIRE(bench.load().status == control::load_status::ok);
            REQUIRE(avis::tests::wait_for([&] { return service->state() == world_state::ready; }));
        }

        bool sessions_open; // first: the sessions open before bench takes the Workbench's
        scripted_executor executor;
        std::unique_ptr<world_service> service;
        workbench_side bench;
    };
} // namespace

TEST_CASE_METHOD(service_fixture, "describe is answered in every state", "[world]")
{
    start();
    auto reply = bench.describe();
    CHECK(reply.world_id == world_id);
    CHECK(reply.world_version == "1.0.0");
    CHECK(reply.protocol_major == avis::network::workbench_world_protocol.major);
    CHECK(reply.world_host_api_major == avis::network::world_host_api.major);
    CHECK(reply.binding.state == avis::network::protocol::binding_state::unbound);
    REQUIRE(reply.worlds.size() == 1);
    CHECK(reply.worlds[0].world_id == "synthetic");
    CHECK(reply.gpu.supported());
    CHECK(reply.debug_mode.enabled);
    CHECK(reply.debug_mode.lease_ms == 3'600'000);

    bind();
    reply = bench.describe();
    CHECK(reply.binding.state == avis::network::protocol::binding_state::bound);
    CHECK(reply.binding.session_id == bench.session_id());

    executor.ready = false;
    executor.set_load(300ms);
    const auto loading = bench.load_later();
    REQUIRE(avis::tests::wait_for([&] { return service->state() == world_state::loading; }));
    CHECK(bench.describe().world_id == world_id); // while loading
    CHECK(finished<control::load_reply>(loading).status == control::load_status::ok);
    CHECK(service->state() == world_state::waiting_for_hosts);
    CHECK(bench.describe().world_id == world_id);

    executor.ready = true;
    service->hosts_changed();
    REQUIRE(avis::tests::wait_for([&] { return service->state() == world_state::ready; }));
    executor.script(0, { .delay = 500ms });
    const auto stepping = bench.step_later(0);
    REQUIRE(avis::tests::wait_for([&] { return service->state() == world_state::stepping; }));
    CHECK(bench.describe().binding.session_id == bench.session_id()); // while stepping
    CHECK(finished<control::step_result>(stepping).status == control::step_status::ok);
}

TEST_CASE_METHOD(service_fixture, "connect binds one session at a time", "[world]")
{
    start();
    CHECK(service->state() == world_state::unbound);

    SECTION("a different major is a version mismatch, and binds nothing")
    {
        CHECK(bench.connect(99).status == avis::network::protocol::connect_status::version_mismatch);
        CHECK(service->bound_session().empty());
    }

    SECTION("another session is busy; the same one connects again")
    {
        bind();
        CHECK(service->state() == world_state::connected);
        CHECK(service->bound_session() == bench.session_id());
        const auto reply = bench.connect();
        CHECK(reply.status == avis::network::protocol::connect_status::ok);
        CHECK(reply.id == world_id);

        const workbench_side other{ workbench(), "fedcba9876543210" };
        CHECK(other.connect().status == avis::network::protocol::connect_status::busy);
        CHECK(service->bound_session() == bench.session_id());
    }

    SECTION("disconnect unbinds, with an implicit unload")
    {
        bind();
        load_ready();
        CHECK(bench.disconnect().status == avis::network::protocol::reply_status::ok);
        CHECK(service->state() == world_state::unbound);
        CHECK(service->bound_session().empty());
        CHECK(executor.unloads == 1);
        CHECK(bench.describe().binding.state == avis::network::protocol::binding_state::unbound);

        // Free again: another session binds
        const workbench_side other{ workbench(), "fedcba9876543210" };
        CHECK(other.connect().status == avis::network::protocol::connect_status::ok);
    }

    SECTION("the Workbench's liveliness loss unbinds, with an implicit unload")
    {
        bind();
        load_ready();
        bench.disappear();
        REQUIRE(avis::tests::wait_for([&] { return service->state() == world_state::unbound; }));
        CHECK(executor.unloads == 1);
        CHECK(service->bound_session().empty());
    }
}

TEST_CASE_METHOD(service_fixture, "The requests' endpoints come and go with the binding", "[world]")
{
    class recorded_endpoints final : public session_endpoints
    {
    public:
        avis::result<void> bind(const std::string_view session_id, std::string_view) override
        {
            const std::scoped_lock lock{ mutex };
            bound = session_id;
            return {};
        }

        void unbind() override
        {
            const std::scoped_lock lock{ mutex };
            bound.clear();
        }

        std::string session() const
        {
            const std::scoped_lock lock{ mutex };
            return bound;
        }

    private:
        mutable std::mutex mutex;
        std::string bound;
    };

    recorded_endpoints endpoints;
    start({ .endpoints = { &endpoints } });
    CHECK(endpoints.session().empty());
    bind();
    CHECK(endpoints.session() == "0123456789abcdef");
    load_ready();
    CHECK(endpoints.session() == "0123456789abcdef");
    service.reset();
    CHECK(endpoints.session().empty());
}

TEST_CASE_METHOD(service_fixture, "steps and requests follow 02 §7.1's table", "[world]")
{
    start();
    bind();

    SECTION("connected: steps are out of order, unload is a no-op")
    {
        CHECK(bench.step(0).status == control::step_status::out_of_order);
        CHECK(bench.unload().status == avis::network::protocol::reply_status::ok);
        CHECK(executor.unloads == 0);
        CHECK(service->state() == world_state::connected);
    }

    SECTION("waiting_for_hosts: not_ready until every host is there")
    {
        executor.ready = false;
        REQUIRE(bench.load().status == control::load_status::ok);
        CHECK(service->state() == world_state::waiting_for_hosts);
        CHECK(bench.step(0).status == control::step_status::not_ready);
        executor.ready = true;
        service->hosts_changed();
        REQUIRE(avis::tests::wait_for([&] { return service->state() == world_state::ready; }));
        CHECK(bench.step(0).status == control::step_status::ok);
    }

    SECTION("waiting_for_hosts: a load restarts the load")
    {
        executor.ready = false;
        REQUIRE(bench.load().status == control::load_status::ok);
        REQUIRE(bench.load().status == control::load_status::ok);
        CHECK(executor.loads == 2);
        CHECK(service->state() == world_state::waiting_for_hosts);
    }

    SECTION("a failed load goes back to connected")
    {
        executor.set_load(0ms, control::load_status::world_not_found);
        CHECK(bench.load().status == control::load_status::world_not_found);
        CHECK(service->state() == world_state::connected);
        CHECK(bench.step(0).status == control::step_status::out_of_order);
    }

    SECTION("ready: next_step executes, its predecessor is the cached retry, the rest is out of order")
    {
        load_ready();
        CHECK(bench.step(1).status == control::step_status::out_of_order);
        CHECK(bench.step(0).status == control::step_status::ok);
        CHECK(executor.executions(0) == 1);

        const auto retry = bench.step(0);
        CHECK(retry.status == control::step_status::ok); // the cached result, not the replay's
        CHECK(retry.step_index == 0);
        CHECK(executor.replays == 1);
        CHECK(executor.executions(0) == 1);
        CHECK(service->state() == world_state::ready);

        CHECK(bench.step(2).status == control::step_status::out_of_order);
        CHECK(bench.step(1).status == control::step_status::ok);
        CHECK(executor.executions(1) == 1);
    }

    SECTION("stepping: a retry of the step in progress is held and answered once")
    {
        load_ready();
        executor.script(0, { .delay = 600ms });
        const auto first = bench.step_later(0);
        REQUIRE(avis::tests::wait_for([&] { return service->state() == world_state::stepping; }));
        const auto retry = bench.step_later(0);
        CHECK(bench.step(1).status == control::step_status::out_of_order); // answered at once
        CHECK(finished<control::step_result>(first).status == control::step_status::ok);
        CHECK(finished<control::step_result>(retry).status == control::step_status::ok);
        CHECK(executor.executions(0) == 1);
        CHECK(executor.replays == 0);
    }

    SECTION("stepping: a load is deferred until the step finishes, then restarts the run")
    {
        load_ready();
        CHECK(bench.step(0).status == control::step_status::ok);
        executor.script(1, { .delay = 600ms });
        const auto step = bench.step_later(1);
        REQUIRE(avis::tests::wait_for([&] { return service->state() == world_state::stepping; }));
        const auto load = bench.load_later();
        std::this_thread::sleep_for(100ms);
        CHECK(executor.loads == 1); // not yet
        CHECK(finished<control::step_result>(step).status == control::step_status::ok);
        CHECK(finished<control::load_reply>(load).status == control::load_status::ok);
        CHECK(executor.loads == 2);
        REQUIRE(avis::tests::wait_for([&] { return service->state() == world_state::ready; }));
        CHECK(bench.step(2).status == control::step_status::out_of_order); // the run restarted at step 0
        CHECK(bench.step(0).status == control::step_status::ok);
    }

    SECTION("stepping: unload and disconnect are deferred")
    {
        load_ready();
        executor.script(0, { .delay = 600ms });
        const auto step = bench.step_later(0);
        REQUIRE(avis::tests::wait_for([&] { return service->state() == world_state::stepping; }));
        const auto unload = bench.later(keys::world_method::unload);
        const auto disconnect = bench.later(keys::world_method::disconnect);
        std::this_thread::sleep_for(100ms);
        CHECK(executor.unloads == 0);
        CHECK(finished<control::step_result>(step).status == control::step_status::ok);
        CHECK(finished<control::unload_reply>(unload).status == avis::network::protocol::reply_status::ok);
        CHECK(finished<control::disconnect_reply>(disconnect).status == avis::network::protocol::reply_status::ok);
        CHECK(executor.unloads == 1); // the unload's; the disconnect found nothing loaded
        CHECK(service->state() == world_state::unbound);
    }

    SECTION("loading: requests are deferred until the load finishes")
    {
        executor.set_load(500ms);
        const auto load = bench.load_later();
        REQUIRE(avis::tests::wait_for([&] { return service->state() == world_state::loading; }));
        CHECK(bench.step(0).status == control::step_status::out_of_order);
        const auto unload = bench.later(keys::world_method::unload);
        CHECK(finished<control::load_reply>(load).status == control::load_status::ok);
        CHECK(finished<control::unload_reply>(unload).status == avis::network::protocol::reply_status::ok);
        CHECK(executor.unloads == 1);
        CHECK(service->state() == world_state::connected);
    }

    SECTION("faulted: the failed step's cached result, until a load restarts the run")
    {
        load_ready();
        executor.script(0, { .status = control::step_status::data_error });
        CHECK(bench.step(0).status == control::step_status::data_error);
        CHECK(service->state() == world_state::faulted);
        CHECK(bench.step(0).status == control::step_status::data_error); // cached
        CHECK(executor.executions(0) == 1);
        CHECK(executor.resumes == 0);
        CHECK(bench.step(1).status == control::step_status::out_of_order);

        executor.script(0, {});
        load_ready();
        CHECK(bench.step(0).status == control::step_status::ok);
    }

    SECTION("faulted on host_unresponsive: a retry resumes the step")
    {
        load_ready();
        executor.script(0, { .status = control::step_status::host_unresponsive });
        CHECK(bench.step(0).status == control::step_status::host_unresponsive);
        CHECK(service->state() == world_state::faulted);

        executor.script_resume(control::step_status::host_unresponsive);
        CHECK(bench.step(0).status == control::step_status::host_unresponsive); // still silent
        CHECK(executor.resumes == 1);
        executor.script_resume(control::step_status::ok);
        CHECK(bench.step(0).status == control::step_status::ok);
        CHECK(executor.resumes == 2);
        CHECK(executor.executions(0) == 1);
        CHECK(service->state() == world_state::ready);
        CHECK(bench.step(1).status == control::step_status::ok);
    }

    SECTION("ended: end_of_data for every step from step_count on")
    {
        executor.step_count = 2;
        load_ready();
        CHECK(bench.step(0).status == control::step_status::ok);
        CHECK(bench.step(1).status == control::step_status::end_of_data);
        CHECK(service->state() == world_state::ended);
        CHECK(bench.step(1).status == control::step_status::end_of_data); // the cached retry
        CHECK(executor.replays == 1);
        CHECK(executor.executions(1) == 1);
        CHECK(bench.step(2).status == control::step_status::end_of_data);
        CHECK(bench.step(7).status == control::step_status::end_of_data);
        CHECK(bench.step(0).status == control::step_status::out_of_order);
        CHECK(service->state() == world_state::ended);
    }

    SECTION("unload leaves a run for connected")
    {
        load_ready();
        CHECK(bench.step(0).status == control::step_status::ok);
        CHECK(bench.unload().status == avis::network::protocol::reply_status::ok);
        CHECK(executor.unloads == 1);
        CHECK(service->state() == world_state::connected);
        CHECK(bench.step(1).status == control::step_status::out_of_order);
    }
}

TEST_CASE_METHOD(service_fixture, "registrations go to the executor while the World waits for its hosts", "[world]")
{
    namespace wh = avis::network::protocol::world_host;
    start();
    bind();

    // Connected, no run: refused without asking the executor
    CHECK(bench.register_vehicle("host-a").status == wh::register_status::not_expected);
    CHECK(bench.subscribe("host-a").status == wh::subscribe_status::refused);
    CHECK(executor.registrations == 0);

    // waiting_for_hosts: the executor answers, and the last subscription makes the run ready
    executor.ready = false;
    REQUIRE(bench.load().status == control::load_status::ok);
    CHECK(executor.load_session() == bench.session_id());
    REQUIRE(service->state() == world_state::waiting_for_hosts);
    const wh::register_vehicle_reply registered = bench.register_vehicle("host-a");
    CHECK(registered.status == wh::register_status::ok);
    CHECK(registered.vehicle_entity == 7);
    CHECK(executor.registered() == std::vector<std::string>{ "host-a" });
    CHECK(service->state() == world_state::waiting_for_hosts);
    CHECK(bench.subscribe("host-a").status == wh::subscribe_status::ok);
    CHECK(executor.subscriptions == 1);
    CHECK(service->state() == world_state::ready);

    // Once the run is ready, and after step 0, registration is closed: the executor isn't asked
    const wh::register_vehicle_reply closed = bench.register_vehicle("host-a");
    CHECK(closed.status == wh::register_status::not_expected);
    REQUIRE_FALSE(closed.diagnostics.empty());
    CHECK_THAT(closed.diagnostics[0].message, ContainsSubstring("registration is closed"));
    CHECK(bench.step(0).status == control::step_status::ok);
    CHECK(bench.register_vehicle("host-a").status == wh::register_status::not_expected);
    CHECK(bench.subscribe("host-a").status == wh::subscribe_status::refused);
    CHECK(executor.registrations == 1);
    CHECK(executor.subscriptions == 1);
}

TEST_CASE_METHOD(service_fixture, "world_status beats every 500 ms during a 3 s step", "[world]")
{
    start();
    bind();
    load_ready();

    struct beat
    {
        std::chrono::steady_clock::time_point at;
        avis::network::protocol::world_status status;
    };
    std::mutex mutex;
    std::vector<beat> beats;
    const auto subscriber = avis::tests::make_subscriber(
        workbench(),
        avis::tests::checked_key(keys::world_status(bench.session_id(), world_id)),
        [&](const avis::network::message_view sample)
        {
            if (auto status = avis::tests::decode_frame<avis::network::protocol::world_status>(sample.payload()))
            {
                const std::scoped_lock lock{ mutex };
                beats.push_back({ std::chrono::steady_clock::now(), *status });
            }
        });
    avis::tests::wait_until_declarations_arrive(workbench(), world());

    executor.script(0, { .delay = 3s });
    CHECK(bench.step(0).status == control::step_status::ok);
    REQUIRE(
        avis::tests::wait_for(
            [&]
            {
                const std::scoped_lock lock{ mutex };
                return !beats.empty() && beats.back().status.state == world_state::ready;
            }));

    std::vector<beat> during;
    std::size_t count = 0;
    {
        const std::scoped_lock lock{ mutex };
        for (const beat& one : beats)
        {
            if (one.status.state == world_state::stepping)
            {
                during.push_back(one);
            }
        }
        CHECK(beats.back().status.state == world_state::ready); // the last one, when the step ended
        count = beats.size();
    }
    // One at the start, then every 500 ms for 3 s (best effort: allow one lost or late)
    CHECK(during.size() >= 6);
    CHECK(during.size() <= 8);
    for (std::size_t index = 1; index < during.size(); ++index)
    {
        const auto gap = std::chrono::duration_cast<std::chrono::milliseconds>(during[index].at - during[index - 1].at);
        CHECK(gap >= 350ms);
        CHECK(gap <= 800ms);
    }
    REQUIRE_FALSE(during.empty());
    CHECK(during.front().status.step_index == 0);
    CHECK(during.front().status.phase == avis::network::protocol::world_phase::advance);
    REQUIRE(during.front().status.waiting_for.size() == 1);
    CHECK(during.front().status.waiting_for[0].host_id == "host-a");

    // Nothing beats outside a load or a step
    std::this_thread::sleep_for(1200ms);
    const std::scoped_lock lock{ mutex };
    CHECK(beats.size() == count);
}

TEST_CASE_METHOD(root_network_fixture, "world_root makes the World discoverable", "[world][gpu]")
{
    open_sessions(0, 0);
    world_root_options options = test_options();
    options.zenoh->listen = { avis::tests::free_loopback_endpoint() };
    options.zenoh->connect = workbench().configuration().listen;
    world_configuration configuration;
    configuration.world_id = "world-7";

    auto root = world_root::create(configuration, options);
    REQUIRE(root);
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
        avis::tests::checked_key(keys::world_rpc("world-7", keys::discovery_method::describe)),
        control::describe_request{ .protocol_major = 1 },
        call_timeout);
    CHECK(reply.world_id == "world-7");
    CHECK(reply.gpu.adapter_name == (*root)->gpu().adapter_name);
    CHECK(reply.binding.state == avis::network::protocol::binding_state::unbound);
    CHECK((*root)->service().state() == world_state::unbound);
}
