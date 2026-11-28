#ifndef AVIS_WORLD_GEOMETRY_TWO_LEVEL_BVH_H
#define AVIS_WORLD_GEOMETRY_TWO_LEVEL_BVH_H

// The two-level BVH (docs/design/05-world.md §5.3, D-220): a top level over instances of mesh BVHs, each with a rigid
// transform into the run frame: the active tiles (identity), the actor boxes and the hosted vehicles' contact meshes.
// The step executor rebuilds it each step; the top level is small (a few hundred instances), so it's rebuilt whole
// rather than refitted.
//
// Tie-break at equal distance (05 §5.3): tiles before entities; among tiles the lowest tile id, then the lowest
// triangle index; among entities the lowest entity id, then the lowest triangle index. The instances are kept in that
// order, so the result depends neither on the order they're given in nor on the traversal.

#include "world/geometry/bvh.h"

#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/network/protocol/common_types.h"
#include "avis/world_asset/class_table.h"

#include <Eigen/Core>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace avis::world::geometry
{
    using network::protocol::entity_id;
    using network::protocol::no_entity;

    enum class instance_kind : std::uint8_t
    {
        tile, // a static tile of the world mesh
        entity // an actor box or a hosted vehicle's contact mesh
    };

    struct bvh_instance
    {
        instance_kind kind = instance_kind::tile;
        geo::cell_id tile; // a tile's id
        entity_id entity = no_entity; // an entity's id
        std::uint32_t visibility_group = 0; // an entity's (05 §6.3); tiles are seen by every group
        std::shared_ptr<const mesh_bvh> mesh;
        geo::rigid_transform to_run; // the mesh's frame → the run frame; identity for tiles
    };

    // What a cast or an overlap considers
    struct ray_filter
    {
        // Faces with any of these flags (face_flag); 0: every face. An entity's faces are obstacles.
        std::uint8_t face_mask = 0;
        bool tiles = true;
        bool entities = true;
        entity_id exclude_entity = no_entity; // a sensor's own vehicle, a vehicle's own contact mesh
        // Which entities' groups are seen (the caller's sees(group, other), 05 §6.3); empty: every group
        std::function<bool(std::uint32_t visibility_group)> sees;

        [[nodiscard]] bool accepts(const bvh_instance& instance) const;
    };

    struct instance_hit
    {
        std::uint32_t instance = 0; // into two_level_bvh::instances()
        mesh_hit hit; // in the instance's mesh; the distance is the run frame's (rigid transforms keep it)
    };

    // One instance's contact with an overlap's mesh, for one class of the instance's faces
    struct instance_contact
    {
        std::uint32_t instance = 0;
        world_asset::class_id class_id = 0; // of the instance's faces in contact
        std::uint8_t flags = 0; // their face flags, combined
        std::uint32_t triangle = 0; // the instance's triangle of the closest pair
        std::uint32_t mesh_triangle = 0; // the mesh's triangle of the closest pair
        double distance = 0.0; // between the closest pair; 0 when they intersect
        Eigen::Vector3d point = Eigen::Vector3d::Zero(); // run frame: midway between the closest pair's points
    };

    // The closest points of two triangles: distance 0 and a common point when they intersect
    struct triangle_pair_distance
    {
        double distance = 0.0;
        Eigen::Vector3d on_first = Eigen::Vector3d::Zero();
        Eigen::Vector3d on_second = Eigen::Vector3d::Zero();
    };

    triangle_pair_distance triangle_distance(
        const std::array<Eigen::Vector3d, 3>& first, const std::array<Eigen::Vector3d, 3>& second) noexcept;

    class two_level_bvh
    {
    public:
        two_level_bvh() = default; // empty

        // Sorts the instances into the tie-break order and builds the top level over their run-frame boxes.
        // Instances without a mesh are dropped.
        static two_level_bvh build(std::vector<bvh_instance> instances);

        [[nodiscard]] std::span<const bvh_instance> instances() const noexcept
        {
            return instances_;
        }

        // The nearest hit among the accepted instances and faces, with the tie-break
        [[nodiscard]] std::optional<instance_hit> intersect(const ray& ray, const ray_filter& filter) const;

        // Every accepted instance's faces within tolerance of the mesh placed by to_run: one contact per instance
        // and class, sorted by instance, then class
        [[nodiscard]] std::vector<instance_contact> overlap(
            const mesh_bvh& mesh,
            const geo::rigid_transform& to_run,
            const ray_filter& filter,
            double tolerance_m) const;

    private:
        std::vector<bvh_instance> instances_;
        std::vector<scene::aabb> boxes_; // each instance's run-frame box
        bounding_hierarchy top_;
    };

    // A box's eight corners carried by a rigid transform, bounded again (rounded out to f32)
    scene::aabb transformed_bounds(const scene::aabb& box, const geo::rigid_transform& transform) noexcept;
} // namespace avis::world::geometry

#endif
