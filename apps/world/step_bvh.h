#ifndef AVIS_WORLD_STEP_BVH_H
#define AVIS_WORLD_STEP_BVH_H

// The two-level BVH of a composed state (docs/design/05-world.md §5.3): its active tiles, the actors present as boxes
// and the hosted vehicles' contact meshes. Contacts, ideal_objects' occlusion and the sensor check cast against it.
// Pure: no thread.

#include "world/composed_state.h"
#include "world/geometry/bvh.h"
#include "world/geometry/two_level_bvh.h"
#include "world/run_loader.h"

#include <Eigen/Core>

#include <memory>
#include <span>
#include <vector>

namespace avis::world
{
    // What the run's entities look like, fixed for the run
    struct step_shapes
    {
        std::vector<std::shared_ptr<const geometry::mesh_bvh>> vehicles; // by host index, vehicle frame; may be null
        std::vector<std::shared_ptr<const geometry::mesh_bvh>> actors; // by actor index, centred on the box
    };

    // A closed box mesh of `extent` around `centre`, its faces outward: an actor's box (centred on its frame's origin)
    std::shared_ptr<const geometry::mesh_bvh>
        box_mesh(const Eigen::Vector3f& extent, const Eigen::Vector3f& centre = Eigen::Vector3f::Zero());

    // Every actor's box, by actor index
    std::vector<std::shared_ptr<const geometry::mesh_bvh>> actor_boxes(const actor_track_player& actors);

    // An instance's visibility group is its entity's (every_index for actors)
    geometry::two_level_bvh build_step_bvh(const composed_state& state, const step_shapes& shapes);
} // namespace avis::world

#endif
