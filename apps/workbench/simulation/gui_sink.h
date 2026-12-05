#ifndef AVIS_WORKBENCH_SIMULATION_GUI_SINK_H
#define AVIS_WORKBENCH_SIMULATION_GUI_SINK_H

// The simulation → GUI path (docs/design/12-workbench.md §4, 08 §7). The simulation thread calls it with value types;
// the Qt side (ui/simulation_bridge) forwards each call to the GUI thread with a queued call, and tests record them.
// Every call comes from the simulation thread and must not block.

#include "representation/scene_representation.h"
#include "simulation/lockstep_coordinator.h"
#include "simulation/lockstep_status.h"
#include "simulation/remote_logs.h"
#include "simulation/run_history.h"

#include "avis/scene/bounds.h"
#include "avis/scene/reflection.h"
#include "avis/scene/scene.h"
#include "avis/scene/statistics.h"
#include "avis/scene/types.h"
#include "avis/simulation/time.h"

#include <Eigen/Geometry>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace avis::workbench::simulation
{
    // The entity the follow camera chases (12 §5): the selected vehicle, otherwise the primary one
    struct follow_target
    {
        scene::object_id id = 0; // 0 = none
        std::optional<scene::aabb> bounds; // world bounds of what it draws (08 §8.3); none when it draws nothing
        // A drawn instance that moves rigidly with the target, whose interpolated pose the follow camera reads from the
        // snapshot (the target itself when it has a mesh, otherwise its shape's first part; 0 = none), and where the
        // target sits relative to it: world(target)⁻¹ · world(instance)
        scene::object_id pose_instance = 0;
        Eigen::Affine3f target_from_instance = Eigen::Affine3f::Identity();

        friend bool operator==(const follow_target& left, const follow_target& right)
        {
            const bool same_bounds = left.bounds.has_value() == right.bounds.has_value() &&
                                     (!left.bounds || (left.bounds->minimum == right.bounds->minimum &&
                                                       left.bounds->maximum == right.bounds->maximum));
            return left.id == right.id && same_bounds && left.pose_instance == right.pose_instance &&
                   left.target_from_instance.matrix() == right.target_from_instance.matrix();
        }
    };

    // The clock states of 03 §3
    enum class clock_state : std::uint8_t
    {
        stopped,
        loading,
        running,
        paused
    };

    // What the simulation bar shows (12 §6): the clock, and what drives it
    struct simulation_status
    {
        clock_state state = clock_state::stopped;
        // No Driver: Part A's local scene (the demo scene, or nothing, ticks). The bar says "local scene" for the
        // Driver's status light.
        bool local = true;
        avis::simulation::step_index step = 0;
        std::optional<avis::simulation::step_index> step_count; // from the Driver's load (Part B); none: open-ended
        avis::simulation::simulation_duration time{ 0 }; // t_k of the last committed step
        double effective_speed = 0.0; // s_effective (03 §5.1); 0 unless running

        // Part B: the World first, then the hosts (the status lights), what a long step waits for ("Waiting for
        // host-a: advance, 12 s"), why the clock is paused ("contact_start at step 42") and the banner's failure
        std::vector<process_state> processes;
        std::string long_step;
        std::string paused_by;
        std::optional<run_failure> failure;

        friend bool operator==(const simulation_status&, const simulation_status&) = default;
    };

    // What a finished load says about the run (12.26, the World and host panels): the World's reply (the run frame,
    // the step count, the hosts it placed) and each host's (effective parameters, sensors), in scenario order
    struct run_details
    {
        std::optional<network::protocol::world::load_reply> world;
        std::vector<std::string> host_ids; // the scenario's hosts, in order
        std::vector<std::optional<network::protocol::host::load_reply>> hosts; // one per host_ids
    };

    class gui_sink
    {
    public:
        virtual ~gui_sink() = default;

        // The scene tree's changes since the last call, after a structural change. Never empty.
        virtual void tree_changed(std::vector<scene::tree_change> changes) = 0;

        // The selected entity, at up to 20 Hz while it changes, or nullopt once the selection is cleared
        virtual void selected_entity_changed(std::optional<scene::reflected_entity> entity) = 0;

        // At 2 Hz (08 §8.5), with the representation's reduction level (12 §9.1)
        virtual void statistics_changed(
            const scene::scene_statistics& statistics,
            const representation::representation_statistics& representation) = 0;

        // When the target changes, and when its extent changes
        virtual void follow_target_changed(const follow_target& target) = 0;

        // The entities that became stale or fresh (08 §8.4), after the publish that changed them. Never empty. The
        // scene tree's marker and the inspector's flag both come from the set these changes keep.
        virtual void stale_changed(std::vector<representation::stale_change> changes) = 0;

        // The clock's status, at startup and whenever it changes (a step, a state change)
        virtual void status_changed(const simulation_status& status) = 0;

        // The run history (12 §11.3, §11.4), which the GUI keeps: a run started (the history starts over), a step
        // committed, a marker outside a step (a host_fault with its failure). Sinks that don't keep one ignore them.
        virtual void history_started(const history_start& /*start*/) {}
        virtual void history_appended(history_step /*step*/) {}
        virtual void history_marker_added(history_marker /*marker*/) {}

        // The World's and hosts' log records since the last call (02 §5.12), oldest first. Never empty.
        virtual void logs_received(std::vector<remote_log> /*logs*/) {}

        // Debug layers (12 §11.2): a run started with each host's layers on (the scenario's visualization.layers), and
        // a host's layers became known (new in the stream, or a `layers` reply's known_layers)
        virtual void layers_started(std::vector<host_layers> /*enabled*/) {}
        virtual void layers_known(host_layers /*known*/) {}

        // A load finished (12.25): the World's and hosts' diagnostics, for the problems list. Also when empty, so the
        // last load's go.
        virtual void load_problems_received(std::vector<load_problem> /*problems*/) {}

        // A load succeeded (12.26): what the World and the hosts replied, for their panels
        virtual void run_details_received(run_details /*details*/) {}

        // The World's and hosts' latest telemetry since the last call (02 §5.12), one per source. Never empty.
        virtual void telemetry_received(std::vector<remote_telemetry> /*telemetry*/) {}

    protected:
        gui_sink() = default;
        gui_sink(const gui_sink&) = default;
        gui_sink& operator=(const gui_sink&) = default;
    };
} // namespace avis::workbench::simulation

#endif
