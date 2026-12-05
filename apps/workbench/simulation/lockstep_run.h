#ifndef AVIS_WORKBENCH_SIMULATION_LOCKSTEP_RUN_H
#define AVIS_WORKBENCH_SIMULATION_LOCKSTEP_RUN_H

// One run's network side as the simulation loop drives it (docs/tasks/12-workbench.md §12.21): the lockstep
// coordinator, the scene stream and the sensor observer of a bound World and its hosts. The loop carries out
// tick_controller's actions through it and hands back what it reports; tests use a scripted one.
//
// - lockstep_run: load, step, unload and the coordinator's events; take() gives a completed step's messages.
// - run_provider: what Start asks for a run. It checks the run files and the binding first (local validation, pins
//   accepted, a bound World and every host, matching API majors), and a refusal is Start's.
// - network_run: the real one, over the Zenoh endpoints of the bound processes.
//
// Threads: everything is the simulation thread's, except `wake`, which the network side calls from any thread when it
// has news for update().

#include "simulation/lockstep_coordinator.h"
#include "simulation/lockstep_watches.h"
#include "simulation/remote_logs.h"
#include "simulation/scene_applier.h"
#include "simulation/scene_stream.h"
#include "simulation/sensor_capture.h"
#include "simulation/sensor_observer.h"

#include "avis/any_sender_of.h"
#include "avis/error.h"
#include "avis/network/protocol/world/asset.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/session.h"
#include "avis/simulation/pause_on_marker.h"
#include "avis/simulation/time.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace avis::workbench::simulation
{
    class lockstep_run
    {
    public:
        using clock = std::chrono::steady_clock;

        virtual ~lockstep_run() = default;

        // The scenario's timestep, and its pause_on list when it has one (03 §5.3)
        virtual avis::simulation::simulation_duration delta_time() const = 0;
        virtual std::optional<avis::simulation::pause_set> pause_on() const = 0;

        // The host setups' meshes by hash, for scene_applier (02 §6.2)
        virtual std::unordered_map<std::uint64_t, std::filesystem::path> mesh_files() const = 0;

        // tick_controller's send_load (a reload too), send_step and send_unload. A refusal sends nothing.
        virtual result<void> load(clock::time_point now) = 0;
        virtual result<void> step(const network::protocol::world::step_request& request, clock::time_point now) = 0;
        virtual void unload(clock::time_point now) = 0;

        virtual std::vector<lockstep_event> update(clock::time_point now) = 0;
        virtual std::optional<clock::time_point> next_due() const = 0;

        // For the simulation bar
        virtual std::vector<process_state> statuses(clock::time_point now) const = 0;
        virtual std::string long_step_text(clock::time_point now) const = 0;

        // A completed step's messages, in the order to apply them (02 §7.3)
        virtual result<std::vector<stream_message>> take(const network::protocol::world::step_result& result) = 0;

        // The lidars and objects the 3D view shows (12.20); null when there's nothing to observe
        virtual sensor_observer* observer() noexcept = 0;

        // The plots the scenario opens at start (visualization.plots, 12 §11.3): signal names per plot
        virtual std::vector<std::vector<std::string>> plots() const
        {
            return {};
        }

        // A step taking longer than this gets a long_step marker (12 §11.4)
        virtual std::chrono::milliseconds long_step_notice() const
        {
            return std::chrono::milliseconds{ 2000 };
        }

        // The World's and hosts' log records since the last call (02 §5.12)
        virtual std::vector<remote_log> take_logs()
        {
            return {};
        }

        // The World's and hosts' latest telemetry since the last call (02 §5.12)
        virtual std::vector<remote_telemetry> take_telemetry()
        {
            return {};
        }

        // Each host's debug layers to publish (12 §11.2), in scenario order: the scenario's visualization.layers, then
        // what set_layers changed. A load (a reload too) sends them.
        virtual std::vector<host_layers> layers() const
        {
            return {};
        }

        // Sends `layers` to the host (02 §5.9); its reply comes from update() as layers_answered. Fails, sending
        // nothing, for a host that isn't the run's.
        virtual result<void> set_layers(std::string_view /*host*/, std::vector<std::string> /*enabled*/)
        {
            return {};
        }

        // A world tile's glTF from the run's World (`asset`, 02 §5.10; 12.24). By default, none.
        virtual any_sender_of<network::protocol::world::asset_reply>
            fetch_tile(std::uint64_t /*tile_id*/, std::uint8_t /*lod*/, std::uint64_t /*hash*/)
        {
            return stdexec::just_error(make_error(generic_error_kind::logic_error, "this run has no World to ask"));
        }

        // The scenario's visualization.environment.sun when it isn't the world's (12 §12)
        virtual std::optional<network::protocol::world::sun_override> sun_override() const
        {
            return std::nullopt;
        }

        // A one-shot capture from the run's World, with its payloads (02a §9; 12.28). By default, none.
        virtual any_sender_of<capture_result> capture(const network::protocol::world_host::capture_request& /*request*/)
        {
            return stdexec::just_error(make_error(generic_error_kind::logic_error, "this run has no World to ask"));
        }

    protected:
        lockstep_run() = default;
        lockstep_run(const lockstep_run&) = default;
        lockstep_run& operator=(const lockstep_run&) = default;
    };

    class run_provider
    {
    public:
        virtual ~run_provider() = default;

        // A run of the open scenario with the bound processes, for Start. `wake` is for the run to call from any
        // thread. Fails with why Start can't go ahead.
        virtual result<std::unique_ptr<lockstep_run>> prepare(std::function<void()> wake) = 0;

    protected:
        run_provider() = default;
        run_provider(const run_provider&) = default;
        run_provider& operator=(const run_provider&) = default;
    };

    struct network_run_settings
    {
        std::string session_id;
        lockstep_peers peers; // the bound World and hosts, in scenario order
        run_request request; // what the scenario loads
        avis::simulation::simulation_duration delta_time = avis::simulation::default_delta_time;
        std::optional<avis::simulation::pause_set> pause_on;
        std::vector<std::vector<std::string>> plots; // visualization.plots
        std::unordered_map<std::uint64_t, std::filesystem::path> mesh_files;
        std::chrono::milliseconds communication_timeout{ 5000 }; // workbench.yaml → lockstep
        std::chrono::milliseconds long_step_notice{ 2000 };
        // Each shown lidar's committed samples (sensor_observer_options::committed): the stepper's hashes
        std::function<void(const committed_sample&)> sample_committed;
    };

    class network_run final : public lockstep_run
    {
    public:
        // Subscribes to the scene streams, the shown sensors and the watches on `session`, which outlives the run
        static result<std::unique_ptr<network_run>>
            create(network::session& session, network_run_settings settings, std::function<void()> wake);

        ~network_run() override;

        avis::simulation::simulation_duration delta_time() const override
        {
            return settings_.delta_time;
        }

        std::optional<avis::simulation::pause_set> pause_on() const override
        {
            return settings_.pause_on;
        }

        std::unordered_map<std::uint64_t, std::filesystem::path> mesh_files() const override
        {
            return settings_.mesh_files;
        }

        result<void> load(clock::time_point now) override;
        result<void> step(const network::protocol::world::step_request& request, clock::time_point now) override;
        void unload(clock::time_point now) override;
        std::vector<lockstep_event> update(clock::time_point now) override;
        std::optional<clock::time_point> next_due() const override;
        std::vector<process_state> statuses(clock::time_point now) const override;
        std::string long_step_text(clock::time_point now) const override;
        result<std::vector<stream_message>> take(const network::protocol::world::step_result& result) override;

        sensor_observer* observer() noexcept override
        {
            return observer_.get();
        }

        std::vector<std::vector<std::string>> plots() const override
        {
            return settings_.plots;
        }

        std::chrono::milliseconds long_step_notice() const override
        {
            return settings_.long_step_notice;
        }

        std::vector<remote_log> take_logs() override;
        std::vector<remote_telemetry> take_telemetry() override;
        std::vector<host_layers> layers() const override;
        result<void> set_layers(std::string_view host, std::vector<std::string> enabled) override;

        any_sender_of<network::protocol::world::asset_reply>
            fetch_tile(const std::uint64_t tile_id, const std::uint8_t lod, const std::uint64_t hash) override
        {
            return settings_.peers.world->asset(tile_id, lod, hash);
        }

        std::optional<network::protocol::world::sun_override> sun_override() const override
        {
            return settings_.request.world.sun_override;
        }

        any_sender_of<capture_result> capture(const network::protocol::world_host::capture_request& request) override
        {
            return request_capture(settings_.peers.world, request);
        }

    private:
        explicit network_run(network_run_settings settings) : settings_{ std::move(settings) } {}

        network_run_settings settings_;
        std::function<void()> wake_;
        // The subscribers' activity goes to the coordinator once it's there
        std::atomic<lockstep_coordinator*> activity_{ nullptr };
        // Destroyed bottom up: the watches and the subscribers call the coordinator, so they go first; the stream holds
        // the observer as its condition
        std::unique_ptr<lockstep_coordinator> coordinator_;
        std::unique_ptr<sensor_observer> observer_;
        std::unique_ptr<scene_stream> stream_;
        std::unique_ptr<lockstep_watches> watches_;
        std::unique_ptr<remote_logs> logs_;
    };
} // namespace avis::workbench::simulation

#endif
