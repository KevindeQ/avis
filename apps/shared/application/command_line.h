#ifndef AVIS_SHARED_APPLICATION_COMMAND_LINE_H
#define AVIS_SHARED_APPLICATION_COMMAND_LINE_H

// The command line of the headless applications (docs/design/01-system-architecture.md §7): the World's and the Driver
// Host's differ only in the option that names the process.
//
//     [--configuration <file>] [--<id option> <id>] [--log-level trace|debug|info|warn|error]
//     [--record-hashes <file>] [--debug] [--help]

#include "avis/error.h"
#include "avis/log.h"
#include "avis/runtime_configuration.h"

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace avis::application
{
    struct command_line
    {
        std::optional<std::filesystem::path> configuration; // --configuration <path>
        std::optional<std::string> id; // the id option's, network::keys::is_valid_id
        std::optional<log_level> level; // --log-level <level>
        std::optional<std::filesystem::path> record_hashes; // --record-hashes <file>
        bool debug = false; // --debug
        bool help = false; // --help, -h, /?
    };

    // Reads the options from the command line's arguments, without the program name; `id_option` is "--world-id" or
    // "--host-id". "--option <value>" and "--option=<value>" are both accepted, and the last one wins. An unknown
    // argument, a missing value, an invalid id or level is generic_error_kind::invalid_configuration with a message
    // naming the option.
    result<command_line> parse_command_line(std::span<const std::wstring> arguments, std::wstring_view id_option);

    // --log-level: the level of every logger (the per-logger levels are dropped)
    void apply_log_level(runtime_configuration& runtime, std::optional<log_level> level);
} // namespace avis::application

#endif
