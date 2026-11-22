#ifndef AVIS_SIMULATION_LOAD_RESULT_H
#define AVIS_SIMULATION_LOAD_RESULT_H

// What loading run files produces (docs/tasks/15-scenario.md §15.3): a file's value with every diagnostic and the
// positions of its key paths, and a whole run as read by load_run (run_files_yaml.h)

#include "avis/simulation/diagnostic.h"
#include "avis/simulation/run_files.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::simulation
{
    // The position of every key path the loader read, for diagnostics found later (validation, 15.5). Paths are those
    // of the diagnostics, role prefix included.
    using path_locations = std::map<std::string, source_location, std::less<>>;

    // The location of path, or of its nearest parent that has one ("hosts[0].spawn" falls back to "hosts[0]")
    std::optional<source_location> locate(const path_locations& locations, std::string_view path);

    template<typename T>
    struct load_result
    {
        std::optional<T> value; // set when there are no errors
        std::vector<diagnostic> diagnostics;
        path_locations locations;
        bool had_comments = false; // saving drops comments (D-07); the Workbench tells the user once

        bool ok() const noexcept
        {
            return value.has_value();
        }
    };

    // A file of the run as read
    template<typename T>
    struct loaded_file
    {
        std::filesystem::path path; // resolved against the referencing file's directory
        bool read = false; // false: it couldn't be read (a diagnostic says why)
        std::string text;
        load_result<T> parsed;
    };

    // A mesh a host setup names, as read
    struct loaded_mesh
    {
        std::filesystem::path path;
        bool read = false;
        std::vector<std::byte> bytes; // for hashing and for the host's load (02 §5.8)
    };

    // One entry of the scenario's hosts, in order
    struct loaded_host
    {
        std::string id;
        loaded_file<host_setup> setup;
        loaded_mesh contact_mesh;
        std::optional<loaded_mesh> display_model;
    };

    struct run_files
    {
        loaded_file<scenario> scenario_file;
        std::optional<loaded_file<world_setup>> world_file; // absent when the scenario didn't parse
        std::vector<loaded_host> hosts;

        // Every file's diagnostics, and a missing referenced file at the reference's path
        std::vector<diagnostic> diagnostics;
    };
} // namespace avis::simulation

#endif
