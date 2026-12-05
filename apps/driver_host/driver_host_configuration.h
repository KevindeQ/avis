#ifndef AVIS_DRIVER_HOST_DRIVER_HOST_CONFIGURATION_H
#define AVIS_DRIVER_HOST_DRIVER_HOST_CONFIGURATION_H

// The Driver Host's configuration file, driver_host.yaml (docs/design/01-system-architecture.md §7, 05a §10): per
// machine, independent of the Workbench's and the World's files and of run files. Loaded by main() before the runtime
// starts, so nothing here uses the runtime's services; the file is read synchronously. The command line
// (command_line.h) overrides some of it.
//
//     host_id: host-a
//     zenoh: { ... }                                  # network::parse_session_configuration
//     runtime: { io_threads: 1, parallel_workers: 0, thread_pool_capacity: 0 }
//     logging: { level: info, file: ./logs/driver_host.log, console: true }
//     tile_cache: { path: ./cache/tiles, size_limit: 4GiB }
//     debug: { enabled: false, zenoh_lease: 1h }
//     watchdog: { hang_dump_after: 60s }
//
// It's strict, like world.yaml: an unknown key is an error, anywhere but under `runtime` and `logging`
// (runtime_configuration::parse's sections).

#include "application/configuration.h"

#include "avis/error.h"
#include "avis/network/session_configuration.h"
#include "avis/runtime_configuration.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace avis::driver_host
{
    using application::debug_settings;

    // `tile_cache` (05a §5.2)
    struct tile_cache_settings
    {
        // Absolute, or relative to the configuration file's directory (resolve_paths)
        std::filesystem::path path{ "cache/tiles" };
        std::uint64_t size_limit = std::uint64_t{ 4 } << 30; // bytes on disk

        friend bool operator==(const tile_cache_settings&, const tile_cache_settings&) = default;
    };

    // `watchdog` (05a §8)
    struct watchdog_settings
    {
        // A minidump is written when one model call has run this long; never in debug mode
        std::chrono::milliseconds hang_dump_after{ 60'000 };

        friend bool operator==(const watchdog_settings&, const watchdog_settings&) = default;
    };

    // `testing`, only in builds with AVIS_BUILD_TEST_MODELS (docs/tasks/21-stepper-and-milestone-1.md §21.3); without
    // it the key is unknown. A deliberately slow host, so the determinism tests change timing and arrival order.
    struct testing_settings
    {
        std::chrono::milliseconds observe_delay{ 0 }; // slept on the step executor before each observe

        friend bool operator==(const testing_settings&, const testing_settings&) = default;
    };

    struct driver_host_configuration
    {
        // The process's id in avis/host/{host_id}, for discovery only: in a session the host takes the scenario's id
        // (A-96, 02 §5.3). network::keys::is_valid_id.
        std::string host_id{ default_host_id };
        // `zenoh`. A host answers scouting but connects to nobody (02 §2), so scouting.multicast.autoconnect is []
        // unless the file says otherwise.
        network::session_configuration zenoh = application::default_session_configuration();
        // `runtime` and `logging` (runtime_configuration::parse), with the host's defaults where the file is silent:
        // one IO thread, console output on, and the log file logs/driver_host.log
        runtime_configuration runtime = default_runtime_configuration();
        tile_cache_settings tile_cache;
        debug_settings debug;
        watchdog_settings watchdog;
        testing_settings testing;

        static constexpr std::string_view default_host_id = "host-a";
        static constexpr std::size_t default_io_threads = 1;
        static constexpr std::string_view default_log_file = "logs/driver_host.log";

        static runtime_configuration default_runtime_configuration();

        friend bool operator==(const driver_host_configuration& left, const driver_host_configuration& right);
    };

    // Parses driver_host.yaml's text. Every missing section and key keeps its default; an empty text gives the
    // defaults. Errors are error_domain::parse and read "<source_name>:<line>:<column>: <key path>: <message>", for
    // example "driver_host.yaml:12:20: watchdog.hang_dump_after: expected a positive duration such as 500ms, 5s, 2min
    // or 1h, got '5'". Paths are kept as written. Pure: safe on any thread.
    result<driver_host_configuration>
        parse_driver_host_configuration(std::string_view yaml_text, std::string_view source_name = {});

    // Makes the relative paths (the tile cache and the log file) absolute against `base`, normally the configuration
    // file's directory
    void resolve_paths(driver_host_configuration& configuration, const std::filesystem::path& base);

    // Reads and parses `path`; relative paths in it are resolved against its directory. An unreadable or missing
    // file is error_domain::io, a malformed one error_domain::parse with the path as the source name.
    result<driver_host_configuration> load_driver_host_configuration(const std::filesystem::path& path);

    // The configuration file's name in the executable's directory, where the build deploys data/driver_host.yaml and
    // where the host looks without --configuration
    inline constexpr std::string_view default_configuration_file_name = "driver_host.yaml";

    std::filesystem::path default_configuration_path(const std::filesystem::path& executable_directory);

    // The Zenoh settings the host opens its session with: `zenoh`, with the lease raised to debug.zenoh_lease in debug
    // mode (05a §9)
    network::session_configuration effective_session_configuration(const driver_host_configuration& configuration);
} // namespace avis::driver_host

#endif
