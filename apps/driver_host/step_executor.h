#ifndef AVIS_DRIVER_HOST_STEP_EXECUTOR_H
#define AVIS_DRIVER_HOST_STEP_EXECUTOR_H

// The step executor (docs/design/05a-driver-host.md §5, §10.1): a long-running thread of the pool that owns the run. It
// loads and unloads it, and every model call, creation and destruction included, happens on it. The phases come with
// task 20.6; until then they're faults.

#include "application/work_queue.h"
#include "driver_host/model/registry.h"
#include "driver_host/run_executor.h"
#include "driver_host/run_load.h"

#include "avis/error.h"
#include "avis/network/session.h"
#include "avis/threading/thread_pool.h"

#include <stdexec/execution.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace avis::driver_host
{
    struct step_executor_options
    {
        const model::model_registry* models = nullptr; // nullptr: the built-in ones
        output_interfaces output;
        tile_payload_cache* tiles = nullptr; // not nullptr
        unsigned suggested_thread_count = 1;
    };

    class step_executor final : public run_executor
    {
    public:
        // Starts the executor's thread on `pool`. `session`, the models, the interfaces and the tiles outlive it. Fails
        // with the pool's errors.
        static result<std::unique_ptr<step_executor>>
            start(network::session& session, threading::thread_pool& pool, step_executor_options options);

        // Ends a World request in progress, waits for the operation to finish (a model that hangs holds it up), and
        // drops the run
        ~step_executor() override;

        step_executor(const step_executor&) = delete;
        step_executor& operator=(const step_executor&) = delete;

        void load(run_binding binding, network::protocol::host::load_request request, load_completion done) override;
        void advance(network::protocol::world_host::advance_request request, advance_completion done) override;
        void observe(network::protocol::world_host::observe_request request, observe_completion done) override;
        void replay(network::protocol::world_host::host_phase phase, std::uint64_t step, completion done) override;
        void unload(completion done) override;
        std::vector<std::string> set_layers(std::vector<std::string> enabled) override;
        run_progress progress() const override;

    private:
        using clock = std::chrono::steady_clock;

        step_executor(network::session& session, step_executor_options options);

        void begin(network::protocol::world_host::host_phase phase);
        void end();

        network::session* session_;
        step_executor_options options_;
        stdexec::inplace_stop_source stop_;

        mutable std::mutex mutex_;
        network::protocol::world_host::host_phase phase_ = network::protocol::world_host::host_phase::loading;
        clock::time_point phase_start_{};
        std::optional<clock::duration> phase_duration_{ clock::duration::zero() }; // once the phase has ended
        std::vector<std::string> enabled_layers_;

        std::unique_ptr<loaded_run> run_; // the executor thread's
        std::unique_ptr<application::work_queue> queue_;
    };
} // namespace avis::driver_host

#endif
