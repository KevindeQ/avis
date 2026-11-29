#include "world/requests/tile_handles.h"

#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/world_asset/tile_payload.h"
#include "avis/world_asset/world_asset_pack.h"

#include <Eigen/Core>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <variant>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        struct horizontal_box
        {
            Eigen::Vector2d min = Eigen::Vector2d::Constant(std::numeric_limits<double>::infinity());
            Eigen::Vector2d max = Eigen::Vector2d::Constant(-std::numeric_limits<double>::infinity());
        };

        // The entry's anchor-frame box carried through its eight corners, as tile_index::tiles_near
        horizontal_box box_in_run(const world_asset::tile_entry& entry, const geo::rigid_transform& anchor_to_run)
        {
            horizontal_box box;
            for (int corner = 0; corner < 8; ++corner)
            {
                const Eigen::Vector3d local{
                    static_cast<double>((corner & 1) != 0 ? entry.aabb_max.x() : entry.aabb_min.x()),
                    static_cast<double>((corner & 2) != 0 ? entry.aabb_max.y() : entry.aabb_min.y()),
                    static_cast<double>((corner & 4) != 0 ? entry.aabb_max.z() : entry.aabb_min.z()),
                };
                const Eigen::Vector2d run = anchor_to_run.apply(entry.origin + local).head<2>();
                box.min = box.min.cwiseMin(run);
                box.max = box.max.cwiseMax(run);
            }
            return box;
        }

        double point_to_box(const Eigen::Vector2d& point, const horizontal_box& box)
        {
            return (point.cwiseMax(box.min).cwiseMin(box.max) - point).norm();
        }

        double point_to_segment(const Eigen::Vector2d& point, const Eigen::Vector2d& a, const Eigen::Vector2d& b)
        {
            const Eigen::Vector2d along = b - a;
            const double length = along.squaredNorm();
            const double t = length > 0.0 ? std::clamp((point - a).dot(along) / length, 0.0, 1.0) : 0.0;
            return (point - (a + t * along)).norm();
        }

        bool crosses(const horizontal_box& box, const Eigen::Vector2d& a, const Eigen::Vector2d& b)
        {
            double enter = 0.0;
            double leave = 1.0;
            for (int axis = 0; axis < 2; ++axis)
            {
                const double along = b[axis] - a[axis];
                if (along == 0.0)
                {
                    if (a[axis] < box.min[axis] || a[axis] > box.max[axis])
                    {
                        return false;
                    }
                    continue;
                }
                const double first = (box.min[axis] - a[axis]) / along;
                const double second = (box.max[axis] - a[axis]) / along;
                enter = std::max(enter, std::min(first, second));
                leave = std::min(leave, std::max(first, second));
            }
            return enter <= leave;
        }

        // Between a segment and a box: at an end of the segment or a corner of the box unless they cross
        double segment_to_box(const Eigen::Vector2d& a, const Eigen::Vector2d& b, const horizontal_box& box)
        {
            if (crosses(box, a, b))
            {
                return 0.0;
            }
            double distance = std::min(point_to_box(a, box), point_to_box(b, box));
            for (int corner = 0; corner < 4; ++corner)
            {
                const Eigen::Vector2d point{ (corner & 1) != 0 ? box.max.x() : box.min.x(),
                                             (corner & 2) != 0 ? box.max.y() : box.min.y() };
                distance = std::min(distance, point_to_segment(point, a, b));
            }
            return distance;
        }

        bool meets(const wh::region& region, const horizontal_box& box)
        {
            if (const auto* circle = std::get_if<wh::circle>(&region))
            {
                return point_to_box(circle->centre.head<2>(), box) <= static_cast<double>(circle->radius);
            }
            const wh::corridor& corridor = std::get<wh::corridor>(region);
            const double half = 0.5 * static_cast<double>(corridor.width);
            for (std::size_t i = 0; i < corridor.polyline.size(); ++i)
            {
                const Eigen::Vector2d a = corridor.polyline[i].head<2>();
                const Eigen::Vector2d b =
                    i + 1 < corridor.polyline.size() ? Eigen::Vector2d{ corridor.polyline[i + 1].head<2>() } : a;
                if (segment_to_box(a, b, box) <= half)
                {
                    return true;
                }
            }
            return false;
        }

        std::optional<protocol::diagnostic> problem_of(const wh::region& region, const std::uint8_t lod)
        {
            const auto problem = [](std::string path, std::string message)
            {
                return protocol::diagnostic{ .severity = protocol::severity::error,
                                             .path = std::move(path),
                                             .message = std::move(message) };
            };
            if (lod != 0 && (lod < geo::coarsest_lod_level || lod > geo::leaf_level))
            {
                return problem(
                    "lod",
                    std::format("must be 0 (the tile level) or {} to {}", geo::coarsest_lod_level, geo::leaf_level));
            }
            if (const auto* circle = std::get_if<wh::circle>(&region))
            {
                if (!circle->centre.allFinite())
                {
                    return problem("region.centre", "must be finite");
                }
                if (!std::isfinite(circle->radius) || circle->radius < 0.0F)
                {
                    return problem("region.radius", "must be a distance");
                }
                return std::nullopt;
            }
            const wh::corridor& corridor = std::get<wh::corridor>(region);
            if (corridor.polyline.empty() ||
                !std::ranges::all_of(corridor.polyline, [](const Eigen::Vector3d& point) { return point.allFinite(); }))
            {
                return problem("corridor.polyline", "must have points, all finite");
            }
            if (!std::isfinite(corridor.width) || corridor.width < 0.0F)
            {
                return problem("corridor.width", "must be a distance");
            }
            return std::nullopt;
        }
    } // namespace

    tile_handle_list tile_handles(
        const loaded_run& run,
        const wh::region& region,
        const std::uint8_t lod,
        const network::keys::tile_filter filter,
        const std::string_view world_id,
        const std::span<const std::string> known_keys)
    {
        tile_handle_list list;
        list.problem = problem_of(region, lod);
        if (list.problem || !run.pack)
        {
            return list;
        }
        const std::set<std::string_view> known{ known_keys.begin(), known_keys.end() };
        std::map<geo::cell_id, geo::rigid_transform> transforms;
        std::set<geo::cell_id> used;
        const world_asset::tile_index& index = run.pack->index();
        const std::uint8_t level = lod == 0 ? geo::leaf_level : lod;
        for (std::size_t i = 0; i < index.size(); ++i) // sorted by (tile, lod)
        {
            const world_asset::tile_entry entry = index.at(i);
            if (entry.lod != level)
            {
                continue;
            }
            auto transform = transforms.find(entry.anchor);
            if (transform == transforms.end())
            {
                transform = transforms.emplace(entry.anchor, geo::anchor_to_run(entry.anchor, run.frame.anchor)).first;
            }
            if (!meets(region, box_in_run(entry, transform->second)))
            {
                continue;
            }
            auto key = world_asset::tile_payload_key(world_id, entry.tile, entry.lod, entry.gltf_hash, filter);
            if (!key || known.contains(*key))
            {
                continue;
            }
            used.insert(entry.anchor);
            list.tiles.push_back(
                { .tile_id = entry.tile.value(),
                  .anchor_cell = entry.anchor.value(),
                  .hash = entry.gltf_hash,
                  .origin = entry.origin,
                  .bounds_min = entry.origin + entry.aabb_min.cast<double>(),
                  .bounds_max = entry.origin + entry.aabb_max.cast<double>(),
                  .key = std::move(*key) });
        }
        for (const geo::cell_id anchor : used)
        {
            const geo::rigid_transform& transform = transforms.at(anchor);
            list.anchors.push_back(
                { .anchor_cell = anchor.value(),
                  .translation = transform.translation,
                  .rotation = transform.rotation });
        }
        return list;
    }
} // namespace avis::world
