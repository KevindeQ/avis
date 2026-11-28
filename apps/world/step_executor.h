#ifndef AVIS_WORLD_STEP_EXECUTOR_H
#define AVIS_WORLD_STEP_EXECUTOR_H

// The World's run (docs/design/05-world.md §3, §4): the run_executor the service drives. Task 19.6 gives it the load
// and the hosts' registration: load (run_loader.h), register_vehicle (vehicle_registration.h), subscribe
// (subscriptions.h), fixing R once every host has subscribed and starting the first active sets, and unload. The step
// pipeline comes with task 19.9; until then step, resume and replay end with world_fault, though a step closes the
// registration as step 0 will.
//
// Threads: load runs on the step executor's own thread (a long-running pool thread, 05 §2.1). register_vehicle,
// subscribe and unload run on the caller's (the service's), never while a load runs (the service defers them); a
// mutex guards the run for progress(), hosts_ready() and summary(), which any thread may call.

#include "world/run_executor.h"
#include "world/run_loader.h"
#include "world/sensors/sensor_model_registry.h"
#include "world/subscriptions.h"
#include "world/tile_source.h"
#include "world/vehicle_registration.h"
#include "world/work_queue.h"
#include "world/world_catalogue.h"

#include "avis/error.h"
#include "avis/threading/thread_pool.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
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
    struct step_executor_options
    {
        std::string world_id; // the World's, in the sensor keys
        std::vector<world_location> worlds; // world_catalogue's
        bool gpu_supported = false; // gpu_report::features_ok()
        std::string gpu_missing; // why not
        std::size_t contact_mesh_budget = default_contact_mesh_budget;
        // Where registered vehicle meshes are written for the asset cache; emptied when the executor goes
        std::filesystem::path mesh_directory;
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
    };

    class step_executor final : public run_executor
    {
    public:
        // `tiles` and `residency` are the world store's two interfaces; everything given outlives the executor
        static result<std::unique_ptr<step_executor>> create(
            threading::thread_pool& pool,
            tile_source& tiles,
            tile_residency& residency,
            const sensors::sensor_model_registry& sensor_models,
            scene::asset_cache& cache,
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

        void step(network::protocol::world::step_request request, step_completion done) override;
        void resume(network::protocol::world::step_request request, step_completion done) override;
        void replay(network::protocol::world::step_request request, step_completion done) override;

        // Drops the run (02 §5.7); the store keeps its tiles for the next load of the same world
        void unload() override;

        bool hosts_ready() const override;
        run_progress progress() const override;

        std::optional<run_summary> summary() const;

        // Waits until the first active sets that the last subscription started are resident (or failed); returns
        // at once when none is pending. Step 0 (task 19.9) waits here.
        result<void> wait_first_active_set();

    private:
        struct run_state;

        step_executor(
            tile_source& tiles,
            tile_residency& residency,
            const sensors::sensor_model_registry& sensor_models,
            scene::asset_cache& cache,
            step_executor_options options);

        void run_load(std::string session_id, network::protocol::world::load_request request, load_completion done);
        void fix_active_radius(run_state& run);
        void not_yet(network::protocol::world::step_request request, step_completion done);

        tile_source& tiles_;
        tile_residency& residency_;
        const sensors::sensor_model_registry& sensor_models_;
        scene::asset_cache& cache_;
        const step_executor_options options_;
        std::unique_ptr<work_queue> queue_;

        mutable std::mutex mutex_;
        std::unique_ptr<run_state> run_; // null without a run
        bool loading_ = false;
        std::chrono::steady_clock::time_point operation_start_;

        // The first active sets' ensure_active, while it's pending
        std::mutex active_mutex_;
        std::condition_variable active_changed_;
        bool active_pending_ = false;
        result<void> active_result_;
    };
} // namespace avis::world

#endif
