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

#include "world/world_configuration.h"

#include "avis/error.h"
#include "avis/log.h"

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace avis::world
{
    struct command_line_options
    {
        std::optional<std::filesystem::path> configuration; // --configuration <path>
        std::optional<std::string> world_id; // --world-id <id>
        std::optional<log_level> level; // --log-level <level>
        std::optional<std::filesystem::path> record_hashes; // --record-hashes <file> (05 §13, task 19.16)
        bool debug = false; // --debug (05 §10)
        bool help = false; // --help: print the usage and exit
    };

    // Reads the options from the command line's arguments, without the program name. "--option <value>" and
    // "--option=<value>" are both accepted, and the last one wins. An unknown argument, a missing value, an invalid
    // world id or level is generic_error_kind::invalid_configuration with a message naming the option.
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
