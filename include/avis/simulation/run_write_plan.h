#ifndef AVIS_SIMULATION_RUN_WRITE_PLAN_H
#define AVIS_SIMULATION_RUN_WRITE_PLAN_H

// What saving or exporting a run writes (docs/tasks/15-scenario.md §15.6): the files in order, and the run as it is
// once they're all written. plan_save and plan_export (run_files_save.h) make one without touching the disk; write_run
// carries it out.

#include "avis/simulation/load_result.h"

#include <cstddef>
#include <filesystem>
#include <vector>

namespace avis::simulation
{
    struct planned_write
    {
        std::filesystem::path path;
        std::vector<std::byte> bytes;
    };

    struct run_write_plan
    {
        std::vector<std::filesystem::path> directories; // created (with their parents) before the first write
        std::vector<planned_write> writes; // in order: the meshes, the world setup, the host setups, the scenario last

        // The run as it is once every write succeeded: the written files' text, parse and pins, and its paths
        run_files result;
    };
} // namespace avis::simulation

#endif
