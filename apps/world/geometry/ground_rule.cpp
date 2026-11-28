#include "world/geometry/ground_rule.h"

#include "world/geometry/bvh.h"

#include <optional>
#include <utility>

namespace avis::world::geometry
{
    namespace
    {
        // How far from a tile's indexed bounds a point still looks in it: the weld moves border vertices by up to a
        // millimetre (04a §3.5)
        constexpr double tile_search_radius_m = 0.01;
    } // namespace

    ground_rule::ground_rule(tile_source& tiles, const ground_rule_settings settings) noexcept :
        tiles_{ &tiles },
        settings_{ settings }
    {}

    result<network::protocol::world_host::ground_sample> ground_rule::answer(const Eigen::Vector3d& point_in_run) const
    {
        const ray down{
            .origin = point_in_run + Eigen::Vector3d{ 0.0, 0.0, settings_.h_up_m },
            .direction = -Eigen::Vector3d::UnitZ(),
            .t_min = 0.0,
            .t_max = settings_.h_up_m + settings_.h_down_m,
        };

        tile_handle best_tile;
        std::optional<mesh_hit> best;
        for (const geo::cell_id tile : tiles_->tiles_near(point_in_run, tile_search_radius_m)) // sorted by id
        {
            result<tile_handle> handle = tiles_->read_now(tile);
            if (!handle)
            {
                return std::unexpected{ std::move(handle).error() };
            }
            const std::optional<mesh_hit> hit = (*handle)->bvh.intersect(down, face_ground);
            // Tiles come in id order, so a later tile wins only when strictly nearer
            if (hit && (!best || hit->distance < best->distance))
            {
                best = hit;
                best_tile = std::move(*handle);
            }
        }

        network::protocol::world_host::ground_sample sample;
        if (!best)
        {
            sample.no_ground = true;
            return sample;
        }
        const mesh_bvh& bvh = best_tile->bvh;
        const std::array<Eigen::Vector3f, 3>& corners = bvh.triangle(best->triangle);
        const double w = 1.0 - best->u - best->v;
        sample.height = w * static_cast<double>(corners[0].z()) + best->u * static_cast<double>(corners[1].z()) +
                        best->v * static_cast<double>(corners[2].z());
        sample.normal = bvh.normal(best->triangle).cast<float>();
        sample.class_id = bvh.class_of(best->triangle);
        const world_asset::face_attributes& faces = best_tile->mesh.faces;
        sample.material = best->triangle < faces.materials.size() ? faces.materials[best->triangle] : std::uint8_t{ 0 };
        sample.drivable = (bvh.flags(best->triangle) & face_drivable) != 0;
        return sample;
    }

    result<std::vector<network::protocol::world_host::ground_sample>>
        ground_rule::answer(const std::span<const Eigen::Vector3d> points_in_run) const
    {
        std::vector<network::protocol::world_host::ground_sample> samples;
        samples.reserve(points_in_run.size());
        for (const Eigen::Vector3d& point : points_in_run)
        {
            result<network::protocol::world_host::ground_sample> sample = answer(point);
            if (!sample)
            {
                return std::unexpected{ std::move(sample).error() };
            }
            samples.push_back(*sample);
        }
        return samples;
    }
} // namespace avis::world::geometry
