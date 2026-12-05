#ifndef AVIS_WORKBENCH_REPRESENTATION_REPRESENTATION_SYSTEM_H
#define AVIS_WORKBENCH_REPRESENTATION_REPRESENTATION_SYSTEM_H

// The scene representation (docs/design/12-workbench.md §9): step 4 of the tick sequence (08 §9.6), and of every
// presentation republish. It turns the semantic components into helper entities with mesh, material, render_options
// and `represents { owner }`, from a shared library of meshes and materials (shared_assets, material_cache).
//
// Change tracking: the scene's on_construct, on_update and on_destroy signals for display_shape, belief_geometry and
// lidar_points record the entities to revisit, so a tick costs what changed, not the size of the scene. Components
// must be written through emplace, replace or patch for that. A change of the representation settings re-runs the
// entities they affect.
//
// The dynamic meshes (belief geometry chunks, lidar sweeps) share the geometry budget (12 §9.1): whenever one of them
// changes, the budget plans them all, and its reduction level comes back through statistics().
//
// Labels (label_representation) are drawn when the options carry a font atlas. Their text rebuilds are throttled on
// the options' clock, and next_due() says when a deferred one is due.
//
// The selection and visibility flags are the simulation loop's: it applies them after this, to each entity and every
// helper that represents it (task 12.6).
//
// A mesh_asset's glTF (gltf_models) is loaded elsewhere; while one is, next_due() says when to look for it again.
//
// Trails (trail_representation) draw the samples scene::update_trails takes; their blocks share the geometry budget.
// Staleness (stale_representation) runs last, after every other part has written its materials, and swaps them for
// dimmed variants on stale entities.
//
// The world tiles (world_tile_representation) load from the tile cache the options name, and are fetched through what
// set_tile_fetch gives; while loads or fetches run, next_due() says when to look again. view_changed() tells the
// simulation loop when the camera moved enough to change a tile's LOD.
//
// Owned by the simulation thread: the one that first calls update(), checked in debug builds.

#include "fonts/font_atlas.h"
#include "representation/geometry_budget.h"
#include "representation/geometry_representation.h"
#include "representation/gltf_models.h"
#include "representation/helper_geometry.h"
#include "representation/label_representation.h"
#include "representation/lidar_representation.h"
#include "representation/material_cache.h"
#include "representation/representation_settings.h"
#include "representation/scene_representation.h"
#include "representation/shape_representation.h"
#include "representation/shared_assets.h"
#include "representation/stale_representation.h"
#include "representation/trail_representation.h"
#include "representation/world_tile_representation.h"
#include "world_tiles/tile_cache.h"

#include "avis/error.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/scene.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <vector>

namespace avis::workbench::representation
{
    struct representation_options
    {
        // The label font, loaded at startup (fonts::load_font_atlas); null: no labels
        std::shared_ptr<const fonts::font_atlas> font;

        // The time for label throttling; the steady clock when empty. Tests make it up.
        std::function<std::chrono::steady_clock::time_point()> clock;

        // The world tiles' cache, which outlives the system; null: the tiles are drawn as their bounds
        world_tiles::tile_cache* tile_cache = nullptr;
    };

    class representation_system final : public scene_representation
    {
    public:
        // Creates the shared library and the label material in the cache, which must outlive this object
        static result<std::unique_ptr<representation_system>>
            create(scene::asset_cache& assets, representation_options options = {});

        // Disconnects from a scene it's still attached to; the helpers stay in that scene
        ~representation_system() override;

        representation_system(const representation_system&) = delete;
        representation_system& operator=(const representation_system&) = delete;

        // Attaches to the scene on the first call (every entity with a semantic component is then visited); later
        // calls must pass the same scene
        void update(
            scene::scene& scene, const presentation_state& state, avis::simulation::simulation_duration time) override;

        void detach(scene::scene& scene) noexcept override;

        representation_statistics statistics() const noexcept override
        {
            return { .geometry = reduction_ };
        }

        std::vector<stale_change> take_stale_changes() override
        {
            return stale_.take_changes();
        }

        // Labels, and the models and tiles being loaded
        std::optional<std::chrono::steady_clock::time_point> next_due() const noexcept override
        {
            const auto labels = labels_->next_due();
            return labels && models_due_ ? std::min(labels, models_due_) : (models_due_ ? models_due_ : labels);
        }

        void set_tile_fetch(world_tiles::tile_fetch fetch) override
        {
            world_tiles_.set_fetch(std::move(fetch));
        }

        bool view_changed(const scene::scene& scene, const presentation_state& state) override
        {
            return world_tiles_.view_changed(scene, state);
        }

        const world_tile_representation& world_tiles() const noexcept
        {
            return world_tiles_;
        }

        const shared_assets& shared() const noexcept
        {
            return *shared_;
        }

        const material_cache& materials() const noexcept
        {
            return materials_;
        }

        // An entity's display-shape helpers: faces then edges for a box, one part otherwise
        std::span<const scene::entity> parts(scene::entity owner) const noexcept
        {
            return shapes_.parts(owner);
        }

        std::optional<scene::entity> pose_part(const scene::entity owner) const noexcept override
        {
            const std::span<const scene::entity> found = shapes_.parts(owner);
            return found.empty() ? std::nullopt : std::optional{ found.front() };
        }

        const geometry_representation& geometry() const noexcept
        {
            return geometry_;
        }

        const lidar_representation& lidar() const noexcept
        {
            return lidar_;
        }

        const label_representation& labels() const noexcept
        {
            return *labels_;
        }

        const trail_representation& trails() const noexcept
        {
            return trails_;
        }

        const stale_representation& stale() const noexcept
        {
            return stale_;
        }

        // The budget's last plan
        const geometry_reduction& reduction() const noexcept
        {
            return reduction_;
        }

        // null when off
        scene::entity grid() const noexcept
        {
            return helpers_.grid();
        }

        scene::entity axes_gizmo() const noexcept
        {
            return helpers_.axes_gizmo();
        }

    private:
        representation_system(
            scene::asset_cache& assets,
            std::unique_ptr<shared_assets> shared,
            std::unique_ptr<label_representation> labels,
            std::function<std::chrono::steady_clock::time_point()> clock,
            world_tiles::tile_cache* tile_cache);

        void attach(scene::scene& scene);
        void disconnect() noexcept;

        // Signals: the entity is visited at the next update
        void on_shape_changed(entt::registry& registry, scene::entity entity);
        void on_geometry_changed(entt::registry& registry, scene::entity entity);
        void on_lidar_changed(entt::registry& registry, scene::entity entity);

        // Plans every dynamic mesh against the budget and carries the plan out
        void plan_budget(scene::scene& scene, std::uint64_t budget_bytes);

        // Debug check: the calling thread owns this object
        bool check_thread() const noexcept;

        // Each entity once, in a stable order; keeps the vector's capacity
        static std::vector<scene::entity> take_unique(std::vector<scene::entity>& changed);

        std::unique_ptr<shared_assets> shared_;
        material_cache materials_;
        gltf_models models_;
        shape_representation shapes_;
        geometry_representation geometry_;
        lidar_representation lidar_;
        helper_geometry helpers_;
        std::unique_ptr<label_representation> labels_;
        trail_representation trails_;
        stale_representation stale_;
        world_tile_representation world_tiles_;
        std::function<std::chrono::steady_clock::time_point()> clock_;

        scene::scene* scene_ = nullptr; // the attached scene
        std::thread::id owner_thread_;

        // May repeat; deduplicated at update
        std::vector<scene::entity> shapes_changed_;
        std::vector<scene::entity> geometry_changed_;
        std::vector<scene::entity> lidar_changed_;

        // The settings the helpers were built with
        std::optional<box_settings> boxes_;
        std::optional<geometry_settings> budget_;

        std::optional<std::chrono::steady_clock::time_point> models_due_; // when to look for the models and tiles

        geometry_reduction reduction_;
        std::vector<budget_item> items_; // reused by every plan
        std::chrono::steady_clock::time_point last_skip_warning_{};
    };
} // namespace avis::workbench::representation

#endif
