#include "world/world_root.h"

#include "shader_loading/shader_directory_loading.h"
#include "world/contacts.h"
#include "world/sensors/acceleration_scene.h"
#include "world/sensors/built_in_models.h"
#include "world/sensors/raycast_mesh.h"
#include "world/sensors/sample_publisher.h"
#include "world/sensors/sensor_capturer.h"
#include "world/sensors/sensor_producer.h"
#include "world/step_executor.h"
#include "world/world_catalogue.h"
#include "world/zenoh_host_channel.h"
#include "world/zenoh_scene_sink.h"

#include "avis/log.h"
#include "avis/rhi/completion_driver.h"
#include "avis/rhi/error.h"
#include "avis/runtime.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <format>
#include <utility>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol::world;

        constexpr std::size_t request_threads = 2; // 05 §2.1

        constexpr std::string_view deployment_hint = "was the World built and deployed with its shaders?";

        // A run's steps over Zenoh (step_wiring.h): a zenoh_host_channel per host, the World's scene channels and
        // its sensor keys, the contacts and the sensors
        class zenoh_step_wiring final : public step_wiring
        {
        public:
            zenoh_step_wiring(
                network::session& session,
                tile_source& tiles,
                const sensors::sensor_model_registry& sensor_models,
                sensors::tile_shapes* const tile_shapes,
                rhi::render_hardware_interface* const device,
                const std::chrono::milliseconds host_timeout) noexcept :
                session_{ session },
                tiles_{ tiles },
                sensor_models_{ sensor_models },
                tile_shapes_{ tile_shapes },
                device_{ device },
                host_timeout_{ host_timeout }
            {}

            result<std::unique_ptr<host_channel>>
                host_channel_for(const wired_run& run, const std::size_t host_index, work_queue& timers) override
            {
                const network::protocol::world::load_host& host = run.hosts[host_index].host->request;
                auto channel = zenoh_host_channel::create(
                    session_,
                    timers,
                    { .session_id = std::string{ run.session_id },
                      .host_id = host.host_id,
                      .debug_mode = host.debug_mode != 0,
                      .host_communication_timeout = host_timeout_ });
                if (!channel)
                {
                    return std::unexpected{ std::move(channel).error() };
                }
                return std::unique_ptr<host_channel>{ std::move(*channel) };
            }

            result<std::unique_ptr<scene_sink>> scene_sink_for(const wired_run& run) override
            {
                auto sink = zenoh_scene_sink::create(session_, run);
                if (!sink)
                {
                    return std::unexpected{ std::move(sink).error() };
                }
                return std::unique_ptr<scene_sink>{ std::move(*sink) };
            }

            result<std::unique_ptr<sample_sink>> sample_sink_for(const wired_run& run) override
            {
                auto samples = sensors::sample_publisher::create(session_, run);
                if (!samples)
                {
                    return std::unexpected{ std::move(samples).error() };
                }
                return std::unique_ptr<sample_sink>{ std::move(*samples) };
            }

            result<std::unique_ptr<contact_stage>> contact_stage_for(const wired_run& run) override
            {
                return std::unique_ptr<contact_stage>{ contact_checker::for_run(tiles_, run) };
            }

            result<std::unique_ptr<sensor_stage>> sensor_stage_for(const wired_run& run) override
            {
                auto producer = sensors::sensor_producer::create(sensor_models_, run, gpu_for(run));
                if (!producer)
                {
                    return std::unexpected{ std::move(producer).error() };
                }
                return std::unique_ptr<sensor_stage>{ std::move(*producer) };
            }

            result<std::unique_ptr<capture_stage>> capture_stage_for(const wired_run& run) override
            {
                return std::make_unique<sensors::sensor_capturer>(sensor_models_, tiles_, run, gpu_for(run));
            }

        private:
            // The run's GPU scene, shared by its sensors and captures; null without DXR 1.1. An earlier run's is gone
            // by the time another is wired.
            std::shared_ptr<sensors::sensor_gpu> gpu_for(const wired_run& run)
            {
                std::shared_ptr<sensors::sensor_gpu> gpu = gpu_.lock();
                if (!gpu && tile_shapes_ != nullptr)
                {
                    gpu = std::make_shared<sensors::acceleration_scene>(
                        sensors::acceleration_views{ *device_ }, *tile_shapes_, run);
                    gpu_ = gpu;
                }
                return gpu;
            }

            network::session& session_;
            tile_source& tiles_;
            const sensors::sensor_model_registry& sensor_models_;
            sensors::tile_shapes* tile_shapes_; // null without DXR 1.1
            rhi::render_hardware_interface* device_;
            std::chrono::milliseconds host_timeout_;
            std::weak_ptr<sensors::sensor_gpu> gpu_;
        };

#ifndef AVIS_WORLD_VERSION
#    define AVIS_WORLD_VERSION "unknown"
#endif

        // The machine's name, for describe (02 §5.2)
        std::string computer_name()
        {
            wchar_t name[256]{};
            DWORD length = static_cast<DWORD>(std::size(name));
            if (!GetComputerNameExW(ComputerNameDnsHostname, name, &length))
            {
                return {};
            }
            const std::u8string text = std::filesystem::path{ std::wstring_view{ name, length } }.u8string();
            return std::string{ reinterpret_cast<const char*>(text.data()), text.size() };
        }

        std::string lowercase(std::string_view text)
        {
            std::string folded{ text };
            std::ranges::transform(
                folded,
                folded.begin(),
                [](const char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
            return folded;
        }

        std::string luid_text(const rhi::adapter_luid luid)
        {
            return std::format("{:08X}:{:08X}", static_cast<std::uint32_t>(luid.high), luid.low);
        }

        // "<high>:<low>", each 1 to 8 hexadecimal digits
        std::optional<rhi::adapter_luid> parse_luid(const std::string_view text)
        {
            const auto colon = text.find(':');
            if (colon == std::string_view::npos || colon == 0 || colon > 8 || text.size() - colon - 1 == 0 ||
                text.size() - colon - 1 > 8)
            {
                return std::nullopt;
            }
            const auto parse_part = [](const std::string_view part) -> std::optional<std::uint32_t>
            {
                std::uint32_t value = 0;
                const auto [end, status] = std::from_chars(part.data(), part.data() + part.size(), value, 16);
                if (status != std::errc{} || end != part.data() + part.size())
                {
                    return std::nullopt;
                }
                return value;
            };
            const auto high = parse_part(text.substr(0, colon));
            const auto low = parse_part(text.substr(colon + 1));
            if (!high || !low)
            {
                return std::nullopt;
            }
            return rhi::adapter_luid{ .low = *low, .high = static_cast<std::int32_t>(*high) };
        }

        std::string adapter_list(const std::span<const rhi::adapter_description> adapters)
        {
            if (adapters.empty())
            {
                return "there are none";
            }
            std::string list = "there are";
            for (const rhi::adapter_description& adapter : adapters)
            {
                list += std::format(
                    "{} '{}' ({}{})",
                    &adapter == adapters.data() ? "" : ",",
                    adapter.name,
                    luid_text(adapter.luid),
                    adapter.software_adapter ? ", software" : "");
            }
            return list;
        }
    } // namespace

    protocol::gpu_info gpu_report::to_protocol() const
    {
        return { .adapter_name = adapter_name, .features = features };
    }

    gpu_report make_gpu_report(const rhi::hardware_capabilities& capabilities)
    {
        gpu_report report;
        report.adapter_name = capabilities.adapter_name;
        report.features = protocol::gpu_features::shader_model_6_6 | protocol::gpu_features::bindless_tier_3 |
                          protocol::gpu_features::enhanced_barriers;
        if (capabilities.raytracing == rhi::raytracing_tier::tier_1_1)
        {
            report.features = report.features | protocol::gpu_features::raytracing_1_1;
        }
        else
        {
            report.missing.push_back(
                std::format(
                    "DXR 1.1 (ray tracing tier 1.1): the adapter has {}", rhi::to_string(capabilities.raytracing)));
        }
        return report;
    }

    gpu_report make_gpu_report(const error& creation_failure)
    {
        gpu_report report;
        report.missing.push_back(
            std::format(
                "a Direct3D 12 adapter with shader model 6.6, resource binding tier 3 and enhanced barriers: {}",
                creation_failure.message));
        return report;
    }

    result<rhi::adapter_configuration>
        resolve_adapter(const std::string_view setting, const std::span<const rhi::adapter_description> adapters)
    {
        if (setting == gpu_settings::automatic_adapter)
        {
            return rhi::adapter_configuration{ .preference = rhi::adapter_preference::prefer_raytracing };
        }

        const auto chosen = [](const rhi::adapter_description& adapter)
        {
            return rhi::adapter_configuration{ .adapter = adapter.luid,
                                               .allow_software_adapter = adapter.software_adapter };
        };
        if (const auto luid = parse_luid(setting))
        {
            const auto found = std::ranges::find(adapters, *luid, &rhi::adapter_description::luid);
            if (found == adapters.end())
            {
                return std::unexpected{ make_error(
                    generic_error_kind::invalid_configuration,
                    std::format("gpu.adapter: no adapter has the LUID {}; {}", setting, adapter_list(adapters))) };
            }
            return chosen(*found);
        }

        const std::string wanted = lowercase(setting);
        const auto found = std::ranges::find_if(
            adapters,
            [&](const rhi::adapter_description& adapter) { return lowercase(adapter.name).contains(wanted); });
        if (found == adapters.end())
        {
            return std::unexpected{ make_error(
                generic_error_kind::invalid_configuration,
                std::format("gpu.adapter: no adapter's name contains '{}'; {}", setting, adapter_list(adapters))) };
        }
        return chosen(*found);
    }

    std::filesystem::path default_shader_directory(const std::filesystem::path& executable_directory)
    {
        return executable_directory / "data" / "shaders" / "world";
    }

    std::vector<network::protocol::telemetry_counter> telemetry_counters(
        const world_store_telemetry& store, const std::optional<rhi::memory_budget>& gpu, const run_timings& run)
    {
        std::vector<network::protocol::telemetry_counter> counters;
        const auto add = [&](std::string name, const auto value)
        { counters.push_back({ .name = std::move(name), .value = static_cast<double>(value) }); };
        add("tiles.resident", store.resident_tiles);
        add("tiles.resident_bytes", store.resident_bytes);
        add("tiles.active", store.active_tiles);
        add("tiles.loads", store.loads);
        add("tiles.border_loads", store.border_loads);
        add("tiles.load_failures", store.load_failures);
        add("tiles.evictions", store.evictions);
        add("prefetch.hits", store.prefetch_hits);
        add("prefetch.misses", store.prefetch_misses);
        add("prefetch.waits", store.waits);
        add("prefetch.wait_us", std::chrono::duration_cast<std::chrono::microseconds>(store.wait_time).count());
        if (gpu)
        {
            add("gpu.memory_usage", gpu->usage);
            add("gpu.memory_budget", gpu->budget);
        }
        add("run.steps", run.steps);
        add("run.stream_messages", run.stream_messages);
        add("run.stream_bytes", run.stream_bytes);
        for (const auto& [phase, microseconds] : run.phases)
        {
            const auto& [host, name] = phase;
            add(host.empty() ? std::format("timings.world.{}_us", name) :
                               std::format("timings.hosts.{}.{}_us", host, name),
                microseconds);
        }
        return counters;
    }

    result<std::unique_ptr<world_root>>
        world_root::create(const world_configuration& configuration, world_root_options options)
    {
        const auto log = log::get("world");
        std::unique_ptr<world_root> root{ new world_root };

        if (options.record_hashes)
        {
            auto hashes = record_hashes::create(*options.record_hashes);
            if (!hashes)
            {
                return std::unexpected{ std::move(hashes).error() };
            }
            root->hashes_ = std::move(*hashes);
        }

        // The RHI device on gpu.adapter, without require_raytracing (19 §1)
        rhi::render_hardware_interface_configuration device_configuration;
        device_configuration.debug.debug_layer = options.debug_layer;
        if (configuration.gpu.adapter == gpu_settings::automatic_adapter)
        {
            device_configuration.adapter.preference = rhi::adapter_preference::prefer_raytracing;
        }
        else
        {
            auto adapters = rhi::enumerate_adapters(true);
            if (!adapters)
            {
                return std::unexpected{ std::move(adapters).error() };
            }
            auto adapter = resolve_adapter(configuration.gpu.adapter, *adapters);
            if (!adapter)
            {
                return std::unexpected{ std::move(adapter).error() };
            }
            device_configuration.adapter = *adapter;
        }
        device_configuration.adapter.allow_software_adapter =
            device_configuration.adapter.allow_software_adapter || options.allow_software_adapter;

        auto device = rhi::render_hardware_interface::create(device_configuration);
        if (device)
        {
            root->device_ = std::move(*device);
            root->gpu_ = make_gpu_report(root->device_->capabilities());
            const rhi::hardware_capabilities& capabilities = root->device_->capabilities();
            log->info(
                "GPU: {} ({}, driver {}), ray tracing {}",
                capabilities.adapter_name,
                luid_text(capabilities.luid),
                rhi::driver_version_string(capabilities.driver_version),
                rhi::to_string(capabilities.raytracing));
        }
        else if (
            rhi::is_error(device.error(), rhi::error_kind::unsupported_hardware) ||
            rhi::is_error(device.error(), rhi::error_kind::adapter_not_found))
        {
            // No adapter passed the capability gate: the World still starts, and says why (01 §6.3)
            root->gpu_ = make_gpu_report(device.error());
        }
        else
        {
            return std::unexpected{ std::move(device).error() };
        }
        for (const std::string& missing : root->gpu_.missing)
        {
            log->warn("the GPU lacks {}; every load will be refused with gpu_unsupported", missing);
        }

        // The GPU completion thread drives the RHI's completions in a headless process (09 §5.2)
        if (root->device_)
        {
            auto thread = graphics::gpu_completion_thread::create(
                runtime::thread_pool(), rhi::completion_driver{ *root->device_ });
            if (!thread)
            {
                return std::unexpected{ std::move(thread).error() };
            }
            root->completion_thread_ = std::move(*thread);
        }

        // The shaders, at startup (05 §12). They need no device: a World without a GPU loads them too, so a broken
        // deployment shows on every machine.
        if (options.shader_directory.empty())
        {
            return std::unexpected{
                make_error(generic_error_kind::logic_error, "world_root: no shader directory given"),
            };
        }
        auto shaders = shader_loading::load_shader_directory_now(
            runtime::io_context(), options.shader_directory, deployment_hint, shader_loading_step);
        if (!shaders)
        {
            return std::unexpected{ std::move(shaders).error() };
        }
        root->shaders_.emplace(std::move(*shaders));
        log->info(
            "loaded {} shaders from {}",
            root->shaders_->size(),
            reinterpret_cast<const char*>(options.shader_directory.generic_u8string().c_str()));

        // The sensor models, and what they trace with
        std::optional<sensors::raycast_mesh_gpu> raycast_mesh;
        if (root->device_ && root->gpu_.features_ok())
        {
            auto created = sensors::raycast_mesh_gpu::create(*root->device_, *root->shaders_);
            if (!created)
            {
                return std::unexpected{ std::move(created).error() };
            }
            raycast_mesh = *created;
            root->tile_shapes_ = std::make_unique<sensors::tile_shapes>(sensors::acceleration_views{ *root->device_ });
        }
        if (auto added = sensors::add_built_in_models(root->sensor_models_, raycast_mesh, configuration.dataset_roots);
            !added)
        {
            return std::unexpected{ std::move(added).error() };
        }

        // The catalogue of worlds.roots, built once (05 §12)
        scanned_worlds worlds = scan_catalogue(configuration.world_roots);
        world_description description{
            .world_id = configuration.world_id,
            .world_version = AVIS_WORLD_VERSION,
            .host_name = computer_name(),
            .worlds = std::move(worlds.catalogue),
            .sensor_models = root->sensor_models_.catalogue(),
            .world_services = world_service_names(),
            .privileged_requests = privileged_request_names(),
            .gpu = root->gpu_.to_protocol(),
            .debug_mode = { .enabled = configuration.debug.enabled,
                            .lease_ms = configuration.debug.enabled ?
                                            static_cast<std::uint32_t>(configuration.debug.zenoh_lease.count()) :
                                            0 },
        };
        log->info("{} worlds to offer", description.worlds.size());

        // Zenoh, with scouting replies and autoconnect [] (02 §2), then the service
        auto session = network::session::open(options.zenoh.value_or(effective_session_configuration(configuration)));
        if (!session)
        {
            return std::unexpected{ std::move(session).error() };
        }
        root->session_.emplace(std::move(*session));
        // The world store, and the run on it (05 §2.2)
        root->cache_ = std::make_unique<scene::asset_cache>(runtime::io_context());
        auto store = world_store::create(
            runtime::io_context(),
            runtime::thread_pool(),
            { .memory_budget = configuration.world_store.memory_budget,
              .prefetch_horizon = configuration.world_store.prefetch_horizon });
        if (!store)
        {
            return std::unexpected{ std::move(store).error() };
        }
        root->store_ = std::move(*store);
        std::string missing;
        for (const std::string& reason : root->gpu_.missing)
        {
            missing += missing.empty() ? reason : "; " + reason;
        }
        root->wiring_ = std::make_unique<zenoh_step_wiring>(
            *root->session_,
            *root->store_,
            root->sensor_models_,
            root->tile_shapes_.get(),
            root->device_.get(),
            configuration.lockstep.host_communication_timeout);
        auto executor = step_executor::create(
            runtime::thread_pool(),
            *root->store_,
            *root->store_,
            root->sensor_models_,
            *root->cache_,
            *root->wiring_,
            { .world_id = configuration.world_id,
              .worlds = worlds.locations,
              .gpu_supported = root->gpu_.features_ok(),
              .gpu_missing = std::move(missing),
              .hashes = root->hashes_.get(),
              .mesh_directory = options.vehicle_mesh_directory.empty() ?
                                    std::filesystem::temp_directory_path() / "avis_world" /
                                        std::format("{}_vehicles", GetCurrentProcessId()) :
                                    options.vehicle_mesh_directory });
        if (!executor)
        {
            return std::unexpected{ std::move(executor).error() };
        }
        root->executor_ = std::move(*executor);
        root->requests_ =
            std::make_unique<world_requests>(request_dependencies{ .world_id = configuration.world_id,
                                                                   .run = root->executor_.get(),
                                                                   .journal = &root->executor_->journal(),
                                                                   .tiles = root->store_.get(),
                                                                   .cache = root->cache_.get(),
                                                                   .worlds = std::move(worlds.locations) });
        auto server = request_server::create(
            *root->session_, runtime::thread_pool(), *root->requests_, request_threads, root->hashes_.get());
        if (!server)
        {
            return std::unexpected{ std::move(server).error() };
        }
        root->request_server_ = std::move(*server);
        auto diagnostics = diagnostics_publisher::create(
            *root->session_,
            runtime::thread_pool(),
            { .world_id = configuration.world_id,
              .telemetry = [store = root->store_.get(), device = root->device_.get(), run = root->executor_.get()]
              {
                  return telemetry_counters(
                      store->telemetry(),
                      device != nullptr ? std::optional{ device->local_memory_budget() } : std::nullopt,
                      run->timings());
              } });
        if (!diagnostics)
        {
            return std::unexpected{ std::move(diagnostics).error() };
        }
        root->diagnostics_ = std::move(*diagnostics);
        auto service = world_service::start(
            *root->session_,
            *root->executor_,
            runtime::thread_pool(),
            std::move(description),
            { .endpoints = { root->diagnostics_.get(), root->request_server_.get() } });
        if (!service)
        {
            return std::unexpected{ std::move(service).error() };
        }
        root->service_ = std::move(*service);
        return root;
    }

    world_root::~world_root()
    {
        // 05 §2.1: the service first, so the World disappears and takes no more steps; then the diagnostics, which read
        // the store and the executor; then the request threads, whose
        // handlers read the executor's run (a capture waits for its thread); then the step executor.
        // Then the GPU goes idle, so no completion is left for the completion thread, which stops before the device
        // it drives. The session closes last.
        service_.reset();
        diagnostics_.reset();
        request_server_.reset();
        requests_.reset();
        executor_.reset();
        tile_shapes_.reset();
        store_.reset();
        cache_.reset();
        if (device_)
        {
            device_->wait_idle();
        }
        completion_thread_.reset();
        shaders_.reset();
        device_.reset();
        if (session_)
        {
            session_->close();
        }
    }
} // namespace avis::world
