#ifndef AVIS_WORLD_WORLD_ROOT_H
#define AVIS_WORLD_WORLD_ROOT_H

// The World's composition root (docs/design/05-world.md §2.2), the counterpart of the Workbench's workbench_root: the
// only place that knows the concrete types. It creates the RHI device on gpu.adapter, the GPU completion thread, the
// World's shader library, and (from the later tasks of 19) every component, handing each the views it takes. Its
// destructor shuts down in 05 §2.1's order.
//
// The device is created without require_raytracing (19 §1): a World on a GPU without DXR 1.1, or without a usable
// Direct3D 12 adapter at all, still starts, reports why in describe (gpu_report) and refuses every load with
// gpu_unsupported (05 §4).
//
// Thread: created and destroyed on the main thread, with avis::runtime alive.

#include "application/diagnostics_publisher.h"
#include "world/record_hashes.h"
#include "world/requests/request_server.h"
#include "world/sensors/acceleration_scene.h"
#include "world/sensors/sensor_model_registry.h"
#include "world/step_executor.h"
#include "world/step_wiring.h"
#include "world/world_configuration.h"
#include "world/world_service.h"
#include "world/world_store.h"

#include "avis/error.h"
#include "avis/graphics/gpu_completion_thread.h"
#include "avis/graphics/shader_library.h"
#include "avis/network/protocol/world/discovery.h"
#include "avis/network/session.h"
#include "avis/rhi/configuration.h"
#include "avis/rhi/render_hardware_interface.h"
#include "avis/scene/assets/asset_cache.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world
{
    // What describe reports about the World's GPU (02 §5.2, 01 §6.3)
    struct gpu_report
    {
        std::string adapter_name; // empty when no adapter passed the capability gate
        network::protocol::world::gpu_features features = network::protocol::world::gpu_features::none; // present
        std::vector<std::string> missing; // why features are missing, for describe's text and the log

        bool features_ok() const noexcept
        {
            return features == network::protocol::world::required_gpu_features;
        }

        network::protocol::world::gpu_info to_protocol() const;
    };

    // The report for a created device: the capability gate guarantees shader model 6.6, resource binding tier 3 and
    // enhanced barriers (09 §4.4); ray tracing needs tier 1.1 (19 §2)
    gpu_report make_gpu_report(const rhi::hardware_capabilities& capabilities);

    // The report when no adapter passed the capability gate: no features, and the RHI's reason
    gpu_report make_gpu_report(const error& creation_failure);

    // gpu.adapter as an RHI adapter configuration:
    // - "auto": no LUID, preferring an adapter with ray tracing tier 1.1 (09 §4.5);
    // - a LUID as "<high>:<low>" in hexadecimal (for example "00000000:0001A2B3", either case), or a part of an
    // adapter's name,
    //   ignoring case ("RTX 4080", "Microsoft Basic Render Driver"): that adapter's LUID, WARP included.
    // `adapters` is rhi::enumerate_adapters(true). A LUID or name that matches no adapter is
    // generic_error_kind::invalid_configuration, listing the adapters there are; a name matching several picks the
    // first, in `adapters`' order.
    result<rhi::adapter_configuration>
        resolve_adapter(std::string_view setting, std::span<const rhi::adapter_description> adapters);

    struct world_root_options
    {
        // The World's shaders (manifest.yaml and blobs): main passes default_shader_directory
        std::filesystem::path shader_directory;
        // Tests: the D3D12 debug layer, and WARP as a fallback for "auto"
        bool debug_layer = false;
        bool allow_software_adapter = false;
        // Tests: the Zenoh session's configuration instead of effective_session_configuration (loopback endpoints,
        // no multicast)
        std::optional<network::session_configuration> zenoh;
        // Where registered vehicle meshes are written for the asset cache (05 §7.1); empty: a directory of the
        // process under the system's temporary directory, removed at shutdown
        std::filesystem::path vehicle_mesh_directory;
        std::optional<std::filesystem::path> record_hashes; // --record-hashes (05 §13)
    };

    // A telemetry message's counters (02 §5.12): the tiles' residency and prefetch, the GPU's memory (none without a
    // device), and the run's cumulative timings
    std::vector<network::protocol::telemetry_counter> telemetry_counters(
        const world_store_telemetry& store, const std::optional<rhi::memory_budget>& gpu, const run_timings& run);

    // <executable directory>/data/shaders/world, where the build deploys the World's shaders
    std::filesystem::path default_shader_directory(const std::filesystem::path& executable_directory);

    // The prefix a shader-loading failure gets: a startup error that ends the process (05 §12)
    inline constexpr std::string_view shader_loading_step = "the World's shaders could not be loaded";

    class world_root
    {
    public:
        // Creates everything in startup order (05 §12): the RHI device on gpu.adapter (or the report of why there's
        // none), the GPU completion thread, the shader library, the catalogue of worlds.roots, the world store, the
        // sensor models and the step executor, the Zenoh session, the requests, the diagnostics, then the service,
        // which makes the World discoverable. Fails, ending the process, when the hashes' file can't be created, when
        // gpu.adapter names no adapter, when device creation fails for another reason than the capability gate, when
        // the shaders can't be loaded (a missing or broken manifest, a missing blob, a hash mismatch), or when the
        // session can't open.
        static result<std::unique_ptr<world_root>>
            create(const world_configuration& configuration, world_root_options options);

        // 05 §2.1's order: the service (the World disappears), the diagnostics, the request threads, the step executor,
        // then the GPU
        // goes idle, the completion thread stops, the device goes, and the session closes last
        ~world_root();

        world_root(const world_root&) = delete;
        world_root& operator=(const world_root&) = delete;

        const gpu_report& gpu() const noexcept
        {
            return gpu_;
        }

        // Null when no adapter passed the capability gate
        rhi::render_hardware_interface* device() noexcept
        {
            return device_.get();
        }

        const graphics::shader_library& shaders() const noexcept
        {
            return *shaders_;
        }

        world_service& service() noexcept
        {
            return *service_;
        }

        world_store& store() noexcept
        {
            return *store_;
        }

        network::session& session() noexcept
        {
            return *session_;
        }

    private:
        world_root() = default;

        gpu_report gpu_;
        std::optional<network::session> session_;
        // The run, destroyed after the service and before what it uses
        std::unique_ptr<scene::asset_cache> cache_;
        std::unique_ptr<world_store> store_;
        sensors::sensor_model_registry sensor_models_;
        std::unique_ptr<sensors::tile_shapes> tile_shapes_; // null without DXR 1.1
        std::unique_ptr<step_wiring> wiring_; // the Zenoh channels and sinks of each run
        std::unique_ptr<record_hashes> hashes_; // null without --record-hashes
        std::unique_ptr<step_executor> executor_;
        std::unique_ptr<world_requests> requests_;
        std::unique_ptr<request_server> request_server_;
        std::unique_ptr<application::diagnostics_publisher> diagnostics_;
        std::unique_ptr<world_service> service_;
        // Destroyed bottom-up: shaders, then the completion thread, then the device (the destructor idles the GPU
        // first)
        std::unique_ptr<rhi::render_hardware_interface> device_;
        std::unique_ptr<graphics::gpu_completion_thread> completion_thread_;
        std::optional<graphics::shader_library> shaders_;
    };
} // namespace avis::world

#endif
