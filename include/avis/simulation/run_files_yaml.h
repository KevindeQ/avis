#ifndef AVIS_SIMULATION_RUN_FILES_YAML_H
#define AVIS_SIMULATION_RUN_FILES_YAML_H

// Loading run files from YAML (docs/design/04-scenario-and-dataset.md §1, §2.5). Every problem is reported, with
// file:line:column and a key path; unknown keys are warnings and are kept. yaml-cpp stays private to the library.

#include "avis/sender_of.h"
#include "avis/simulation/detail/run_load_sender.h"
#include "avis/simulation/diagnostic.h"
#include "avis/simulation/load_result.h"
#include "avis/simulation/run_files.h"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace avis::io
{
    class io_context;
} // namespace avis::io

namespace avis::simulation
{
    // The type key and version of a run file
    struct run_file_header
    {
        run_file_kind kind = run_file_kind::scenario;
        int version = 0;

        bool operator==(const run_file_header&) const = default;
    };

    // From the type key on the first line that isn't empty or a comment ("avis_world_setup: 1"); nullopt when that
    // line isn't a type key
    std::optional<run_file_header> detect_run_file_kind(std::string_view text);

    // Parse one file. source_name is the file name in locations. role starts the diagnostics' paths: none for the
    // scenario ("hosts[0].setup"), "world" for the world setup, the host's id (or "host") for a host setup.
    //
    // The type key must be the file's own with this build's version; an avis_scenario: 1 file is refused with a message
    // that iteration-1 scenarios aren't converted. A YAML syntax error is one error diagnostic with yaml-cpp's
    // location, and parsing stops there.
    load_result<scenario> parse_scenario(std::string_view text, std::string_view source_name);
    load_result<world_setup>
        parse_world_setup(std::string_view text, std::string_view source_name, std::string_view role = "world");
    load_result<host_setup>
        parse_host_setup(std::string_view text, std::string_view source_name, std::string_view role = "host");

    // --- Canonical saving (04 §2.7, D-07) ---

    // A file as YAML in canonical form, which parses back to the same value:
    // - keys in 04 §2.2–§2.4's order; unknown keys at the end of the map they were found in, as they were read
    // - required keys and the simulation settings always; other keys only when they differ from what leaving them out
    //   means (an absent optional, an empty text or list, a default)
    // - canonical literals (15.1): durations in their largest whole unit, angles with their unit (bare radians in a
    //   mount), hashes as 16 lowercase digits, numbers in their shortest exact form
    // - maps and lists of maps in block style, lists of scalars in flow style, parameter blocks in block style
    // Comments aren't kept (D-07). The text ends with a newline.
    std::string format_scenario(const scenario& value);
    std::string format_world_setup(const world_setup& value);
    std::string format_host_setup(const host_setup& value);

    // --- A whole run ---

    // Reads the scenario, then its world setup and every host setup, then the meshes each host setup names, through
    // the IO layer, and parses on the parallel scheduler. A missing (or unreadable) referenced file is a diagnostic at
    // the reference's path (hosts[0].setup), not a failure of the load. Completes with set_error only when the scenario
    // itself can't be read, and with set_stopped on a stop request.
    run_load_sender load_run(std::filesystem::path scenario_path); // avis::runtime::io_context()
    run_load_sender load_run(io::io_context& context, std::filesystem::path scenario_path);

    static_assert(avis::sender_of<run_load_sender, run_files>);
} // namespace avis::simulation

#endif
