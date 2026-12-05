#ifndef AVIS_WORKBENCH_CONFIGURATION_WORKBENCH_CONFIGURATION_H
#define AVIS_WORKBENCH_CONFIGURATION_WORKBENCH_CONFIGURATION_H

// The Workbench's configuration file, workbench.yaml (docs/design/01-system-architecture.md §7, 12 §8): per machine,
// separate from scenarios. Loaded by main() before the runtime starts, so nothing here uses the runtime's services
// (IO context, logging); files are read and written synchronously. No Qt. The command line (command_line.h) only says
// which file to load.

#include "rendering/render_settings.h"
#include "representation/presentation_state.h"
#include "representation/representation_settings.h"
#include "simulation/last_binding.h"

#include "avis/error.h"
#include "avis/network/session_configuration.h"
#include "avis/runtime_configuration.h"

#include <yaml-cpp/yaml.h>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::workbench::configuration
{
    // `screenshots` (12 §6.3)
    struct screenshot_settings
    {
        struct size
        {
            std::uint32_t width = 3840;
            std::uint32_t height = 2160;

            friend bool operator==(const size&, const size&) = default;
        };

        std::filesystem::path folder; // empty = %USERPROFILE%/Pictures/Avis
        size custom; // the last used custom resolution
        bool include_debug_view = false;

        friend bool operator==(const screenshot_settings&, const screenshot_settings&) = default;
    };

    // `inspection` (12 §8, §11.4): the defaults of what inspects a run
    struct inspection_settings
    {
        // The marker kinds that pause a run (03 §5.3), and model events as "model_event:<name>"
        // (pause_set::from_strings); a scenario's visualization.pause_on replaces them
        std::vector<std::string> pause_on;
        // The values the run history keeps per signal before decimating its oldest half (12 §11.3); at least 4
        std::uint64_t signal_history_limit = 1'000'000;

        friend bool operator==(const inspection_settings&, const inspection_settings&) = default;
    };

    // `tile_cache` (12 §12): where the world tiles' files are kept, and how much they may take
    struct tile_cache_configuration
    {
        std::filesystem::path path; // relative to the executable's directory; empty: tile_cache next to it
        float size_limit_gib = 8.0f;

        friend bool operator==(const tile_cache_configuration&, const tile_cache_configuration&) = default;
    };

    // `local_processes` (12 §13, D-241): a World and a Driver Host the Workbench starts itself. Paths are relative to
    // the executable's directory; an empty executable isn't started.
    struct local_process_configuration
    {
        std::filesystem::path executable;
        std::filesystem::path configuration; // passed as --configuration; empty: none

        friend bool operator==(const local_process_configuration&, const local_process_configuration&) = default;
    };

    struct local_processes_configuration
    {
        bool enabled = false; // start them at startup (Simulation → Start Local Processes starts them anyway)
        local_process_configuration world{ .executable = "avis_world.exe" };
        local_process_configuration driver_host{ .executable = "avis_driver_host.exe" };

        friend bool operator==(const local_processes_configuration&, const local_processes_configuration&) = default;
    };

    // `ui`: what the Workbench remembers between runs (12 §6.2, §8). Window geometry and panel layout are per-user UI
    // state and live in QSettings instead. The Render menu's choices go back into `render` (ao, taa and shadows
    // `enabled`, the tonemapper, the exposure).
    struct ui_settings
    {
        // How many recent files File → Recent keeps
        static constexpr std::size_t maximum_recent_files = 10;

        // What was bound last (12 §6.2): the World's id, and the hosts' own ids by the scenario's
        simulation::last_binding last_used;
        // Most recent first, at most maximum_recent_files, each once (same_recent_file)
        std::vector<std::filesystem::path> recent_files;
        // The View menu's toggles as the last run left them; until one changes, the ones the `representation`
        // section gives (presentation_state::from_settings)
        std::optional<representation::view_toggles> view;

        friend bool operator==(const ui_settings&, const ui_settings&) = default;
    };

    // Puts `file` first in `settings.recent_files`, removing an earlier entry for it, and drops the oldest past
    // maximum_recent_files. An empty path changes nothing.
    void add_recent_file(ui_settings& settings, const std::filesystem::path& file);

    // Whether two recent-file paths name the same file: compared lexically normalised, without case (Windows paths)
    bool same_recent_file(const std::filesystem::path& left, const std::filesystem::path& right);

    // A section kept as written: one whose reader doesn't write it back (`zenoh`), doesn't exist yet
    // (`lockstep`, 12.19), or one the Workbench doesn't know. Null when the file doesn't have it.
    struct raw_section
    {
        YAML::Node node;

        // Same YAML content (compared as written out)
        friend bool operator==(const raw_section& left, const raw_section& right);
    };

    struct workbench_configuration
    {
        runtime_configuration runtime; // the `runtime` and `logging` sections (runtime_configuration::parse)
        rendering::render_settings render; // 11 §14
        representation::representation_settings representation; // 12 §9
        screenshot_settings screenshots; // 12 §6.3
        inspection_settings inspection; // 12 §8
        tile_cache_configuration tile_cache; // 12 §12
        local_processes_configuration local_processes; // 12 §13
        raw_section lockstep; // 02 §6.2, parsed in Part B
        raw_section zenoh; // as written, and
        network::session_configuration network; // what it says (02 §2)
        ui_settings ui;
        // Top-level sections the Workbench doesn't know, as a mapping in file order; written back unchanged on save
        raw_section unknown_sections;

        friend bool operator==(const workbench_configuration& left, const workbench_configuration& right);
    };

    // Parses workbench.yaml's text. A missing section, and every missing key, keeps its default; an empty text gives
    // the defaults. Errors are error_domain::parse and read "<source_name>:<line>:<column>: <key path>: <message>",
    // for example "workbench.yaml:12:16: render.shadows.cascades: expected 1 to 4, got 6". Pure: safe on any thread.
    result<workbench_configuration>
        parse_workbench_configuration(std::string_view yaml_text, std::string_view source_name = {});

    // The configuration as workbench.yaml text, with every known key and the unknown sections after them.
    // parse_workbench_configuration reads it back to an equal configuration. Comments aren't kept.
    std::string to_yaml_text(const workbench_configuration& configuration);

    // Writes to_yaml_text to `path`, creating its directory, through a temporary file renamed over it.
    // Errors are error_domain::io.
    result<void>
        save_workbench_configuration(const workbench_configuration& configuration, const std::filesystem::path& path);

    struct loaded_configuration
    {
        workbench_configuration configuration;
        bool created = false; // the file didn't exist: these are the defaults, written out once
        std::optional<error> save_failure; // when created, why the defaults couldn't be written (not fatal)
    };

    // Reads and parses `path`. A missing file gives the defaults and writes them to `path`; failing to write them is
    // reported in save_failure, not as an error. An unreadable file is error_domain::io, a malformed one
    // error_domain::parse with the path as the source name.
    result<loaded_configuration> load_workbench_configuration(const std::filesystem::path& path);

    // The configuration file's name, in the executable's directory without --configuration. The build deploys the
    // checked-in default (data/workbench.yaml) there.
    inline constexpr std::string_view default_configuration_file_name = "workbench.yaml";

    // workbench.yaml in the executable's directory: the only place the Workbench looks without --configuration
    std::filesystem::path default_configuration_path(const std::filesystem::path& executable_directory);

    // The log file: logging.file, relative to the executable's directory, or workbench.log next to the executable
    // when the configuration doesn't name one
    std::filesystem::path resolve_log_file(
        const workbench_configuration& configuration, const std::filesystem::path& executable_directory);

    // The tile cache's folder: tile_cache.path, relative to the executable's directory, or tile_cache next to it
    // A local process's path (executable or configuration) against the executable's directory; empty stays empty
    std::filesystem::path
        resolve_local_path(const std::filesystem::path& path, const std::filesystem::path& executable_directory);

    std::filesystem::path resolve_tile_cache(
        const workbench_configuration& configuration, const std::filesystem::path& executable_directory);
} // namespace avis::workbench::configuration

#endif
