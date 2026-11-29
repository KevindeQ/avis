#ifndef AVIS_WORLD_STEP_EXECUTOR_H
#define AVIS_WORLD_STEP_EXECUTOR_H

// The World's run (docs/design/05-world.md §3, §3.1, §4): the run_executor the service drives. The load and the
// hosts' registration (task 19.6): load (run_loader.h), register_vehicle (vehicle_registration.h), subscribe
// (subscriptions.h), fixing R once every host has subscribed and starting the first active sets, and unload. The step
// pipeline (task 19.9), in 05 §3's order, calling components and nothing else:
//   0. the active set around each vehicle's current pose (phase loading while a tile loads);
//   1. the actors at t_k;
//   2. advance k to every host (host_coordinator);
//   3. each report checked (network's vehicle_report.h; a violation is host_fault), the vehicles placed, their contacts
//      (contact_stage), and state k composed: from here requests answer from k (composed_state.h);
//   4. the lockstep samples at t_k (sensor_stage), published before observe;
//   5. observe k to every host, with its sensor ranges and contacts;
//   6. the World's scene stream (scene_publisher), with what the hosts' requests added to it (request_journal);
//   7. the step_result: sources (the World, then each host in host-index order), sensor ranges and timings.
// What a step is wired to (the host channels, the sinks, the stages) step_wiring makes at step 0, once the hosts and
// their subscriptions are fixed. The last step's result, scene stream messages, samples and observe requests are
// the retry cache: replay re-publishes them with their original sequences and re-sends observe k, so the hosts
// re-publish theirs from their caches (02 §7.2 rule 2, 02a §3.5); no component is called again.
//
// Threads: load and every step operation run on the step executor's own thread (a long-running pool thread, 05
// §2.1), one stage at a time: a stage that waits (the active set, a host phase) ends, and its completion posts the
// next stage to the thread, so the host channels' timeouts run on it too. register_vehicle and subscribe run on the
// caller's (the service's), never while an operation runs; unload runs on the executor's thread and waits. A mutex
// guards the run for progress(), hosts_ready() and summary(); current_state() reads without a lock.

#include "application/work_queue.h"
#include "world/composed_state.h"
#include "world/host_coordinator.h"
#include "world/record_hashes.h"
#include "world/requests/request_journal.h"
#include "world/requests/run_access.h"
#include "world/run_executor.h"
#include "world/run_loader.h"
#include "world/sensors/sensor_model_registry.h"
#include "world/step_wiring.h"
#include "world/subscriptions.h"
#include "world/tile_source.h"
#include "world/vehicle_registration.h"
#include "world/world_catalogue.h"

#include "avis/error.h"
#include "avis/threading/thread_pool.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::io
{
    class io_context;
} // namespace avis::io

namespace avis::scene
{
    class asset_cache;
} // namespace avis::scene

namespace avis::world
{
    struct scene_frame;

    struct step_executor_options
    {
        std::string world_id; // the World's, in the sensor keys
        std::vector<world_location> worlds; // world_catalogue's
        bool gpu_supported = false; // gpu_report::features_ok()
        std::string gpu_missing; // why not
        std::size_t contact_mesh_budget = default_contact_mesh_budget;
        record_hashes* hashes = nullptr; // --record-hashes; outlives the executor
        // Where registered vehicle meshes are written for the asset cache; emptied when the executor goes
        std::filesystem::path mesh_directory;
    };

    // What the run's steps cost so far, for telemetry (02 §5.12)
    struct run_timings
    {
        std::uint64_t steps = 0; // committed
        std::uint64_t stream_messages = 0; // published, the World's own
        std::uint64_t stream_bytes = 0;
        // Microseconds per phase: the World's under an empty host, then each host's
        std::map<std::pair<std::string, std::string>, std::uint64_t> phases;
    };

    // What the run holds, for tests and the log
    struct run_summary
    {
        struct host
        {
            std::string host_id;
            network::protocol::entity_id vehicle = network::protocol::no_entity;
            network::protocol::vehicle_state initial_state;
            bool registered = false;
            bool subscribed = false;
            std::size_t contact_triangles = 0;
            network::protocol::world_host::privileged_switches privileged;
            std::vector<run_sensor> sensors;
        };

        std::uint64_t step_count = 0;
        geo::run_frame frame;
        std::vector<host> hosts; // host-index order
        std::optional<double> active_radius_m; // R, once every host has subscribed
        std::optional<double> far_radius_m; // R_far: the largest camera max_distance; none without cameras
        bool registration_closed = false; // step 0 has started
        std::uint64_t next_step = 0; // the step the executor runs next
    };

    class step_executor final : public run_executor, public run_access
    {
    public:
        // `tiles` and `residency` are the world store's two interfaces; everything given outlives the executor
        static result<std::unique_ptr<step_executor>> create(
            threading::thread_pool& pool,
            tile_source& tiles,
            tile_residency& residency,
            const sensors::sensor_model_registry& sensor_models,
            scene::asset_cache& cache,
            step_wiring& wiring,
            step_executor_options options);

        // Waits for a pending load and the first active sets, then stops its thread
        ~step_executor() override;

        step_executor(const step_executor&) = delete;
        step_executor& operator=(const step_executor&) = delete;

        void
            load(std::string session_id, network::protocol::world::load_request request, load_completion done) override;

        // register_vehicle (02a §3.1): not_expected without a run, after step 0, or for a host the load didn't list;
        // version_mismatch for another World–host API major; invalid_mesh from register_vehicle_meshes. A host may
        // register again before step 0: it then subscribes again too.
        network::protocol::world_host::register_vehicle_reply
            register_vehicle(network::protocol::world_host::register_vehicle_request request) override;

        // subscribe (02a §4.5): refused without a run, after step 0, for a host the load didn't list or that hasn't
        // registered, and by subscribe_sensors' checks. Once every host has subscribed, R and R_far are fixed and the
        // first active sets start loading around the spawns (05 §4 step 7).
        network::protocol::world_host::subscribe_reply
            subscribe(network::protocol::world_host::subscribe_request request) override;

        // Step k (05 §3). Step 0 closes the registration and wires the run (step_wiring); a wiring that fails is a
        // world_fault. A step other than the executor's next one is a world_fault too (the service keeps the order).
        // Faults (05 §11): a host's phase gives its status (host_coordinator.h); a report that fails its check
        // host_fault; an active tile that doesn't load, or bad data in a stage, data_error; any other failure and an
        // exception world_fault (step_faults.h). Once the GPU's device was removed, every load is gpu_unsupported.
        void step(network::protocol::world::step_request request, step_completion done) override;

        // The faulted step's pending phase again, to the silent hosts only, then the rest of the step. A pending
        // observe's samples go out again before it.
        void resume(network::protocol::world::step_request request, step_completion done) override;

        // The retry of the last committed step: its samples, observe k to every host (they re-publish theirs from
        // their caches) and its scene stream again, then the cached result
        void replay(network::protocol::world::step_request request, step_completion done) override;

        // Drops the run (02 §5.7); the store keeps its tiles for the next load of the same world
        void unload() override;

        bool hosts_ready() const override;
        run_progress progress() const override;

        std::optional<run_summary> summary() const;

        // The loaded run's; empty without one. Any thread.
        run_timings timings() const;

        // The latest composed state (05 §3.1): k−1 until step k's state is composed, then k; null before step 0's.
        // Any thread, without a lock; what the request threads answer from.
        std::shared_ptr<const composed_state> current_state() const noexcept
        {
            return states_.latest();
        }

        // run_access, what the requests see (requests/run_access.h)
        std::shared_ptr<const run_view> view() const override
        {
            return view_.load();
        }

        std::shared_ptr<const composed_state> latest_state() const override
        {
            return states_.latest();
        }

        // On the executor's thread, between two stages. failed before a step is committed, or without a capture stage.
        void capture(network::protocol::world_host::capture_request request, capture_completion done) override;

        // What the requests add to the steps; the executor's for its lifetime
        request_journal& journal() noexcept
        {
            return journal_;
        }

        // Waits until the first active sets that the last subscription started are resident (or failed); returns
        // at once when none is pending
        result<void> wait_first_active_set();

    private:
        struct run_state;
        struct run_outputs;
        struct step_context;

        step_executor(
            tile_source& tiles,
            tile_residency& residency,
            const sensors::sensor_model_registry& sensor_models,
            scene::asset_cache& cache,
            step_wiring& wiring,
            step_executor_options options);

        void run_load(std::string session_id, network::protocol::world::load_request request, load_completion done);
        void fix_active_radius(run_state& run);
        void publish_view(const run_state* run);
        capture_outcome run_capture(const network::protocol::world_host::capture_request& request);

        // The pipeline's stages, each on the executor's thread; `run_id` drops a completion of an earlier run
        void start_step(network::protocol::world::step_request request, step_completion done);
        void start_resume(network::protocol::world::step_request request, step_completion done);
        void resume_phase(run_state& run, bool advancing);
        void start_replay(network::protocol::world::step_request request, step_completion done);
        result<void> wire(run_state& run);
        void ensure_active_set(run_state& run);
        void after_active_set(std::uint64_t run_id, result<void> outcome);
        void advance_hosts(run_state& run);
        void after_advance(std::uint64_t run_id, phase_result result);
        void after_observe(std::uint64_t run_id, phase_result result);
        void after_replay_observe(std::uint64_t run_id, phase_result result);

        // The run of run_id with a step in progress, or null for a completion of an earlier run
        run_state* current_run(std::uint64_t run_id) noexcept;
        // Runs a stage; an exception ends the step with its fault
        template<typename Stage>
        void guarded(run_state& run, Stage&& stage);
        // Ends the step in progress with a fault; the context stays, for resume
        void fault(
            run_state& run, network::protocol::world::step_status status, std::string host_id, std::string message);
        // With the failure's status (step_faults.h), and its text after `what`
        void fault(run_state& run, std::string_view what, const error& failure);
        void finish_operation();
        void record_step(
            const run_state& run,
            const sensor_step& sensors,
            std::span<const scene_frame> scene,
            const network::protocol::world::step_result& result);
        void enter_phase(run_state& run, network::protocol::world_phase phase);

        tile_source& tiles_;
        tile_residency& residency_;
        const sensors::sensor_model_registry& sensor_models_;
        scene::asset_cache& cache_;
        step_wiring& wiring_;
        const step_executor_options options_;
        std::unique_ptr<application::work_queue> queue_;
        composed_states states_;
        std::atomic<std::shared_ptr<const run_view>> view_;
        request_journal journal_;

        mutable std::mutex mutex_;
        std::unique_ptr<run_state> run_; // null without a run
        std::uint64_t run_count_ = 0;
        std::string gpu_lost_; // why, once the device was removed; the executor's thread's
        run_timings timings_; // the run's
        // The operation in progress, for progress()
        bool operating_ = false;
        network::protocol::world_phase phase_ = network::protocol::world_phase::loading;
        std::chrono::steady_clock::time_point phase_start_;
        std::uint32_t stream_published_ = 0;
        std::uint64_t bytes_published_ = 0;

        // The first active sets' ensure_active, while it's pending
        std::mutex active_mutex_;
        std::condition_variable active_changed_;
        bool active_pending_ = false;
        result<void> active_result_;
    };
} // namespace avis::world

#endif
