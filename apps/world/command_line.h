#ifndef AVIS_WORLD_COMMAND_LINE_H
#define AVIS_WORLD_COMMAND_LINE_H

// The World's command line (docs/design/05-world.md §12, 01 §7):
//
//     avis_world.exe [--configuration world.yaml] [--world-id <id>]
//                    [--log-level trace|debug|info|warn|error] [--record-hashes <file>]
//                    [--debug] [--help]
//
// main() reads it first: --configuration says which world.yaml to load, and the other options override what it says
// (apply_command_line). There's no session flag: the World waits to be discovered and connected (02 §2).

#include "application/command_line.h"
#include "world/world_configuration.h"

#include "avis/error.h"

#include <span>
#include <string>
#include <string_view>

namespace avis::world
{
    using command_line_options = application::command_line; // `id` is --world-id

    // application::parse_command_line with --world-id
    result<command_line_options> parse_command_line(std::span<const std::wstring> arguments);

    // The usage text --help prints
    std::string_view usage();

    // `configuration` with the command line's overrides: the world id, the log level for every logger (the
    // per-logger levels are dropped) and debug mode. --configuration and --record-hashes aren't configuration.
    world_configuration apply_command_line(world_configuration configuration, const command_line_options& options);

    // Debug mode (05 §10): --debug, debug.enabled, or started under a debugger. Doesn't change determinism.
    bool debug_mode(const world_configuration& configuration, bool debugger_present);
} // namespace avis::world

#endif
