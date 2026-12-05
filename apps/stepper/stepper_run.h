#ifndef AVIS_STEPPER_STEPPER_RUN_H
#define AVIS_STEPPER_STEPPER_RUN_H

// The headless stepper (docs/design/13-build-and-quality.md §6, docs/tasks/21-stepper-and-milestone-1.md §21.1): the
// Workbench's side of the protocol without UI or rendering. It reuses the Workbench's pieces, so what it tests is what
// the Workbench runs: the run files' protocol mapping (open_run_provider::make_settings), the lockstep run (the
// coordinator, the scene stream, the sensor observer and the watches), the tick controller at `max` speed, and the
// scene applier on a scene of its own.
//
// - run_stepper: reads the run files, binds the World and the hosts (stepper_session), and runs.
// - run_steps: one load and its steps over a bound session: every lidar the hosts load is observed, so its samples
//   hold each commit and are hashed. It stops at the end of data, after `steps` committed steps, at the first marker
//   of `until_marker`, or at a failure, then unloads.
//
// Threads: the caller's, which must not be one of the runtime's pool threads (it waits).

#include "simulation/lockstep_run.h"
#include "stepper/command_line.h"
#include "stepper/record_hashes.h"
#include "stepper/record_timings.h"
#include "stepper/stepper_configuration.h"

#include "avis/network/session.h"
#include "avis/simulation/pause_on_marker.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace avis::stepper
{
    // The process's exit code
    enum class exit_code : int
    {
        ok = 0, // the end of data or the requested stop
        command_line = 2,
        startup = 3, // the configuration, the run files, the hash file, the runtime
        not_bound = 4, // the World or a host not found or not bound
        load_refused = 5, // the World or a host refused the load
        fault = 6, // a host fault, a lost process, a data error (02 §8): a run that needs a new start
        lockstep_failure = 7 // silence, an incomplete stream, a reply that can't be read
    };

    struct run_outcome
    {
        exit_code code = exit_code::ok;
        std::string message; // what stopped it, for the console
        std::uint64_t committed = 0; // steps committed
        std::optional<std::uint64_t> last_step; // the last committed step
        std::optional<simulation::marker> marker; // the marker it stopped at
        std::chrono::nanoseconds stepping_time{ 0 }; // from the first step's send to the last commit
    };

    struct run_options
    {
        std::optional<std::uint64_t> steps;
        std::optional<simulation::pause_set> until_marker;
        std::chrono::milliseconds unload_timeout{ 5000 };
        record_hashes* hashes = nullptr; // optional; outlives the call
        record_timings* timings = nullptr; // optional; outlives the call
    };

    // One run with the bound processes in `settings`, on `session`
    run_outcome run_steps(
        network::session& session, workbench::simulation::network_run_settings settings, const run_options& options);

    // The whole of the stepper after its command line and configuration: run files, hash file, binding, run
    run_outcome run_stepper(const command_line_options& options, const stepper_configuration& configuration);
} // namespace avis::stepper

#endif
