#ifndef AVIS_WORLD_CONTACTS_H
#define AVIS_WORLD_CONTACTS_H

// The World's contacts and drivable area (docs/design/05-world.md §7, D-223, D-258): plain geometric checks on the
// CPU BVH after the vehicles are placed in step 3. contact_checker is the step executor's contact_stage
// (step_wiring.h).
//
// - Each step a two-level BVH (geometry/two_level_bvh.h) over the step's active tiles, the actor boxes at t_k and
//   the hosted vehicles' contact meshes at their reported poses.
// - Each vehicle's contact mesh is tested against the active tiles' obstacle faces, the actors' boxes and the other
//   vehicles' contact meshes in its visibility group (05 §6.3), within a 2 cm tolerance, so grazing a wall counts.
//   An obstacle face of class kerb gives type kerb, so climbing a kerb isn't a crash.
// - One contact per pair (other, type): the world mesh (other = no_entity) as obstacle or kerb, an actor, another
//   vehicle; sorted by (other, type). Its point is the closest pair's midpoint, in the vehicle frame. Its depth is an
//   estimate from the contact mesh's bounding box, 0 when the meshes are within the tolerance but apart. When they
//   intersect: for the world mesh, how far the touched faces (that tile's obstacle faces of that class) reach into
//   the box, as the deepest of their corners inside it from the box's nearest side, the deepest over the pair's
//   tiles (a kerb under a car's sill gives the sill's height below the kerb top; a face whose corners all lie outside
//   the box gives 0); for an actor or a vehicle, the overlap of its bounding box, carried into the vehicle frame, with
//   the vehicle's along the overlap's thinnest axis.
// - Drivable area: the ground rule (geometry/ground_rule.h) at the four corners of the contact mesh's footprint, its
//   box's horizontal corners on the vehicle frame's ground plane (z = 0). Any corner on ground that isn't drivable,
//   or with no_ground, puts the vehicle off the drivable area; a corner with no_ground sets no_ground. The ground
//   rule answers from the whole world, so this doesn't depend on the active set (A-88).
//
// The timeline events and collision.* properties come from the composed states (contact_report.h).
//
// Thread: the step executor's. A ground answer may wait for a tile that isn't resident.

#include "world/geometry/bvh.h"
#include "world/geometry/ground_rule.h"
#include "world/step_wiring.h"
#include "world/tile_source.h"

#include "avis/network/protocol/common_types.h"

#include <Eigen/Core>

#include <array>
#include <memory>
#include <vector>

namespace avis::world
{
    inline constexpr double contact_tolerance_m = 0.02; // 05 §7.2

    struct contact_settings
    {
        double tolerance_m = contact_tolerance_m;
        geometry::ground_rule_settings ground;
    };

    // A hosted vehicle, as the checker sees it
    struct contact_vehicle
    {
        network::protocol::entity_id entity = network::protocol::no_entity;
        std::shared_ptr<const geometry::mesh_bvh> contact_mesh; // vehicle frame
        std::array<Eigen::Vector3d, 4> footprint; // vehicle frame, z = 0
    };

    // An actor's box, as the checker sees it
    struct contact_actor
    {
        network::protocol::entity_id entity = network::protocol::no_entity;
        std::shared_ptr<const geometry::mesh_bvh> box; // centred on its frame's origin
    };

    // The footprint of a contact mesh's bounds: its four horizontal corners at z = 0, in (−x −y, +x −y, +x +y, −x +y)
    std::array<Eigen::Vector3d, 4> footprint_of(const scene::aabb& bounds) noexcept;

    // A closed box mesh of `extent` around `centre`, its faces outward: an actor's box (centred on its frame's origin)
    std::shared_ptr<const geometry::mesh_bvh>
        box_mesh(const Eigen::Vector3f& extent, const Eigen::Vector3f& centre = Eigen::Vector3f::Zero());

    class contact_checker final : public contact_stage
    {
    public:
        // `vehicles` in host-index order; `actors` by actor index (actor_state::actor)
        contact_checker(
            tile_source& tiles,
            std::vector<contact_vehicle> vehicles,
            std::vector<contact_actor> actors,
            contact_settings settings = {});

        // The run's vehicles from their registrations, and its actors' boxes
        static std::unique_ptr<contact_checker>
            for_run(tile_source& tiles, const wired_run& run, contact_settings settings = {});

        // Every vehicle's contacts and drivable area in `state`, in host-index order. Fails with the ground rule's
        // tile errors.
        result<std::vector<vehicle_contacts>> check(const composed_state& state) override;

    private:
        tile_source* tiles_;
        std::vector<contact_vehicle> vehicles_;
        std::vector<contact_actor> actors_;
        contact_settings settings_;
    };
} // namespace avis::world

#endif
