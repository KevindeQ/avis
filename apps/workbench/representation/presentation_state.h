#ifndef AVIS_WORKBENCH_REPRESENTATION_PRESENTATION_STATE_H
#define AVIS_WORKBENCH_REPRESENTATION_PRESENTATION_STATE_H

// What the presentation commands (docs/design/12-workbench.md §4.1) have set: the state the scene representation
// (12 §9) draws the scene with. The simulation thread owns it and changes it only between ticks; the representation
// reads it at step 4 of the tick sequence (08 §9.6).

#include "rendering/view_feedback.h"
#include "representation/representation_settings.h"

#include "avis/scene/snapshot.h"
#include "avis/scene/types.h"
#include "avis/simulation/run_files.h"

#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace avis::workbench::representation
{
    enum class helper_kind : std::uint8_t
    {
        grid,
        axes_gizmo
    };

    // How lidar points are coloured (the scenario's visualization.lidar.color_mode, 04 §2.2). A sweep without the
    // channel a mode needs is drawn uniform.
    enum class lidar_color_mode : std::uint8_t
    {
        intensity,
        height, // world z
        ring,
        label, // the class table's id, by class group
        uniform
    };

    // The scenario's visualization.lidar section (04 §2.2): how sweeps look. A presentation setting: it changes in any
    // clock state (set_lidar_view).
    struct lidar_view
    {
        lidar_color_mode color_mode = lidar_color_mode::intensity;
        float point_size = 0.05f; // metres (at least 1 px on screen)

        friend bool operator==(const lidar_view&, const lidar_view&) = default;
    };

    // The scenario's section as the view takes it
    lidar_view make_lidar_view(const avis::simulation::lidar_visualization& visualization) noexcept;

    // The View menu's toggles (12 §6), which workbench.yaml's ui.view keeps between runs (12 §8): the helpers, and
    // visibility, labels and trails per entity category. Per-entity choices aren't kept.
    struct view_toggles
    {
        bool grid = true;
        bool axes_gizmo = true;
        per_category<bool> category_visible{};
        per_category<bool> labels{};
        per_category<bool> trails{};
        bool stale = false;

        friend bool operator==(const view_toggles&, const view_toggles&) = default;
    };

    // View → World tiles (12 §12): a presentation setting, in any clock state (set_world_tile_view)
    struct world_tile_view
    {
        int lod_bias = 0; // −3 to 3
        bool debug_colouring = false; // filled and changed faces, and the actors' height offsets

        friend bool operator==(const world_tile_view&, const world_tile_view&) = default;
    };

    struct presentation_state
    {
        scene::object_id selected = 0; // 0 = nothing selected

        // An entity is visible when its category is and it isn't hidden itself (an entry set to false)
        per_category<bool> category_visible = make_all(true);
        std::unordered_map<scene::object_id, bool> entity_visible;

        bool grid = true;
        bool axes_gizmo = true;

        representation_settings representation;

        // Labels and trails per category (the View menu), and trails per entity (the scene tree's context menu), which
        // win over their category
        per_category<bool> labels = make_all(false);
        per_category<bool> trails = make_all(false);
        std::unordered_map<scene::object_id, bool> entity_trails;

        bool stale = false; // staleness (08 §8.4)

        // The debug layers turned off, per host id (12 §11.2): their entities are hidden. A run starts with none.
        std::unordered_map<std::string, std::unordered_set<std::string>> hidden_layers;

        scene::environment_settings environment; // the scenario's `visualization` section (D-42)
        lidar_view lidar; // the scenario's visualization.lidar
        world_tile_view world_tiles; // its bias starts as representation.world_tiles.lod_bias

        // The main view's camera as the frames report it (rendering::view_feedback); none until the first frame
        std::optional<rendering::view_point> view;

        // The state at startup: labels where they're enabled and have a template, trails where they have a duration,
        // staleness as configured
        static presentation_state
            from_settings(const representation_settings& settings, const scene::environment_settings& environment = {});

        // The View menu's part of the state, and setting it back (the per-entity entries stay)
        view_toggles toggles() const noexcept;
        void apply(const view_toggles& toggles) noexcept;

        // An entity's visibility from these toggles, without its ancestors
        bool visible(scene::object_id id, scene::entity_category category) const noexcept;

        // Whether a host's layer is shown; an empty name is no layer, always shown
        bool layer_visible(std::string_view host, std::string_view layer) const;

        // Whether the entity has a trail: its own entry, otherwise its category
        bool trail(scene::object_id id, scene::entity_category category) const noexcept;

    private:
        static per_category<bool> make_all(bool value) noexcept;
    };
} // namespace avis::workbench::representation

#endif
