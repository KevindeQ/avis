#ifndef AVIS_WORKBENCH_SIMULATION_OPEN_RUN_PROVIDER_H
#define AVIS_WORKBENCH_SIMULATION_OPEN_RUN_PROVIDER_H

// What Start asks for a run (docs/tasks/12-workbench.md §12.21, §12.25): the run editor's open run with the World and
// hosts the connection thread bound, as a network_run.
//
// - The GUI hands over a copy of the run after each change, with why Start can't go ahead with it (changed files not
//   accepted, local errors: run_file_model::start_refusal), or none.
// - prepare() refuses without a run, with that refusal, without a bound World, or when a scenario host has no bound
//   host in its slot. Otherwise it builds the World's load request and each host's from the run files
//   (run_files_protocol.h), with the debug modes from the describes, the meshes by content hash, the scenario's
//   pause_on and plots, and creates the run on the connection thread's session.
//
// Threads: set_run and set_connections on the GUI thread, prepare on the simulation thread.

#include "simulation/lockstep_run.h"

#include "avis/error.h"
#include "avis/simulation/load_result.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace avis::workbench::simulation
{
    class connection_thread;
    struct connection_state;

    class open_run_provider final : public run_provider
    {
    public:
        struct timeouts
        {
            std::chrono::milliseconds communication{ 5000 };
            std::chrono::milliseconds long_step_notice{ 2000 };
        };

        explicit open_run_provider(timeouts limits = {}) : limits_{ limits } {}

        // The open run, and why Start can't use it; null: no run
        void set_run(std::shared_ptr<const avis::simulation::run_files> run, std::optional<std::string> refusal);

        // The connection thread, once it started; it outlives every prepare()
        void set_connections(connection_thread* connections) noexcept
        {
            connections_.store(connections);
        }

        result<std::unique_ptr<lockstep_run>> prepare(std::function<void()> wake) override;

        // The run's settings for the bound processes, without the session: what prepare() hands network_run::create
        static result<network_run_settings> make_settings(
            const avis::simulation::run_files& run, const connection_state& connections, timeouts limits = {});

    private:
        timeouts limits_;
        std::atomic<connection_thread*> connections_{ nullptr };

        mutable std::mutex mutex_; // guards the two below
        std::shared_ptr<const avis::simulation::run_files> run_;
        std::optional<std::string> refusal_;
    };
} // namespace avis::workbench::simulation

#endif
