#ifndef AVIS_STEPPER_COMMAND_LINE_H
#define AVIS_STEPPER_COMMAND_LINE_H

// The stepper's command line (docs/design/13-build-and-quality.md §6, docs/tasks/21-stepper-and-milestone-1.md §21.1):
//
//     avis_stepper --scenario <file> [--world <id>] [--host <scenario id>=<process id>]...
//                  [--steps N | --until-marker <kind>[,<kind>...]] [--connect <endpoint>]...
//                  [--configuration stepper.yaml] [--record-hashes <file>] [--record-timings <file>]
//                  [--log-level trace|debug|info|warn|error] [--help]
//
// "--option <value>" and "--option=<value>" are both accepted. --host and --connect add up; for the other options the
// last one wins.

#include "avis/error.h"
#include "avis/log.h"
#include "avis/simulation/pause_on_marker.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::stepper
{
    struct command_line_options
    {
        std::filesystem::path scenario; // --scenario, required unless --help
        std::optional<std::string> world; // --world: the World's id; none: the only one found
        std::map<std::string, std::string> hosts; // --host: the process id per scenario host id; others: the same id
        std::optional<std::uint64_t> steps; // --steps: stop after this many committed steps (at least 1)
        std::optional<simulation::pause_set> until_marker; // --until-marker: stop at the first of these markers
        std::vector<std::string> connect; // --connect: Zenoh endpoints, added to the configuration's
        std::optional<std::filesystem::path> configuration; // --configuration
        std::optional<std::filesystem::path> record_hashes; // --record-hashes
        std::optional<std::filesystem::path> record_timings; // --record-timings
        std::optional<log_level> level; // --log-level
        bool help = false; // --help, -h, /?
    };

    // Reads the arguments, without the program name. An unknown argument, a missing or invalid value, a missing
    // --scenario, or --steps with --until-marker is generic_error_kind::invalid_configuration naming the option.
    result<command_line_options> parse_command_line(std::span<const std::wstring> arguments);

    // The usage text --help prints
    std::string_view usage();
} // namespace avis::stepper

#endif
