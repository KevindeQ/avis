#ifndef AVIS_VISUALIZER_REPRESENTATION_TRAIL_REPRESENTATION_H
#define AVIS_VISUALIZER_REPRESENTATION_TRAIL_REPRESENTATION_H

// Trails to world-space line meshes (docs/design/08-scene-management.md §8.2, 12 §9):
// - adds a `trail` to every Driver entity whose trail is on (its own toggle from the scene tree, otherwise its
//   category's from the View menu), with the category's duration and spacing from representation.trails, and removes
//   it otherwise. The scene samples it (scene::update_trails); this only draws the samples.
// - draws each trail through a helper at the world root under the `helpers` group, named "<name> trail" and
//   representing its entity, so the line doesn't move with the entity. The helper holds no mesh: its children hold
//   one block of samples each, in world coordinates, in the overlay layer.
// - blocks of block_samples samples, aligned to the trail's sample sequence: block k holds samples
//   [k × block_stride, k × block_stride + block_stride], so consecutive blocks share their boundary sample and the
//   line has no gaps. A block is rebuilt only when its samples change: the newest as samples arrive, the oldest as
//   they expire. A block with fewer than two samples left, or no segment, has no mesh.
// - a sample with starts_segment draws no line from the one before it
//
// Block meshes count against the geometry budget as budget_kind::trail, skipped with belief geometry in step 3
// (12 §9.1). Owned by the simulation thread.

#include "representation/dynamic_mesh.h"
#include "representation/geometry_budget.h"
#include "representation/material_cache.h"

#include "avis/error.h"
#include "avis/scene/assets/mesh_data.h"
#include "avis/scene/components/viewing.h"
#include "avis/scene/scene.h"
#include "avis/simulation/time.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace avis::visualizer::representation
{
    struct presentation_state;

    // Samples per block, the shared boundary included
    inline constexpr std::size_t trail_block_samples = 128;
    inline constexpr std::size_t trail_block_stride = trail_block_samples - 1;

    // The line mesh of samples [first, last] of `samples` (indices into the deque): one vertex per sample and a line
    // from each sample to the next unless the next starts a segment. nullopt when there's no line to draw.
    std::optional<scene::mesh_data> build_trail_block(
        const std::deque<scene::components::trail_sample>& samples, std::size_t first, std::size_t last);

    class trail_representation
    {
    public:
        explicit trail_representation(material_cache& materials) : materials_{ materials } {}

        // Adds and removes the trail components of Driver entities, then brings the blocks in line with the samples
        // of every trail. True when something changed for the budget.
        bool update(scene::scene& scene, const presentation_state& state);

        // Appends one budget item per block with a line, and remembers the order for execute()
        void collect(const scene::scene& scene, std::vector<budget_item>& items);

        void execute(scene::scene& scene, std::size_t index, const budget_decision& decision);

        // After a plan: drops the mesh data kept for it
        void finish() noexcept;

        // The vertex and index bytes of the current versions
        std::uint64_t used_bytes(const scene::scene& scene) const noexcept;

        // Forgets every trail without touching the scene (it's about to be destroyed)
        void clear() noexcept
        {
            trails_.clear();
            collected_.clear();
            group_ = entt::null;
        }

        // The owner's "<name> trail" helper, or null
        scene::entity helper(scene::entity owner) const noexcept;

        // The owner's blocks with samples, oldest first, and their meshes (a block without a line has no helper)
        std::size_t block_count(scene::entity owner) const noexcept;
        const dynamic_mesh* block_mesh(scene::entity owner, std::size_t index) const noexcept;

        std::size_t size() const noexcept
        {
            return trails_.size();
        }

    private:
        struct block_state
        {
            // Absolute sample sequence numbers of the samples the block holds, inclusive
            std::uint64_t first = 0;
            std::uint64_t last = 0;
            bool drawable = false; // has a line
            dynamic_mesh mesh;
        };

        struct trail_state
        {
            scene::entity helper = entt::null; // "<name> trail"
            std::uint64_t front = 0; // the sequence number of samples.front()
            std::size_t count = 0; // samples.size() at the last update
            avis::simulation::simulation_duration back_time{ 0 }; // samples.back().time at the last update
            scene::components::trail_settings settings; // the colour and width the blocks were drawn with
            std::map<std::uint64_t, block_state> blocks; // by block index
            bool seen = false; // has a trail at this update
        };

        // Adds, changes and removes trail components by the toggles
        static void assign_trails(scene::scene& scene, const presentation_state& state);

        // Follows the samples' sequence since the last update: true when the blocks changed
        bool refresh(scene::scene& scene, scene::entity owner, trail_state& trail);

        // Destroys the helper with its blocks
        static void release(scene::scene& scene, trail_state& trail);

        result<scene::material_handle> material_for(const scene::components::trail_settings& settings);

        result<void> build(
            scene::scene& scene, scene::entity owner, trail_state& trail, std::uint64_t index, block_state& block);

        material_cache& materials_;
        std::unordered_map<scene::entity, trail_state> trails_;
        std::vector<std::pair<scene::entity, std::uint64_t>> collected_; // owner, block index
        scene::entity group_ = entt::null; // the helpers group, cached
    };
} // namespace avis::visualizer::representation

#endif
