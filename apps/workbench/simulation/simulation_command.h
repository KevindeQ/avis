#ifndef AVIS_WORKBENCH_SIMULATION_SIMULATION_COMMAND_H
#define AVIS_WORKBENCH_SIMULATION_SIMULATION_COMMAND_H

// What the GUI sends the simulation thread (docs/design/12-workbench.md §4, §4.1), through command_queue. Value
// types, so a command can be built on any thread.
//
// - Simulation commands drive the clock (03 §3) through the tick controller (task 12.21).
// - Presentation commands change only what's shown. They work in every clock state, and the simulation thread
//   republishes the snapshot after them (03 §4.4).

#include "representation/presentation_state.h"
#include "representation/representation_settings.h"

#include "avis/network/protocol/common_types.h"
#include "avis/scene/snapshot.h"
#include "avis/scene/types.h"
#include "avis/simulation/pause_on_marker.h"

#include <string>
#include <variant>
#include <vector>

namespace avis::workbench::simulation
{
    // ---- simulation commands (03 §3) ----

    struct start_simulation
    {};

    struct pause_simulation
    {};

    struct resume_simulation
    {};

    struct single_step
    {};

    struct stop_simulation
    {};

    struct set_speed
    {
        double scale = 1.0; // 0.1 to 10; ignored with maximum
        bool maximum = false; // as fast as the Driver allows
    };

    // The banner's Retry Step: re-sends the failed step (02 §7.2 rule 2)
    struct retry_step
    {};

    // The banner's Reload Run: stop, then start again from step 0 with the same run
    struct reload_run
    {};

    // Simulation → Pause On, and a new run's pause_on (03 §5.3)
    struct set_pause_on
    {
        avis::simulation::pause_set pauses;
    };

    // ---- presentation commands (12 §4.1) ----

    struct select_entity
    {
        scene::object_id id = 0; // a helper selects its owner (`represents`)
    };

    struct clear_selection
    {};

    struct set_entity_visibility
    {
        scene::object_id id = 0;
        bool visible = true;
    };

    struct set_category_visibility
    {
        scene::entity_category category = scene::entity_category::object;
        bool visible = true;
    };

    struct set_helper_visibility
    {
        representation::helper_kind helper = representation::helper_kind::grid;
        bool visible = true;
    };

    struct set_representation_settings
    {
        representation::representation_settings settings;
    };

    struct set_category_labels
    {
        scene::entity_category category = scene::entity_category::object;
        bool enabled = true;
    };

    struct set_category_trails
    {
        scene::entity_category category = scene::entity_category::vehicle;
        bool enabled = true;
    };

    struct set_entity_trail
    {
        scene::object_id id = 0;
        bool enabled = true;
    };

    struct set_staleness
    {
        bool enabled = false;
    };

    // The scenario's `visualization` section (sun, sky)
    struct set_visualization
    {
        scene::environment_settings environment;
    };

    // Destroys every Driver entity, so the scene keeps only the Workbench's helpers
    struct reset_scene
    {};

    // The scenario's visualization.lidar (colour mode, point size). Unlike the sun and the sky, it changes in every
    // clock state: a new mode recolours the kept sweeps (new mesh versions).
    struct set_lidar_view
    {
        representation::lidar_view view;
    };

    // A host's debug layers (12 §11.2): `hidden`'s entities are hidden at once (kept in the scene), and `enabled` is
    // sent to the host, which publishes those from its next step (02 §5.9)
    struct set_debug_layers
    {
        std::string host;
        std::vector<std::string> enabled;
        std::vector<std::string> hidden;
    };

    // A host's ideal_objects boxes on or off (12 §11.1): the World publishes them, so it's the Workbench's own toggle,
    // sent to no one. A run starts with them off.
    struct set_objects_shown
    {
        std::string host;
        bool shown = false;
    };

    // View → World tiles (12 §12): the LOD bias and the debug colouring. A presentation setting, in any clock state.
    struct set_world_tile_view
    {
        representation::world_tile_view view;
    };

    // A host's lidar shown in 3D or not (12 §11.1, the host panel's Show in 3D): a shown lidar holds the commit. The
    // choice is kept by host and sensor name, across loads.
    struct set_lidar_shown
    {
        std::string host;
        std::string sensor;
        bool shown = false;
    };

    // A one-shot lidar capture from a world pose (12 §11.1, 02a §9), the viewport's Capture: the points are drawn on a
    // temporary helper, replaced by the next capture and removed when a run starts. Needs a loaded run.
    struct capture_lidar
    {
        std::string model; // a lidar model of the World's catalogue
        network::protocol::pose pose; // the sensor frame in the run frame
        std::string parameters; // the model's parameters (YAML); empty: its defaults
    };

    // The sensor check (05 §8.5): after each committed step, and at once, a capture of the host's lidar from its pose
    // with the recorded frame, the two point sets drawn together. An empty host turns it off.
    struct set_sensor_check
    {
        std::string host;
        std::string sensor;
        std::string model;
        std::string parameters; // the sensor's effective model parameters (YAML)
    };

    using simulation_command = std::variant<
        start_simulation,
        pause_simulation,
        resume_simulation,
        single_step,
        stop_simulation,
        set_speed,
        retry_step,
        reload_run,
        set_pause_on,
        select_entity,
        clear_selection,
        set_entity_visibility,
        set_category_visibility,
        set_helper_visibility,
        set_representation_settings,
        set_category_labels,
        set_category_trails,
        set_entity_trail,
        set_staleness,
        set_visualization,
        reset_scene,
        set_lidar_view,
        set_debug_layers,
        set_objects_shown,
        set_world_tile_view,
        set_lidar_shown,
        capture_lidar,
        set_sensor_check>;

    // True for the commands that drive the clock
    constexpr bool is_simulation_command(const simulation_command& command) noexcept
    {
        return command.index() <= 8;
    }
} // namespace avis::workbench::simulation

#endif
