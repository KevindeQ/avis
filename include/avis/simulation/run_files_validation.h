#ifndef AVIS_SIMULATION_RUN_FILES_VALIDATION_H
#define AVIS_SIMULATION_RUN_FILES_VALIDATION_H

// Local validation of a run (docs/design/04-scenario-and-dataset.md §2.5, 03 §2): the checks that need neither a
// World nor a host, run always, on the run as loaded or as edited in memory. Catalogue checks (15.8) and parameter
// checks (15.7) come on top; the World and the hosts re-validate on load and are the final authority.

#include "avis/simulation/diagnostic.h"
#include "avis/simulation/load_result.h"

#include <cstddef>
#include <string_view>
#include <vector>

namespace avis::simulation
{
    // The bulk-request limit a host setup's contact mesh and display model must fit together (02 §4)
    inline constexpr std::size_t vehicle_mesh_limit = std::size_t{ 32 } << 20; // 32 MiB

    // The number of hosts iteration 2 runs (01 §3); more is a warning, since the protocol allows them
    inline constexpr std::size_t supported_host_count = 1;

    // The visibility group every scenario has (05 §6.3)
    inline constexpr std::string_view shared_visibility_group = "shared";

    // Whether id can be a host id, a visibility group or another key-expression id: non-empty, only [A-Za-z0-9_-]
    // (13.9's network::is_valid_id, without depending on the network component)
    bool is_valid_run_id(std::string_view id) noexcept;

    // Every local problem of the run, in file order within each check. Each diagnostic carries the key path and, when
    // the loader recorded it, the location of that path or of its nearest parent (load_result's locations).
    //
    // A file that didn't parse isn't checked further (its parse diagnostics say why), and nor are the checks that
    // need it. A referenced file that couldn't be read is reported at its reference, unless run.diagnostics already
    // reports it there (load_run does).
    std::vector<diagnostic> validate_local(const run_files& run);

    // The local problems of one host setup, as validate_local finds them: for the Driver Host, which has the setup's
    // text and the meshes but no run. mesh_bytes is the meshes' size together. Paths start with `role`.
    std::vector<diagnostic> validate_host_setup(
        const host_setup& setup,
        std::size_t mesh_bytes,
        const path_locations& locations,
        std::string_view role = "host");
} // namespace avis::simulation

#endif
