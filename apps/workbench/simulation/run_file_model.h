#ifndef AVIS_WORKBENCH_SIMULATION_RUN_FILE_MODEL_H
#define AVIS_WORKBENCH_SIMULATION_RUN_FILE_MODEL_H

// The open run as the File menu works on it (docs/design/04-scenario-and-dataset.md §2.5–§2.7, 12 §6.1): a
// run_document with New, Open, Save, Save As, Export Run and Revert, the autosave, the changed files and the problems
// list's diagnostics. The run editor (ui/run_editor_model) edits the document through its setters; this class does
// the files.
//
// - Open reads the run with load_run; its changed files (pins that no longer match, 04 §2.6) are listed until
//   accept_changes(), and Start is refused until then (start_refusal).
// - Save writes every changed file (save_run): a new world or host setup that has no path yet gets one next to the
//   scenario (<scenario>.world.yaml, <host id>.host.yaml). A scenario without a path can't be saved: Save As first.
// - Save As saves one file at a new path, with the references to it rewritten, then saves the run.
// - The autosave writes <file>.autosave next to each dirty file every 2 minutes and on a fatal error (12.16's hook),
//   from the files' values in canonical form; nothing when nothing is dirty. A file without a path has none.
// - problems(): validate_local, then validate_against_catalogues once the World's catalogue is known, then the
//   World's and hosts' load diagnostics of the last Start (cleared by an edit of the run, an open or a new run).
//
// Opening, saving and exporting wait for the IO layer on the caller's thread: the files are small.
//
// Threads: one (the GUI's).

#include "avis/error.h"
#include "avis/simulation/catalogue.h"
#include "avis/simulation/diagnostic.h"
#include "avis/simulation/run_document.h"
#include "avis/simulation/run_file_hash.h"

#include <chrono>
#include <filesystem>
#include <optional>
#include <vector>

namespace avis::io
{
    class io_context;
} // namespace avis::io

namespace avis::workbench::simulation
{
    class run_file_model
    {
    public:
        using clock = std::chrono::steady_clock;

        static constexpr std::chrono::minutes autosave_interval{ 2 };

        // The context outlives the model. Starts with a new run.
        explicit run_file_model(io::io_context& io);

        avis::simulation::run_document& document() noexcept
        {
            return document_;
        }

        const avis::simulation::run_document& document() const noexcept
        {
            return document_;
        }

        // The scenario's path; empty for a new run never saved
        const std::filesystem::path& scenario_path() const noexcept
        {
            return document_.files().scenario_file.path;
        }

        // Whether any file is dirty
        bool dirty() const;

        // The predicate the document's setters check, kept across New and Open
        void set_editing_allowed(avis::simulation::run_document::editing_predicate predicate);

        void new_run();

        // Replaces the run with the one at path. Fails, keeping the run, when the scenario can't be read.
        result<void> open(const std::filesystem::path& path);

        // Reads the scenario's files again, dropping the edits. Fails for a run never saved.
        result<void> revert();

        result<void> save();
        result<void> save_as(avis::simulation::document_file file, const std::filesystem::path& path);

        // The run into directory (04 §2.7); the open run stays as it is
        result<void> export_to(const std::filesystem::path& directory);

        // ---- Changed files (04 §2.6)

        // The pins whose file changed since it was pinned
        std::vector<avis::simulation::pin_status> changed_files() const;
        bool changes_pending() const;
        // Accepts them: the next save writes the new pins. Returns how many were accepted.
        std::size_t accept_changes();

        // Why Start can't go ahead with this run, or nullopt: changed files, local errors
        std::optional<std::string> start_refusal() const;

        // ---- Autosave

        bool autosave_due(clock::time_point now) const;

        // Writes the dirty files' autosaves and restarts the interval. Returns the files written; a failed write is
        // logged.
        std::vector<std::filesystem::path> autosave(clock::time_point now);

        // ---- Problems

        void set_catalogues(
            std::optional<avis::simulation::world_catalogue> world,
            std::vector<avis::simulation::host_catalogue> hosts);

        // The World's and hosts' load diagnostics, located in the run (from_world_diagnostics, from_host_diagnostics)
        void set_load_problems(std::vector<avis::simulation::diagnostic> problems);

        // The run was edited: the load diagnostics no longer apply
        void edited();

        std::vector<avis::simulation::diagnostic> problems() const;

        const std::optional<avis::simulation::world_catalogue>& world_catalogue() const noexcept
        {
            return world_catalogue_;
        }

        const std::vector<avis::simulation::host_catalogue>& host_catalogues() const noexcept
        {
            return host_catalogues_;
        }

    private:
        void replace(avis::simulation::run_document document);
        // Gives each never-saved setup a path next to the scenario
        void name_new_files();

        io::io_context& io_;
        avis::simulation::run_document document_;
        avis::simulation::run_document::editing_predicate editing_allowed_;
        std::optional<avis::simulation::world_catalogue> world_catalogue_;
        std::vector<avis::simulation::host_catalogue> host_catalogues_;
        std::vector<avis::simulation::diagnostic> load_problems_;
        std::optional<clock::time_point> last_autosave_;
    };
} // namespace avis::workbench::simulation

#endif
