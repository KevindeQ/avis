#ifndef AVIS_WORLD_WORLD_CONFIGURATION_H
#define AVIS_WORLD_WORLD_CONFIGURATION_H

// The World's configuration file, world.yaml (docs/design/01-system-architecture.md §7, 05 §12): per machine,
// independent of the Workbench's and the hosts' files and of run files. Loaded by main() before the runtime starts, so
// nothing here uses the runtime's services; the file is read synchronously. The command line (command_line.h)
// overrides some of it.
//
//     world_id: world-0
//     worlds: { roots: ["D:/Data/avis/worlds"] }      # world asset packs (04a §6)
//     datasets: { roots: ["D:/Data/avis/packs"] }     # sequence packs, for recorded frames and sensor checks
//     zenoh: { ... }                                  # network::parse_session_configuration
//     lockstep: { host_communication_timeout: 5s, long_step_notice: 2s }
//     world_store: { memory_budget: 8GiB, prefetch_horizon: 2s }
//     gpu: { adapter: auto }                          # auto, an adapter's LUID or a part of its name
//     runtime: { io_threads: 2, parallel_workers: 0, thread_pool_capacity: 0 }
//     logging: { level: info, file: ./logs/world.log, console: true }
//     debug: { enabled: false, zenoh_lease: 1h }
//
// Unlike workbench.yaml, which the Workbench rewrites, world.yaml is only read, so it's strict: an unknown key is an
// error, anywhere but under `runtime` and `logging` (runtime_configuration::parse's sections).

#include "avis/error.h"
#include "avis/network/session_configuration.h"
#include "avis/runtime_configuration.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world
{
    // `lockstep` (02a §3, 02 §5.11)
    struct lockstep_settings
    {
        // How long a host may take to answer advance or observe before it's a host_timeout
        std::chrono::milliseconds host_communication_timeout{ 5'000 };
        // A step running this long is logged and reported in world_status
        std::chrono::milliseconds long_step_notice{ 2'000 };

        friend bool operator==(const lockstep_settings&, const lockstep_settings&) = default;
    };

    // `world_store` (05 §5.1, §3)
    struct world_store_settings
    {
        std::uint64_t memory_budget = std::uint64_t{ 8 } << 30; // resident tiles, CPU and GPU
        std::chrono::milliseconds prefetch_horizon{ 2'000 }; // how far ahead each vehicle's tiles are loaded

        friend bool operator==(const world_store_settings&, const world_store_settings&) = default;
    };

    // `gpu` (05 §2.2, task 19.2)
    struct gpu_settings
    {
        // "auto" prefers an adapter with DXR 1.1; otherwise an adapter's LUID or a part of its name, which
        // world_root resolves when it creates the device
        std::string adapter{ automatic_adapter };

        static constexpr std::string_view automatic_adapter = "auto";

        friend bool operator==(const gpu_settings&, const gpu_settings&) = default;
    };

    // `debug` (05 §10, 05a §9)
    struct debug_settings
    {
        bool enabled = false; // also on with --debug, or when started under a debugger
        std::chrono::milliseconds zenoh_lease{ 3'600'000 }; // the Zenoh lease in debug mode

        friend bool operator==(const debug_settings&, const debug_settings&) = default;
    };

    struct world_configuration
    {
        // The id in avis/world/{world_id} (02 §3): network::keys::is_valid_id
        std::string world_id{ default_world_id };
        // Absolute, or relative to the configuration file's directory (resolve_paths)
        std::vector<std::filesystem::path> world_roots; // worlds.roots: world asset packs
        std::vector<std::filesystem::path> dataset_roots; // datasets.roots: sequence packs as <root>/<recording id>/
        // `zenoh`. A World answers scouting but connects to nobody (02 §2), so scouting.multicast.autoconnect is []
        // unless the file says otherwise.
        network::session_configuration zenoh = default_session_configuration();
        lockstep_settings lockstep;
        world_store_settings world_store;
        gpu_settings gpu;
        // `runtime` and `logging` (runtime_configuration::parse), with the World's defaults where the file is silent:
        // two IO threads, console output on, and the log file logs/world.log
        runtime_configuration runtime = default_runtime_configuration();
        debug_settings debug;

        static constexpr std::string_view default_world_id = "world-0";
        static constexpr std::size_t default_io_threads = 2;
        static constexpr std::string_view default_log_file = "logs/world.log";

        static network::session_configuration default_session_configuration();
        static runtime_configuration default_runtime_configuration();

        friend bool operator==(const world_configuration& left, const world_configuration& right);
    };

    // Parses world.yaml's text. Every missing section and key keeps its default; an empty text gives the defaults.
    // Errors are error_domain::parse and read "<source_name>:<line>:<column>: <key path>: <message>", for example
    // "world.yaml:12:31: lockstep.host_communication_timeout: expected a positive duration such as 500ms, 5s, 2min or
    // 1h, got '5'". Paths are kept as written. Pure: safe on any thread.
    result<world_configuration>
        parse_world_configuration(std::string_view yaml_text, std::string_view source_name = {});

    // Makes the relative paths (the roots and the log file) absolute against `base`, normally the configuration
    // file's directory
    void resolve_paths(world_configuration& configuration, const std::filesystem::path& base);

    // Reads and parses `path`; relative paths in it are resolved against its directory. An unreadable or missing
    // file is error_domain::io, a malformed one error_domain::parse with the path as the source name.
    result<world_configuration> load_world_configuration(const std::filesystem::path& path);

    // The configuration file's name in the executable's directory, where the build deploys data/world.yaml and where
    // the World looks without --configuration
    inline constexpr std::string_view default_configuration_file_name = "world.yaml";

    std::filesystem::path default_configuration_path(const std::filesystem::path& executable_directory);

    // The Zenoh settings the World opens its session with: `zenoh`, with the lease raised to debug.zenoh_lease in
    // debug mode (05 §10)
    network::session_configuration effective_session_configuration(const world_configuration& configuration);
} // namespace avis::world

#endif
