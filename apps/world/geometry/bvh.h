#ifndef AVIS_WORLD_GEOMETRY_BVH_H
#define AVIS_WORLD_GEOMETRY_BVH_H

// The World's CPU BVH (docs/design/05-world.md §5.3, D-220): Avis's own, without a dependency.
// - bounding_hierarchy: a binned SAH build over primitive boxes and a ray traversal in a fixed order, shared by the
//   per-mesh BVH and the top level (two_level_bvh.h).
// - mesh_bvh: a BVH over one mesh's f32 triangles (a tile in the run frame, an actor box, a contact mesh), with a flag
//   byte and a class per face, for the ground rule, contacts and occlusion.
//
// Determinism: the build depends only on its input, and a cast returns the nearest hit with the **tie-break** at equal
// distance: the lowest triangle index. Rays and triangle tests are computed in f64 from the f32 vertices, so a cast
// doesn't depend on the traversal order either.

#include "avis/scene/bounds.h"
#include "avis/world_asset/class_table.h"
#include "avis/world_asset/tile_mesh.h"

#include <Eigen/Core>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace avis::world::geometry
{
    // Per-face flags (05 §5.3)
    enum face_flag : std::uint8_t
    {
        face_ground = 1 << 0, // a wheel can stand on it: a ground class below the slope limit (04a §5)
        face_drivable = 1 << 1, // a ground face of a drivable class
        face_obstacle = 1 << 2, // everything else: what contacts test against
    };

    // A face's flags from its class and its unit normal in the run frame (z up): a ground class steeper than the
    // slope limit, or facing down, is an obstacle (a kerb's side); `unknown` takes ground or obstacle from its slope
    // alone (04b §8.2)
    std::uint8_t face_flags_of(
        world_asset::class_id class_id,
        const Eigen::Vector3d& unit_normal,
        const world_asset::class_table& table = world_asset::avis_class_table()) noexcept;

    // A ray in the run frame (or a mesh's own frame); direction is unit, so distances are metres
    struct ray
    {
        Eigen::Vector3d origin = Eigen::Vector3d::Zero();
        Eigen::Vector3d direction = -Eigen::Vector3d::UnitZ();
        double t_min = 0.0;
        double t_max = std::numeric_limits<double>::infinity();
    };

    // Where a ray meets a triangle: distance along the ray and barycentric u, v (the point is
    // (1 - u - v) a + u b + v c)
    struct triangle_intersection
    {
        double distance = 0.0;
        double u = 0.0;
        double v = 0.0;
    };

    // Möller–Trumbore in f64, both sides, with edges and vertices counted as inside (a barycentric tolerance of
    // 1e-9), so a ray along the shared edge of two triangles hits both and the tie-break decides. A ray parallel to
    // the triangle misses. The distance isn't checked against the ray's range.
    std::optional<triangle_intersection> intersect_triangle(
        const ray& ray, const Eigen::Vector3d& a, const Eigen::Vector3d& b, const Eigen::Vector3d& c) noexcept;

    // The slab test in f64: the distance at which the ray enters the box within [t_min, t_max], or empty
    std::optional<double>
        intersect_box(const ray& ray, const Eigen::Vector3d& inverse_direction, const scene::aabb& box) noexcept;

    // A binned SAH hierarchy over primitive boxes: nodes in depth-first order, the root first, and the primitives in
    // leaf order
    class bounding_hierarchy
    {
    public:
        struct node
        {
            scene::aabb bounds;
            std::uint32_t first = 0; // a leaf's first entry in order(); an inner node's left child (the right is next)
            std::uint16_t count = 0; // primitives in a leaf; 0 for an inner node
            std::uint8_t axis = 0; // an inner node's split axis
        };

        static constexpr std::size_t maximum_leaf_size = 4;
        static constexpr std::size_t bin_count = 16;

        bounding_hierarchy() = default; // empty: no primitive

        // Empty boxes (degenerate primitives) are kept, at their position. Deterministic.
        static bounding_hierarchy build(std::span<const scene::aabb> boxes);

        [[nodiscard]] bool empty() const noexcept
        {
            return nodes_.empty();
        }

        [[nodiscard]] std::span<const node> nodes() const noexcept
        {
            return nodes_;
        }

        [[nodiscard]] std::span<const std::uint32_t> order() const noexcept
        {
            return order_;
        }

        [[nodiscard]] scene::aabb bounds() const noexcept
        {
            return nodes_.empty() ? scene::aabb{} : nodes_.front().bounds;
        }

        [[nodiscard]] std::size_t memory_bytes() const noexcept
        {
            return nodes_.capacity() * sizeof(node) + order_.capacity() * sizeof(std::uint32_t);
        }

        // Calls test(primitive) for every primitive in a leaf the ray enters before best(), the distance of the best
        // hit so far (ties included, so equal-distance hits are seen). Children are visited nearer first, the left
        // one first at equal distance.
        template<typename Test, typename Best>
        void traverse(const ray& ray, Test&& test, Best&& best) const
        {
            if (nodes_.empty())
            {
                return;
            }
            const Eigen::Vector3d inverse = ray.direction.cwiseInverse();
            struct entry
            {
                std::uint32_t node;
                double distance;
            };
            std::array<entry, 64> stack{};
            std::size_t depth = 0;
            if (const std::optional<double> root = intersect_box(ray, inverse, nodes_.front().bounds))
            {
                stack[depth++] = { 0, *root };
            }
            while (depth > 0)
            {
                const entry current = stack[--depth];
                if (current.distance > best())
                {
                    continue;
                }
                const node& at = nodes_[current.node];
                if (at.count > 0)
                {
                    for (std::uint32_t index = at.first; index < at.first + at.count; ++index)
                    {
                        test(order_[index]);
                    }
                    continue;
                }
                const std::optional<double> left = intersect_box(ray, inverse, nodes_[at.first].bounds);
                const std::optional<double> right = intersect_box(ray, inverse, nodes_[at.first + 1].bounds);
                // The nearer goes on top; the stack is deep enough for any build (a depth-first push per level)
                if (left && right)
                {
                    const bool right_first = *right < *left;
                    stack[depth++] = right_first ? entry{ at.first, *left } : entry{ at.first + 1, *right };
                    stack[depth++] = right_first ? entry{ at.first + 1, *right } : entry{ at.first, *left };
                }
                else if (left)
                {
                    stack[depth++] = { at.first, *left };
                }
                else if (right)
                {
                    stack[depth++] = { at.first + 1, *right };
                }
            }
        }

        // Calls visit(primitive) for every primitive whose box overlaps `box`, in leaf order
        template<typename Visit>
        void overlapping(const scene::aabb& box, Visit&& visit) const
        {
            if (nodes_.empty())
            {
                return;
            }
            std::array<std::uint32_t, 64> stack{};
            std::size_t depth = 0;
            stack[depth++] = 0;
            while (depth > 0)
            {
                const node& at = nodes_[stack[--depth]];
                if (!overlaps(at.bounds, box))
                {
                    continue;
                }
                if (at.count > 0)
                {
                    for (std::uint32_t index = at.first; index < at.first + at.count; ++index)
                    {
                        visit(order_[index]);
                    }
                    continue;
                }
                stack[depth++] = at.first + 1;
                stack[depth++] = at.first;
            }
        }

        static bool overlaps(const scene::aabb& first, const scene::aabb& second) noexcept
        {
            return (first.minimum.array() <= second.maximum.array()).all() &&
                   (second.minimum.array() <= first.maximum.array()).all();
        }

    private:
        std::vector<node> nodes_;
        std::vector<std::uint32_t> order_;
    };

    // The nearest hit in one mesh
    struct mesh_hit
    {
        std::uint32_t triangle = 0; // the mesh's triangle index (its order in the input)
        double distance = 0.0;
        double u = 0.0;
        double v = 0.0;
    };

    // True when `first` wins over `second`: nearer, or as near with a lower triangle index
    inline bool nearer(const mesh_hit& first, const mesh_hit& second) noexcept
    {
        return first.distance < second.distance ||
               (first.distance == second.distance && first.triangle < second.triangle);
    }

    class mesh_bvh
    {
    public:
        mesh_bvh() = default; // empty

        // A BVH over the triangles (three indices each). Flags and classes are per face; without flags every face is
        // an obstacle (an actor box, a contact mesh), without classes every face is class 0.
        static mesh_bvh build(
            std::span<const Eigen::Vector3f> positions,
            std::span<const std::uint32_t> indices,
            std::span<const std::uint8_t> flags = {},
            std::span<const world_asset::class_id> classes = {});

        // A tile's BVH: face flags from its classes and its faces' normals (face_flags_of)
        static mesh_bvh build(const world_asset::run_tile& tile);

        // The nearest hit within [t_min, t_max] among the faces with any of face_mask's flags (0: every face), with
        // the tie-break by triangle index
        [[nodiscard]] std::optional<mesh_hit> intersect(const ray& ray, std::uint8_t face_mask = 0) const;

        // Calls visit(triangle) for every triangle whose box overlaps `box`
        template<typename Visit>
        void overlapping(const scene::aabb& box, Visit&& visit) const
        {
            hierarchy_.overlapping(box, std::forward<Visit>(visit));
        }

        [[nodiscard]] std::size_t triangle_count() const noexcept
        {
            return triangles_.size();
        }

        [[nodiscard]] const std::array<Eigen::Vector3f, 3>& triangle(const std::uint32_t index) const noexcept
        {
            return triangles_[index];
        }

        [[nodiscard]] std::uint8_t flags(const std::uint32_t index) const noexcept
        {
            return flags_[index];
        }

        [[nodiscard]] world_asset::class_id class_of(const std::uint32_t index) const noexcept
        {
            return classes_.empty() ? world_asset::class_id{ 0 } : classes_[index];
        }

        // The unit normal of the triangle's winding (b − a) × (c − a); +z for a degenerate one
        [[nodiscard]] Eigen::Vector3d normal(std::uint32_t index) const noexcept;

        [[nodiscard]] scene::aabb bounds() const noexcept
        {
            return hierarchy_.bounds();
        }

        [[nodiscard]] std::size_t memory_bytes() const noexcept;

    private:
        bounding_hierarchy hierarchy_;
        std::vector<std::array<Eigen::Vector3f, 3>> triangles_; // input order
        std::vector<std::uint8_t> flags_;
        std::vector<world_asset::class_id> classes_;
    };
} // namespace avis::world::geometry

#endif
