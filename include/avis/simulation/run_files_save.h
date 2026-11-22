#ifndef AVIS_SIMULATION_RUN_FILES_SAVE_H
#define AVIS_SIMULATION_RUN_FILES_SAVE_H

// Saving and exporting a run (docs/design/04-scenario-and-dataset.md §2.6, §2.7, D-07): every changed file is
// rewritten in canonical form (format_scenario and the others, run_files_yaml.h) with the IO layer's atomic replace,
// the setups before the scenario, which pins their new hashes.

#include "avis/error.h"
#include "avis/sender_of.h"
#include "avis/simulation/detail/run_write_sender.h"
#include "avis/simulation/load_result.h"
#include "avis/simulation/run_write_plan.h"

#include <filesystem>

namespace avis::io
{
    class io_context;
} // namespace avis::io

namespace avis::simulation
{
    // What a save writes. A file is changed when it wasn't read (a new file) or when its value isn't what its text as
    // read parses to; an unchanged file isn't touched, so its comments stay. A file whose value is absent (it didn't
    // parse or couldn't be read) isn't written.
    //
    // Order and pins (04 §2.6): the world setup and the host setups first, each pinned in the scenario by the hash of
    // the text written; then the scenario, which is changed as soon as a pin is. A host setup used by several hosts is
    // written once. The result's written files have their new text, are read, and are parsed again (their
    // diagnostics replace the old ones in run.diagnostics).
    //
    // Fails with generic_error_kind::invalid_configuration when the scenario has no value, a file to write has no
    // path, or two hosts share a host setup with different values.
    result<run_write_plan> plan_save(const run_files& run);

    // What an export into directory writes (04 §2.7): the scenario and every file it references, the meshes included,
    // in one folder, with each reference rewritten to the file's name there. Names keep the files' own names, made
    // unique with -2, -3, … before the extension; a file referenced twice is written once.
    //
    // A file whose value is the same with its references rewritten is copied byte for byte and keeps its pin; one that
    // changes (rewritten references, or edits not yet saved) is written in canonical form and pinned by its new hash.
    // Meshes are copied and keep their pins. Fails with generic_error_kind::invalid_configuration when a file of the
    // run has no value or wasn't read.
    result<run_write_plan> plan_export(const run_files& run, const std::filesystem::path& directory);

    // Write plan's files in order, each with write_policy::atomic_replace, after creating its directories. Completes
    // with set_value(plan.result), set_error with the first write's failure (earlier files stay written; the one that
    // failed is left as it was) or set_stopped (no further write starts once a stop is requested).
    run_write_sender write_run(io::io_context& context, run_write_plan plan);

    // plan_save, then write_run. Completes with the run as saved; the caller (the run document, 15.10) replaces its
    // run with it. A plan that fails is the sender's set_error.
    run_write_sender save_run(const run_files& run); // avis::runtime::io_context()
    run_write_sender save_run(io::io_context& context, const run_files& run);

    // plan_export, then write_run. Completes with the exported run, as load_run would read it from directory.
    run_write_sender export_run(const run_files& run, const std::filesystem::path& directory);
    run_write_sender export_run(io::io_context& context, const run_files& run, const std::filesystem::path& directory);

    // <file>.autosave next to the file (04 §2.7); the 2-minute timer is the Workbench's
    std::filesystem::path autosave_path(const std::filesystem::path& path);

    static_assert(avis::sender_of<run_write_sender, run_files>);
} // namespace avis::simulation

#endif
