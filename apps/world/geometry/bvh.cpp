#include "world/geometry/bvh.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

namespace avis::world::geometry
{
    namespace
    {
        // Boxes are widened by this in the slab test, so the f32 bounds never cut off a hit the f64 triangle test finds
        constexpr double box_padding_m = 1e-5;

        // Barycentric tolerance of intersect_triangle
        constexpr double edge_tolerance = 1e-9;

        // Beyond this depth a node becomes a leaf whatever its size, so the traversal stacks never overflow
        constexpr std::size_t maximum_depth = 48;

        double surface_area(const scene::aabb& box) noexcept
        {
            if (box.empty())
            {
                return 0.0;
            }
            const Eigen::Vector3d extent = (box.maximum - box.minimum).cast<double>();
            return 2.0 * (extent.x() * extent.y() + extent.y() * extent.z() + extent.z() * extent.x());
        }

        Eigen::Vector3d centre_of(const scene::aabb& box) noexcept
        {
            if (box.empty())
            {
                return Eigen::Vector3d::Zero();
            }
            return 0.5 * (box.minimum.cast<double>() + box.maximum.cast<double>());
        }

        Eigen::Vector3d to_double(const Eigen::Vector3f& point) noexcept
        {
            return point.cast<double>();
        }
    } // namespace

    std::uint8_t face_flags_of(
        const world_asset::class_id class_id,
        const Eigen::Vector3d& unit_normal,
        const world_asset::class_table& table) noexcept
    {
        const double slope_deg = std::acos(std::clamp(unit_normal.z(), -1.0, 1.0)) * 180.0 / std::numbers::pi;
        const bool shallow = slope_deg <= table.slope_limit_deg();
        const world_asset::class_info* info = table.find(class_id);
        if (info != nullptr && info->name == "unknown")
        {
            return shallow ? face_ground : face_obstacle;
        }
        std::uint8_t flags = 0;
        if (shallow && table.is_ground(class_id))
        {
            flags |= face_ground;
            if (table.is_drivable(class_id))
            {
                flags |= face_drivable;
            }
        }
        if (table.is_obstacle(class_id, slope_deg))
        {
            flags |= face_obstacle;
        }
        return flags;
    }

    std::optional<triangle_intersection> intersect_triangle(
        const ray& ray, const Eigen::Vector3d& a, const Eigen::Vector3d& b, const Eigen::Vector3d& c) noexcept
    {
        const Eigen::Vector3d first = b - a;
        const Eigen::Vector3d second = c - a;
        const Eigen::Vector3d p = ray.direction.cross(second);
        const double determinant = first.dot(p);
        if (determinant == 0.0 || !std::isfinite(determinant))
        {
            return std::nullopt;
        }
        const double inverse = 1.0 / determinant;
        const Eigen::Vector3d s = ray.origin - a;
        const double u = s.dot(p) * inverse;
        if (u < -edge_tolerance || u > 1.0 + edge_tolerance)
        {
            return std::nullopt;
        }
        const Eigen::Vector3d q = s.cross(first);
        const double v = ray.direction.dot(q) * inverse;
        if (v < -edge_tolerance || u + v > 1.0 + edge_tolerance)
        {
            return std::nullopt;
        }
        return triangle_intersection{ .distance = second.dot(q) * inverse, .u = u, .v = v };
    }

    std::optional<double>
        intersect_box(const ray& ray, const Eigen::Vector3d& inverse_direction, const scene::aabb& box) noexcept
    {
        if (box.empty())
        {
            return std::nullopt;
        }
        double t_near = ray.t_min;
        double t_far = ray.t_max;
        for (int axis = 0; axis < 3; ++axis)
        {
            const double minimum = static_cast<double>(box.minimum[axis]) - box_padding_m;
            const double maximum = static_cast<double>(box.maximum[axis]) + box_padding_m;
            const double origin = ray.origin[axis];
            if (ray.direction[axis] == 0.0)
            {
                if (origin < minimum || origin > maximum)
                {
                    return std::nullopt;
                }
                continue;
            }
            double t0 = (minimum - origin) * inverse_direction[axis];
            double t1 = (maximum - origin) * inverse_direction[axis];
            if (t0 > t1)
            {
                std::swap(t0, t1);
            }
            t_near = std::max(t_near, t0);
            t_far = std::min(t_far, t1);
            if (t_near > t_far)
            {
                return std::nullopt;
            }
        }
        return t_near;
    }

    bounding_hierarchy bounding_hierarchy::build(const std::span<const scene::aabb> boxes)
    {
        bounding_hierarchy hierarchy;
        if (boxes.empty())
        {
            return hierarchy;
        }
        hierarchy.order_.resize(boxes.size());
        for (std::uint32_t index = 0; index < boxes.size(); ++index)
        {
            hierarchy.order_[index] = index;
        }
        std::vector<Eigen::Vector3d> centres(boxes.size());
        for (std::size_t index = 0; index < boxes.size(); ++index)
        {
            centres[index] = centre_of(boxes[index]);
        }

        struct task
        {
            std::uint32_t node;
            std::uint32_t first;
            std::uint32_t count;
            std::size_t depth;
        };
        hierarchy.nodes_.push_back({});
        std::vector<task> tasks{ { 0, 0, static_cast<std::uint32_t>(boxes.size()), 0 } };
        while (!tasks.empty())
        {
            const task current = tasks.back();
            tasks.pop_back();
            const std::span<std::uint32_t> members{ hierarchy.order_.data() + current.first, current.count };

            scene::aabb bounds;
            Eigen::Vector3d centre_min = Eigen::Vector3d::Constant(std::numeric_limits<double>::infinity());
            Eigen::Vector3d centre_max = -centre_min;
            for (const std::uint32_t member : members)
            {
                bounds.extend(boxes[member]);
                centre_min = centre_min.cwiseMin(centres[member]);
                centre_max = centre_max.cwiseMax(centres[member]);
            }
            const auto make_leaf = [&]
            {
                node& leaf = hierarchy.nodes_[current.node];
                leaf.bounds = bounds;
                leaf.first = current.first;
                leaf.count = static_cast<std::uint16_t>(current.count);
            };
            if (current.count <= maximum_leaf_size ||
                (current.depth >= maximum_depth && current.count <= std::numeric_limits<std::uint16_t>::max()))
            {
                make_leaf();
                continue;
            }

            // The binned SAH over the centres' extent, every axis; the lowest cost wins, the lowest axis and bin at
            // equal cost
            double best_cost = std::numeric_limits<double>::infinity();
            int best_axis = -1;
            std::size_t best_split = 0;
            for (int axis = 0; axis < 3; ++axis)
            {
                const double extent = centre_max[axis] - centre_min[axis];
                if (!(extent > 0.0))
                {
                    continue;
                }
                std::array<scene::aabb, bin_count> bin_bounds{};
                std::array<std::size_t, bin_count> bin_sizes{};
                const double scale = static_cast<double>(bin_count) / extent;
                for (const std::uint32_t member : members)
                {
                    const auto bin = std::min(
                        bin_count - 1, static_cast<std::size_t>((centres[member][axis] - centre_min[axis]) * scale));
                    bin_bounds[bin].extend(boxes[member]);
                    ++bin_sizes[bin];
                }
                std::array<double, bin_count> right_area{};
                std::array<std::size_t, bin_count> right_size{};
                scene::aabb right;
                std::size_t right_count = 0;
                for (std::size_t bin = bin_count - 1; bin > 0; --bin)
                {
                    right.extend(bin_bounds[bin]);
                    right_count += bin_sizes[bin];
                    right_area[bin] = surface_area(right);
                    right_size[bin] = right_count;
                }
                scene::aabb left;
                std::size_t left_count = 0;
                for (std::size_t split = 1; split < bin_count; ++split)
                {
                    left.extend(bin_bounds[split - 1]);
                    left_count += bin_sizes[split - 1];
                    if (left_count == 0 || right_size[split] == 0)
                    {
                        continue;
                    }
                    const double cost = surface_area(left) * static_cast<double>(left_count) +
                                        right_area[split] * static_cast<double>(right_size[split]);
                    if (cost < best_cost)
                    {
                        best_cost = cost;
                        best_axis = axis;
                        best_split = split;
                    }
                }
            }

            std::uint32_t left_count = 0;
            int axis = best_axis;
            if (best_axis >= 0)
            {
                const double scale = static_cast<double>(bin_count) / (centre_max[axis] - centre_min[axis]);
                const auto middle = std::stable_partition(
                    members.begin(),
                    members.end(),
                    [&](const std::uint32_t member)
                    {
                        const auto bin = std::min(
                            bin_count - 1,
                            static_cast<std::size_t>((centres[member][axis] - centre_min[axis]) * scale));
                        return bin < best_split;
                    });
                left_count = static_cast<std::uint32_t>(middle - members.begin());
            }
            if (left_count == 0 || left_count == current.count)
            {
                // Every centre in one place: halve by input order
                axis = 0;
                left_count = current.count / 2;
            }

            const auto left_node = static_cast<std::uint32_t>(hierarchy.nodes_.size());
            hierarchy.nodes_.push_back({});
            hierarchy.nodes_.push_back({});
            node& inner = hierarchy.nodes_[current.node];
            inner.bounds = bounds;
            inner.first = left_node;
            inner.count = 0;
            inner.axis = static_cast<std::uint8_t>(axis);
            // The right first, so the left is built next: the nodes come out depth-first
            tasks.push_back(
                { left_node + 1, current.first + left_count, current.count - left_count, current.depth + 1 });
            tasks.push_back({ left_node, current.first, left_count, current.depth + 1 });
        }
        return hierarchy;
    }

    mesh_bvh mesh_bvh::build(
        const std::span<const Eigen::Vector3f> positions,
        const std::span<const std::uint32_t> indices,
        const std::span<const std::uint8_t> flags,
        const std::span<const world_asset::class_id> classes)
    {
        mesh_bvh bvh;
        const std::size_t count = indices.size() / 3;
        bvh.triangles_.reserve(count);
        std::vector<scene::aabb> boxes(count);
        for (std::size_t face = 0; face < count; ++face)
        {
            const std::array<Eigen::Vector3f, 3> triangle{ positions[indices[3 * face]],
                                                           positions[indices[3 * face + 1]],
                                                           positions[indices[3 * face + 2]] };
            for (const Eigen::Vector3f& corner : triangle)
            {
                boxes[face].extend(corner);
            }
            bvh.triangles_.push_back(triangle);
        }
        if (flags.empty())
        {
            bvh.flags_.assign(count, face_obstacle);
        }
        else
        {
            bvh.flags_.assign(flags.begin(), flags.begin() + static_cast<std::ptrdiff_t>(count));
        }
        if (!classes.empty())
        {
            bvh.classes_.assign(classes.begin(), classes.begin() + static_cast<std::ptrdiff_t>(count));
        }
        bvh.hierarchy_ = bounding_hierarchy::build(boxes);
        return bvh;
    }

    mesh_bvh mesh_bvh::build(const world_asset::run_tile& tile)
    {
        const std::size_t count = tile.face_count();
        std::vector<std::uint8_t> flags(count);
        for (std::size_t face = 0; face < count; ++face)
        {
            const Eigen::Vector3d a = to_double(tile.positions[tile.indices[3 * face]]);
            const Eigen::Vector3d b = to_double(tile.positions[tile.indices[3 * face + 1]]);
            const Eigen::Vector3d c = to_double(tile.positions[tile.indices[3 * face + 2]]);
            const Eigen::Vector3d cross = (b - a).cross(c - a);
            const double length = cross.norm();
            const Eigen::Vector3d normal = length > 0.0 ? Eigen::Vector3d{ cross / length } : Eigen::Vector3d::UnitZ();
            flags[face] = face_flags_of(tile.faces.classes[face], normal);
        }
        return build(tile.positions, tile.indices, flags, tile.faces.classes);
    }

    std::optional<mesh_hit> mesh_bvh::intersect(const ray& ray, const std::uint8_t face_mask) const
    {
        std::optional<mesh_hit> best;
        hierarchy_.traverse(
            ray,
            [&](const std::uint32_t triangle)
            {
                if (face_mask != 0 && (flags_[triangle] & face_mask) == 0)
                {
                    return;
                }
                const std::array<Eigen::Vector3f, 3>& corners = triangles_[triangle];
                const std::optional<triangle_intersection> hit =
                    intersect_triangle(ray, to_double(corners[0]), to_double(corners[1]), to_double(corners[2]));
                if (!hit || hit->distance < ray.t_min || hit->distance > ray.t_max)
                {
                    return;
                }
                const mesh_hit candidate{ .triangle = triangle, .distance = hit->distance, .u = hit->u, .v = hit->v };
                if (!best || nearer(candidate, *best))
                {
                    best = candidate;
                }
            },
            [&] { return best ? best->distance : ray.t_max; });
        return best;
    }

    Eigen::Vector3d mesh_bvh::normal(const std::uint32_t index) const noexcept
    {
        const std::array<Eigen::Vector3f, 3>& corners = triangles_[index];
        const Eigen::Vector3d cross =
            (to_double(corners[1]) - to_double(corners[0])).cross(to_double(corners[2]) - to_double(corners[0]));
        const double length = cross.norm();
        return length > 0.0 ? Eigen::Vector3d{ cross / length } : Eigen::Vector3d::UnitZ();
    }

    std::size_t mesh_bvh::memory_bytes() const noexcept
    {
        return hierarchy_.memory_bytes() + triangles_.capacity() * sizeof(std::array<Eigen::Vector3f, 3>) +
               flags_.capacity() + classes_.capacity() * sizeof(world_asset::class_id);
    }
} // namespace avis::world::geometry
