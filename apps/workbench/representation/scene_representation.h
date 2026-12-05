#ifndef AVIS_WORKBENCH_REPRESENTATION_SCENE_REPRESENTATION_H
#define AVIS_WORKBENCH_REPRESENTATION_SCENE_REPRESENTATION_H

// Step 4 of the tick sequence (docs/design/08-scene-management.md §9.6, 12 §9): what turns the scene's semantic
// components into meshes and materials. The simulation thread calls it on every tick and every presentation republish.
// Task 12.8's representation_system implements it; tests use fakes.

#include "representation/geometry_budget.h"
#include "world_tiles/tile_fetcher.h"

#include "avis/scene/scene.h"
#include "avis/scene/types.h"
#include "avis/simulation/time.h"

#include <chrono>
#include <optional>
#include <vector>

namespace avis::workbench::representation
{
    struct presentation_state;

    // The root entity the Workbench's own helpers (grid, axes gizmo, trails) live under (08 §4.2). The simulation
    // loop creates it; the representation finds it by this name.
    inline constexpr const char* helpers_group_name = "helpers";

    // What the representation reports with the scene statistics (08 §8.5, 12 §9.1)
    struct representation_statistics
    {
        geometry_reduction geometry; // the budget's reduction level

        friend bool operator==(const representation_statistics&, const representation_statistics&) = default;
    };

    // An entity that became stale or fresh (08 §8.4), for the scene tree's marker and the inspector
    struct stale_change
    {
        scene::object_id id = 0;
        bool stale = false; // false also when a stale entity was destroyed

        friend bool operator==(const stale_change&, const stale_change&) = default;
    };

    class scene_representation
    {
    public:
        virtual ~scene_representation() = default;

        // On the simulation thread, after the tick's transforms (step 2) and trails (step 3) or, for a republish, with
        // the transforms of the last tick. `time` is the simulation time of the snapshot that follows (the tick's, or
        // the last tick's for a republish); staleness is measured against it. May create, change and destroy helper
        // entities and call set_local on them; the caller updates the transforms after it (step 5).
        virtual void update(
            scene::scene& scene, const presentation_state& state, avis::simulation::simulation_duration time) = 0;

        // The scene is about to be destroyed: drop whatever ties this object to it (signal connections). The scene
        // destroys the helpers itself. update() isn't called after this.
        virtual void detach(scene::scene& scene) noexcept
        {
            static_cast<void>(scene);
        }

        // As of the last update()
        virtual representation_statistics statistics() const noexcept
        {
            return {};
        }

        // The entities that became stale or fresh since the last call (08 §8.4); the simulation loop posts them to
        // the GUI after each publish
        virtual std::vector<stale_change> take_stale_changes()
        {
            return {};
        }

        // A helper that draws `owner` and moves rigidly with it (its display shape's first part), whose snapshot
        // instance gives the follow camera the owner's drawn pose (12 §5); nullopt when there's none
        virtual std::optional<scene::entity> pose_part(scene::entity owner) const noexcept
        {
            static_cast<void>(owner);
            return std::nullopt;
        }

        // What fetches the world tiles the tile cache lacks (12 §12): the run's World, set by the simulation loop when
        // a run starts. Empty: only cached tiles load.
        virtual void set_tile_fetch(world_tiles::tile_fetch fetch)
        {
            static_cast<void>(fetch);
        }

        // The view moved (state.view): whether drawing it would change the scene (a world tile's LOD), so that the
        // simulation loop republishes. Doesn't change the scene.
        virtual bool view_changed(const scene::scene& scene, const presentation_state& state)
        {
            static_cast<void>(scene);
            static_cast<void>(state);
            return false;
        }

        // When update() has deferred work that is due without a tick (a label's throttled text, 08 §8.1), on the
        // steady clock; nullopt when there's none. The simulation loop republishes then.
        virtual std::optional<std::chrono::steady_clock::time_point> next_due() const noexcept
        {
            return std::nullopt;
        }

    protected:
        scene_representation() = default;
        scene_representation(const scene_representation&) = default;
        scene_representation& operator=(const scene_representation&) = default;
    };
} // namespace avis::workbench::representation

#endif
