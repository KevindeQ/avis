#ifndef AVIS_VISUALIZER_REPRESENTATION_STALE_REPRESENTATION_H
#define AVIS_VISUALIZER_REPRESENTATION_STALE_REPRESENTATION_H

// Stale entities drawn dimmed (docs/design/08-scene-management.md §8.4, 12 §9's table). With staleness on (the View
// menu, from representation.stale.enabled at startup), an entity of one of representation.stale.categories whose
// update_stamp::latest() is more than after_seconds older than the simulation time is stale. Its instances, its own
// and those of the helpers that represent it, switch to dimmed variants of their materials, and switch back once an
// update makes it fresh again.
//
// - A variant has the opacity × dimmed_opacity, blended, and the colour desaturated (dimmed_saturation of it kept). It
//   is made once per material, on first use, and cached: 50 stale boxes of one colour share one variant.
// - Evaluated at every update, after the other representations: on a tick, with the tick's time; on a republish, with
//   the same time, so only a toggle or a settings change makes a difference then. The other representations write
//   their base materials, and this pass dims them again.
// - Labels keep their material: dimmed text is hard to read, and the label pass rewrites its material each update.
// - The entities that became stale or fresh are reported (take_changes) for the scene tree's marker.
//
// Owned by the simulation thread.

#include "representation/scene_representation.h"

#include "avis/error.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/assets/material.h"
#include "avis/scene/scene.h"
#include "avis/simulation/time.h"

#include <cstddef>
#include <map>
#include <unordered_map>
#include <vector>

namespace avis::visualizer::representation
{
    struct presentation_state;

    inline constexpr float dimmed_opacity = 0.4f;
    inline constexpr float dimmed_saturation = 0.3f; // of the colour's distance from its luminance

    // The dimmed variant of a material
    scene::material_description dim(const scene::material_description& base);

    class stale_representation
    {
    public:
        explicit stale_representation(scene::asset_cache& assets) : assets_{ assets } {}
        ~stale_representation(); // releases the variants; components keep their own references

        stale_representation(const stale_representation&) = delete;
        stale_representation& operator=(const stale_representation&) = delete;

        // Decides which entities are stale at `time` and gives every instance its base or dimmed material
        void update(scene::scene& scene, const presentation_state& state, avis::simulation::simulation_duration time);

        // Forgets the stale entities without touching the scene (it's about to be destroyed); the variants stay cached
        void clear() noexcept;

        // The entities that became stale or fresh since the last call, in no particular order
        std::vector<stale_change> take_changes();

        bool stale(scene::entity entity) const noexcept
        {
            return stale_.contains(entity);
        }

        std::size_t stale_count() const noexcept
        {
            return stale_.size();
        }

        // The variants made so far
        std::size_t variants() const noexcept
        {
            return variants_.size();
        }

    private:
        // The variant of `base`, made on first use; invalid when it can't be made
        scene::material_handle variant(scene::material_handle base);

        scene::asset_cache& assets_;
        std::map<scene::material_handle, scene::material_handle> variants_; // base → variant (this object's reference)
        std::map<scene::material_handle, scene::material_handle> bases_; // variant → base
        std::unordered_map<scene::entity, scene::object_id> stale_; // the stale entities, with their ids
        std::vector<stale_change> changes_;
        bool dimmed_ = false; // the last update left a variant on some instance
    };
} // namespace avis::visualizer::representation

#endif
