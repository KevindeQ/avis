#include "world/geometry/ray_caster.h"

#include <utility>

namespace avis::world::geometry
{
    bvh_ray_caster::bvh_ray_caster(std::shared_ptr<const two_level_bvh> scene) noexcept : scene_{ std::move(scene) } {}

    std::vector<std::optional<ray_hit>>
        bvh_ray_caster::cast(const std::span<const ray> rays, const ray_filter& filter) const
    {
        std::vector<std::optional<ray_hit>> hits;
        hits.reserve(rays.size());
        for (const ray& ray : rays)
        {
            const std::optional<instance_hit> found = scene_->intersect(ray, filter);
            if (!found)
            {
                hits.emplace_back();
                continue;
            }
            const bvh_instance& instance = scene_->instances()[found->instance];
            hits.push_back(
                ray_hit{
                    .kind = instance.kind,
                    .tile = instance.tile,
                    .entity = instance.entity,
                    .triangle = found->hit.triangle,
                    .distance = found->hit.distance,
                    .point = ray.origin + found->hit.distance * ray.direction,
                    .normal = instance.to_run.apply_direction(instance.mesh->normal(found->hit.triangle)).cast<float>(),
                    .flags = instance.mesh->flags(found->hit.triangle),
                    .class_id = instance.mesh->class_of(found->hit.triangle),
                });
        }
        return hits;
    }

    std::vector<contact> bvh_ray_caster::overlap(
        const mesh_bvh& mesh,
        const geo::rigid_transform& to_run,
        const ray_filter& filter,
        const double tolerance_m) const
    {
        std::vector<contact> contacts;
        for (const instance_contact& found : scene_->overlap(mesh, to_run, filter, tolerance_m))
        {
            const bvh_instance& instance = scene_->instances()[found.instance];
            contacts.push_back(
                contact{
                    .kind = instance.kind,
                    .tile = instance.tile,
                    .entity = instance.entity,
                    .class_id = found.class_id,
                    .flags = found.flags,
                    .triangle = found.triangle,
                    .mesh_triangle = found.mesh_triangle,
                    .distance = found.distance,
                    .point = found.point,
                });
        }
        return contacts;
    }
} // namespace avis::world::geometry
