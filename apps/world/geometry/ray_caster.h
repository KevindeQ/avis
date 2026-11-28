#ifndef AVIS_WORLD_GEOMETRY_RAY_CASTER_H
#define AVIS_WORLD_GEOMETRY_RAY_CASTER_H

// The narrow interface that contacts, ideal_objects' occlusion and the request handlers share (docs/design/05-world.md
// §2.2, §5.3): casts and overlaps on the CPU, with the fixed tie-break of two_level_bvh.h. bvh_ray_caster implements
// it over a step's two-level BVH.

#include "world/geometry/bvh.h"
#include "world/geometry/two_level_bvh.h"

#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/world_asset/class_table.h"

#include <Eigen/Core>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace avis::world::geometry
{
    // A ray's nearest hit, in the run frame
    struct ray_hit
    {
        instance_kind kind = instance_kind::tile;
        geo::cell_id tile; // a tile's
        entity_id entity = no_entity; // an entity's
        std::uint32_t triangle = 0; // in the tile or the entity's mesh
        double distance = 0.0;
        Eigen::Vector3d point = Eigen::Vector3d::Zero();
        Eigen::Vector3f normal = Eigen::Vector3f::UnitZ(); // the face's winding normal, unit
        std::uint8_t flags = 0; // face_flag
        world_asset::class_id class_id = 0;
    };

    // A mesh's contact with one tile or entity, for one class of its faces
    struct contact
    {
        instance_kind kind = instance_kind::tile;
        geo::cell_id tile;
        entity_id entity = no_entity;
        world_asset::class_id class_id = 0;
        std::uint8_t flags = 0;
        std::uint32_t triangle = 0; // the other's triangle of the closest pair
        std::uint32_t mesh_triangle = 0; // the mesh's
        double distance = 0.0; // 0 when they intersect
        Eigen::Vector3d point = Eigen::Vector3d::Zero(); // run frame
    };

    class ray_caster
    {
    public:
        virtual ~ray_caster() = default;

        // One nearest hit per ray, in ray order
        virtual std::vector<std::optional<ray_hit>> cast(std::span<const ray> rays, const ray_filter& filter) const = 0;

        // The mesh, placed in the run frame by to_run, against everything the filter accepts: every tile or entity
        // and class within tolerance, sorted (tiles by id, then entities by id; then class)
        virtual std::vector<contact> overlap(
            const mesh_bvh& mesh,
            const geo::rigid_transform& to_run,
            const ray_filter& filter,
            double tolerance_m) const = 0;
    };

    class bvh_ray_caster final : public ray_caster
    {
    public:
        explicit bvh_ray_caster(std::shared_ptr<const two_level_bvh> scene) noexcept;

        std::vector<std::optional<ray_hit>> cast(std::span<const ray> rays, const ray_filter& filter) const override;

        std::vector<contact> overlap(
            const mesh_bvh& mesh,
            const geo::rigid_transform& to_run,
            const ray_filter& filter,
            double tolerance_m) const override;

    private:
        std::shared_ptr<const two_level_bvh> scene_;
    };
} // namespace avis::world::geometry

#endif
