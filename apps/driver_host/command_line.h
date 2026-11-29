#ifndef AVIS_DRIVER_HOST_COMMAND_LINE_H
#define AVIS_DRIVER_HOST_COMMAND_LINE_H

// The Driver Host's command line (docs/design/05a-driver-host.md §10, 01 §7):
//
//     avis_driver_host.exe [--configuration driver_host.yaml] [--host-id <id>]
//                          [--log-level trace|debug|info|warn|error] [--record-hashes <file>]
//                          [--debug] [--help]
//
// main() reads it first: --configuration says which driver_host.yaml to load, and the other options override what it
// says (apply_command_line). There's no session flag: the host waits to be discovered and connected (02 §2).

#include "application/command_line.h"
#include "driver_host/driver_host_configuration.h"

#include "avis/error.h"

#include <span>
#include <string>
#include <string_view>

namespace avis::driver_host
{
    using command_line_options = application::command_line; // `id` is --host-id

    // application::parse_command_line with --host-id
    result<command_line_options> parse_command_line(std::span<const std::wstring> arguments);

    // The usage text --help prints
    std::string_view usage();

    // `configuration` with the command line's overrides: the host id, the log level for every logger (the per-logger
    // levels are dropped) and debug mode. --configuration and --record-hashes aren't configuration.
    driver_host_configuration
        apply_command_line(driver_host_configuration configuration, const command_line_options& options);

    // Debug mode (05a §9): --debug, debug.enabled, or started under a debugger. Doesn't change determinism.
    bool debug_mode(const driver_host_configuration& configuration, bool debugger_present);
} // namespace avis::driver_host

#endif
