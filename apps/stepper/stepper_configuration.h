#ifndef AVIS_STEPPER_STEPPER_CONFIGURATION_H
#define AVIS_STEPPER_STEPPER_CONFIGURATION_H

// The stepper's configuration file, stepper.yaml (docs/tasks/21-stepper-and-milestone-1.md §21.1). Optional: without
// --configuration and without stepper.yaml next to the executable, the defaults apply.
//
//     zenoh: { ... }                       # network::parse_session_configuration; scouts and connects by default
//     runtime: { io_threads: 1 }
//     logging: { level: info, console: true }
//     lockstep:
//       communication_timeout: 5s          # 02 §7.2 rule 5, as workbench.yaml's
//       bind_timeout: 30s                  # how long to look for the World and the hosts
//       unload_timeout: 5s                 # how long the unload at the end may take
//
// Strict like world.yaml: an unknown key is an error, anywhere but under `runtime` and `logging`.

#include "avis/error.h"
#include "avis/network/session_configuration.h"
#include "avis/runtime_configuration.h"

#include <chrono>
#include <filesystem>
#include <string_view>

namespace avis::stepper
{
    struct lockstep_settings
    {
        std::chrono::milliseconds communication_timeout{ 5000 };
        std::chrono::milliseconds bind_timeout{ 30000 };
        std::chrono::milliseconds unload_timeout{ 5000 };
    };

    struct stepper_configuration
    {
        static constexpr std::string_view default_file_name = "stepper.yaml";

        // Unlike the World and the Driver Host, the stepper connects to the peers scouting finds (like the Workbench)
        network::session_configuration zenoh;
        runtime_configuration runtime = default_runtime_configuration();
        lockstep_settings lockstep;

        // Console logging, no file, one IO thread
        static runtime_configuration default_runtime_configuration();
    };

    // Errors are error_domain::parse and read "<source_name>:<line>:<column>: <key path>: <message>"
    result<stepper_configuration> parse_stepper_configuration(std::string_view yaml_text, std::string_view source_name);

    // The file, with a relative log file made absolute against its directory. A missing file is error_domain::io.
    result<stepper_configuration> load_stepper_configuration(const std::filesystem::path& path);
} // namespace avis::stepper

#endif
