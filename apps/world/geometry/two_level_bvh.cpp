#include "world/geometry/two_level_bvh.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>
#include <tuple>
#include <utility>

namespace avis::world::geometry
{
    namespace
    {
        Eigen::Vector3d to_double(const Eigen::Vector3f& point) noexcept
        {
            return point.cast<double>();
        }

        // Ericson, Real-Time Collision Detection §5.1.5
        Eigen::Vector3d closest_on_triangle(
            const Eigen::Vector3d& p,
            const Eigen::Vector3d& a,
            const Eigen::Vector3d& b,
            const Eigen::Vector3d& c) noexcept
        {
            const Eigen::Vector3d ab = b - a;
            const Eigen::Vector3d ac = c - a;
            const Eigen::Vector3d ap = p - a;
            const double d1 = ab.dot(ap);
            const double d2 = ac.dot(ap);
            if (d1 <= 0.0 && d2 <= 0.0)
            {
                return a;
            }
            const Eigen::Vector3d bp = p - b;
            const double d3 = ab.dot(bp);
            const double d4 = ac.dot(bp);
            if (d3 >= 0.0 && d4 <= d3)
            {
                return b;
            }
            const double vc = d1 * d4 - d3 * d2;
            if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0)
            {
                return a + d1 / (d1 - d3) * ab;
            }
            const Eigen::Vector3d cp = p - c;
            const double d5 = ab.dot(cp);
            const double d6 = ac.dot(cp);
            if (d6 >= 0.0 && d5 <= d6)
            {
                return c;
            }
            const double vb = d5 * d2 - d1 * d6;
            if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0)
            {
                return a + d2 / (d2 - d6) * ac;
            }
            const double va = d3 * d6 - d5 * d4;
            if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0)
            {
                return b + (d4 - d3) / ((d4 - d3) + (d5 - d6)) * (c - b);
            }
            const double sum = va + vb + vc;
            if (!(sum > 0.0))
            {
                return a; // degenerate
            }
            const double v = vb / sum;
            const double w = vc / sum;
            return a + ab * v + ac * w;
        }

        // Ericson §5.1.9: the closest points of segments p1q1 and p2q2
        std::pair<Eigen::Vector3d, Eigen::Vector3d> closest_on_segments(
            const Eigen::Vector3d& p1,
            const Eigen::Vector3d& q1,
            const Eigen::Vector3d& p2,
            const Eigen::Vector3d& q2) noexcept
        {
            constexpr double epsilon = 1e-18;
            const Eigen::Vector3d d1 = q1 - p1;
            const Eigen::Vector3d d2 = q2 - p2;
            const Eigen::Vector3d r = p1 - p2;
            const double a = d1.squaredNorm();
            const double e = d2.squaredNorm();
            const double f = d2.dot(r);
            double s = 0.0;
            double t = 0.0;
            if (a <= epsilon && e <= epsilon)
            {
                return { p1, p2 };
            }
            if (a <= epsilon)
            {
                t = std::clamp(f / e, 0.0, 1.0);
            }
            else
            {
                const double c = d1.dot(r);
                if (e <= epsilon)
                {
                    s = std::clamp(-c / a, 0.0, 1.0);
                }
                else
                {
                    const double b = d1.dot(d2);
                    const double denominator = a * e - b * b;
                    s = denominator > 0.0 ? std::clamp((b * f - c * e) / denominator, 0.0, 1.0) : 0.0;
                    t = (b * s + f) / e;
                    if (t < 0.0)
                    {
                        t = 0.0;
                        s = std::clamp(-c / a, 0.0, 1.0);
                    }
                    else if (t > 1.0)
                    {
                        t = 1.0;
                        s = std::clamp((b - c) / a, 0.0, 1.0);
                    }
                }
            }
            return { p1 + d1 * s, p2 + d2 * t };
        }

        // Where an edge of `edges` passes through `triangle`, if one does
        std::optional<Eigen::Vector3d> edge_through(
            const std::array<Eigen::Vector3d, 3>& edges, const std::array<Eigen::Vector3d, 3>& triangle) noexcept
        {
            for (int edge = 0; edge < 3; ++edge)
            {
                const Eigen::Vector3d& from = edges[edge];
                const Eigen::Vector3d& to = edges[(edge + 1) % 3];
                const ray segment{ .origin = from, .direction = to - from, .t_min = 0.0, .t_max = 1.0 };
                const std::optional<triangle_intersection> hit =
                    intersect_triangle(segment, triangle[0], triangle[1], triangle[2]);
                if (hit && hit->distance >= 0.0 && hit->distance <= 1.0)
                {
                    return from + hit->distance * (to - from);
                }
            }
            return std::nullopt;
        }

        scene::aabb widened(scene::aabb box, const double by) noexcept
        {
            const auto amount = static_cast<float>(by) + 1e-5f;
            box.minimum.array() -= amount;
            box.maximum.array() += amount;
            return box;
        }

        auto order_key(const bvh_instance& instance)
        {
            return std::tuple{ instance.kind,
                               instance.kind == instance_kind::tile ? instance.tile.value() : instance.entity };
        }
    } // namespace

    bool ray_filter::accepts(const bvh_instance& instance) const
    {
        if (instance.kind == instance_kind::tile)
        {
            return tiles;
        }
        if (!entities || (exclude_entity != no_entity && instance.entity == exclude_entity))
        {
            return false;
        }
        return !sees || sees(instance.visibility_group);
    }

    triangle_pair_distance triangle_distance(
        const std::array<Eigen::Vector3d, 3>& first, const std::array<Eigen::Vector3d, 3>& second) noexcept
    {
        if (const std::optional<Eigen::Vector3d> point = edge_through(first, second))
        {
            return { 0.0, *point, *point };
        }
        if (const std::optional<Eigen::Vector3d> point = edge_through(second, first))
        {
            return { 0.0, *point, *point };
        }
        triangle_pair_distance best{ .distance = std::numeric_limits<double>::infinity() };
        const auto consider = [&](const Eigen::Vector3d& on_first, const Eigen::Vector3d& on_second)
        {
            const double distance = (on_first - on_second).norm();
            if (distance < best.distance)
            {
                best = { distance, on_first, on_second };
            }
        };
        for (int corner = 0; corner < 3; ++corner)
        {
            consider(first[corner], closest_on_triangle(first[corner], second[0], second[1], second[2]));
            consider(closest_on_triangle(second[corner], first[0], first[1], first[2]), second[corner]);
        }
        for (int a = 0; a < 3; ++a)
        {
            for (int b = 0; b < 3; ++b)
            {
                const auto [on_first, on_second] =
                    closest_on_segments(first[a], first[(a + 1) % 3], second[b], second[(b + 1) % 3]);
                consider(on_first, on_second);
            }
        }
        return best;
    }

    scene::aabb transformed_bounds(const scene::aabb& box, const geo::rigid_transform& transform) noexcept
    {
        scene::aabb result;
        if (box.empty())
        {
            return result;
        }
        Eigen::Vector3d minimum = Eigen::Vector3d::Constant(std::numeric_limits<double>::infinity());
        Eigen::Vector3d maximum = -minimum;
        for (int corner = 0; corner < 8; ++corner)
        {
            const Eigen::Vector3d local{
                static_cast<double>((corner & 1) != 0 ? box.maximum.x() : box.minimum.x()),
                static_cast<double>((corner & 2) != 0 ? box.maximum.y() : box.minimum.y()),
                static_cast<double>((corner & 4) != 0 ? box.maximum.z() : box.minimum.z()),
            };
            const Eigen::Vector3d run = transform.apply(local);
            minimum = minimum.cwiseMin(run);
            maximum = maximum.cwiseMax(run);
        }
        for (int axis = 0; axis < 3; ++axis)
        {
            result.minimum[axis] =
                std::nextafter(static_cast<float>(minimum[axis]), -std::numeric_limits<float>::infinity());
            result.maximum[axis] =
                std::nextafter(static_cast<float>(maximum[axis]), std::numeric_limits<float>::infinity());
        }
        return result;
    }

    two_level_bvh two_level_bvh::build(std::vector<bvh_instance> instances)
    {
        std::erase_if(instances, [](const bvh_instance& instance) { return instance.mesh == nullptr; });
        std::ranges::stable_sort(instances, {}, [](const bvh_instance& instance) { return order_key(instance); });
        two_level_bvh bvh;
        bvh.boxes_.reserve(instances.size());
        for (const bvh_instance& instance : instances)
        {
            bvh.boxes_.push_back(transformed_bounds(instance.mesh->bounds(), instance.to_run));
        }
        bvh.instances_ = std::move(instances);
        bvh.top_ = bounding_hierarchy::build(bvh.boxes_);
        return bvh;
    }

    std::optional<instance_hit> two_level_bvh::intersect(const ray& ray, const ray_filter& filter) const
    {
        std::optional<instance_hit> best;
        top_.traverse(
            ray,
            [&](const std::uint32_t index)
            {
                const bvh_instance& instance = instances_[index];
                if (!filter.accepts(instance))
                {
                    return;
                }
                const geo::rigid_transform to_mesh = instance.to_run.inverse();
                geometry::ray local = ray;
                local.origin = to_mesh.apply(ray.origin);
                local.direction = to_mesh.apply_direction(ray.direction);
                if (best)
                {
                    local.t_max = std::min(local.t_max, best->hit.distance);
                }
                const std::optional<mesh_hit> hit = instance.mesh->intersect(local, filter.face_mask);
                if (!hit)
                {
                    return;
                }
                // Instances are in tie-break order, so at equal distance the lower index wins
                if (!best || hit->distance < best->hit.distance ||
                    (hit->distance == best->hit.distance && index < best->instance))
                {
                    best = instance_hit{ index, *hit };
                }
            },
            [&] { return best ? best->hit.distance : ray.t_max; });
        return best;
    }

    std::vector<instance_contact> two_level_bvh::overlap(
        const mesh_bvh& mesh,
        const geo::rigid_transform& to_run,
        const ray_filter& filter,
        const double tolerance_m) const
    {
        std::vector<instance_contact> contacts;
        if (mesh.triangle_count() == 0)
        {
            return contacts;
        }
        std::vector<std::uint32_t> candidates;
        top_.overlapping(
            widened(transformed_bounds(mesh.bounds(), to_run), tolerance_m),
            [&](const std::uint32_t index) { candidates.push_back(index); });
        std::ranges::sort(candidates);

        for (const std::uint32_t index : candidates)
        {
            const bvh_instance& instance = instances_[index];
            if (!filter.accepts(instance))
            {
                continue;
            }
            const geo::rigid_transform mesh_to_instance = instance.to_run.inverse() * to_run;
            std::map<world_asset::class_id, instance_contact> by_class;
            for (std::uint32_t own = 0; own < mesh.triangle_count(); ++own)
            {
                std::array<Eigen::Vector3d, 3> placed;
                scene::aabb box;
                for (int corner = 0; corner < 3; ++corner)
                {
                    placed[corner] = mesh_to_instance.apply(to_double(mesh.triangle(own)[corner]));
                    box.extend(placed[corner].cast<float>());
                }
                instance.mesh->overlapping(
                    widened(box, tolerance_m),
                    [&](const std::uint32_t other)
                    {
                        if (filter.face_mask != 0 && (instance.mesh->flags(other) & filter.face_mask) == 0)
                        {
                            return;
                        }
                        const std::array<Eigen::Vector3f, 3>& corners = instance.mesh->triangle(other);
                        const triangle_pair_distance pair = triangle_distance(
                            { to_double(corners[0]), to_double(corners[1]), to_double(corners[2]) }, placed);
                        if (pair.distance > tolerance_m)
                        {
                            return;
                        }
                        const world_asset::class_id class_id = instance.mesh->class_of(other);
                        auto [found, created] = by_class.try_emplace(class_id);
                        instance_contact& contact = found->second;
                        contact.flags |= instance.mesh->flags(other);
                        if (created || pair.distance < contact.distance ||
                            (pair.distance == contact.distance &&
                             std::pair{ other, own } < std::pair{ contact.triangle, contact.mesh_triangle }))
                        {
                            contact.instance = index;
                            contact.class_id = class_id;
                            contact.triangle = other;
                            contact.mesh_triangle = own;
                            contact.distance = pair.distance;
                            contact.point = instance.to_run.apply(0.5 * (pair.on_first + pair.on_second));
                        }
                    });
            }
            for (auto& [class_id, contact] : by_class)
            {
                contacts.push_back(contact);
            }
        }
        return contacts;
    }
} // namespace avis::world::geometry
