#ifndef AVIS_DRIVER_HOST_STEP_EXECUTOR_H
#define AVIS_DRIVER_HOST_STEP_EXECUTOR_H

// The step executor (docs/design/05a-driver-host.md §5, §10.1): a long-running thread of the pool that owns the run. It
// loads and unloads it, runs the phases of its steps, and every model call, creation and destruction included, happens
// on it.
//
// advance k: the model moves the vehicle, and its report is checked (02a §3.2). observe k: the step's samples are
// waited for and decoded, the model perceives and decides, and what it wrote is published before the completion. What
// can't go on is a host_fault with the reason, and the service makes sure that only a load or an unload follows it. The
// service also checks the order of the phases and keeps their replies; the executor keeps the stream messages of the
// last observe for a repeat (02a §3.5).

#include "application/work_queue.h"
#include "driver_host/model/registry.h"
#include "driver_host/record_hashes.h"
#include "driver_host/run_executor.h"
#include "driver_host/run_load.h"

#include "avis/error.h"
#include "avis/network/session.h"
#include "avis/threading/thread_pool.h"

#include <stdexec/execution.hpp>

#include <chrono>
#include <cstdint>
#include <map>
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
        watchdog* calls = nullptr; // of the model; nullptr: they aren't watched
        unsigned suggested_thread_count = 1;
        record_hashes* hashes = nullptr; // --record-hashes
        std::chrono::milliseconds observe_delay{ 0 }; // testing.observe_delay: slept before each observe
    };

    // What the run's steps cost so far, for telemetry (02 §5.12)
    struct run_timings
    {
        std::uint64_t steps = 0; // observed
        std::uint64_t requests = 0; // the model's, to the World
        std::uint64_t stream_messages = 0; // published, repeats not counted
        std::uint64_t stream_bytes = 0;
        std::map<std::string, std::uint64_t> phases; // microseconds, by the replies' names
    };

    class step_executor final : public run_executor
    {
    public:
        // Starts the executor's thread on `pool`. `session` and what the options refer to outlive it. Fails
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

        // The loaded run's, or the last one's. Any thread.
        run_timings timings() const;

    private:
        using clock = std::chrono::steady_clock;

        step_executor(network::session& session, step_executor_options options);

        network::protocol::world_host::advance_reply
            run_advance(const network::protocol::world_host::advance_request& request);
        network::protocol::world_host::observe_reply
            run_observe(const network::protocol::world_host::observe_request& request);
        result<network::protocol::vehicle_state>
            advance_model(const network::protocol::world_host::advance_request& request);
        result<void> observe_model(
            const network::protocol::world_host::observe_request& request, network::protocol::phase_timings& timings);
        result<void> publish(std::uint64_t step, network::protocol::phase_timings& timings);

        // A phase ended: its timings, and its line in the hashes
        template<typename Reply>
        void account(const Reply& reply);

        std::vector<std::string> enabled_layers() const;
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
        run_timings timings_; // the run's

        std::unique_ptr<loaded_run> run_; // the executor thread's
        std::unique_ptr<application::work_queue> queue_;
    };
} // namespace avis::driver_host

#endif
