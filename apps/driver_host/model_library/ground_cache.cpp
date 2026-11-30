#include "driver_host/model_library/ground_cache.h"

#include "avis/geo/frames.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace avis::driver_host::model_library
{
    namespace
    {
        constexpr double cell_size_m = 1.0;
        constexpr std::size_t maximum_cells = 256; // per axis of a tile

        // The World's weld moves border vertices by up to a millimetre, each tile's
        constexpr double weld_tolerance_m = 2e-3;

        // Like the World's barycentric tolerance: edges are inside
        constexpr double edge_tolerance = 1e-9;

        double cross(const Eigen::Vector2d& a, const Eigen::Vector2d& b) noexcept
        {
            return a.x() * b.y() - a.y() * b.x();
        }

        // The height of a face's plane above a point, when it's within `tolerance` of the face horizontally
        std::optional<double> height_at(
            const std::array<Eigen::Vector3d, 3>& corners,
            const Eigen::Vector2d& point,
            const double tolerance) noexcept
        {
            const Eigen::Vector2d a = corners[0].head<2>();
            const Eigen::Vector2d first = corners[1].head<2>() - a;
            const Eigen::Vector2d second = corners[2].head<2>() - a;
            const double area = cross(first, second);
            if (area == 0.0 || !std::isfinite(area))
            {
                return std::nullopt;
            }
            const double u = cross(point - a, second) / area;
            const double v = cross(first, point - a) / area;
            const double w = 1.0 - u - v;
            // A barycentric coordinate times the triangle's height over that edge is the distance from the edge
            const auto outside = [&](const double coordinate, const Eigen::Vector2d& edge)
            { return -coordinate * std::abs(area) > tolerance * edge.norm() + edge_tolerance * std::abs(area); };
            if (outside(u, second) || outside(v, first) || outside(w, second - first))
            {
                return std::nullopt;
            }
            // Beside the face, no further up or down than it goes
            const auto [low, high] = std::minmax({ corners[0].z(), corners[1].z(), corners[2].z() });
            return std::clamp(w * corners[0].z() + u * corners[1].z() + v * corners[2].z(), low, high);
        }

        std::size_t
            cell_of(const double value, const double minimum, const double maximum, const std::size_t cells) noexcept
        {
            if (!(maximum > minimum))
            {
                return 0;
            }
            const double cell = (value - minimum) / (maximum - minimum) * static_cast<double>(cells);
            return static_cast<std::size_t>(std::clamp(cell, 0.0, static_cast<double>(cells - 1)));
        }

        std::size_t cells_over(const double extent) noexcept
        {
            return static_cast<std::size_t>(
                std::clamp(std::ceil(extent / cell_size_m), 1.0, static_cast<double>(maximum_cells)));
        }
    } // namespace

    ground_cache::ground_cache(const model::world_description& world) :
        h_up_{ static_cast<double>(world.h_up) },
        h_down_{ static_cast<double>(world.h_down) }
    {
        for (const model::world_class& entry : world.classes)
        {
            drivable_[entry.id] = entry.ground && entry.drivable;
        }
    }

    result<void> ground_cache::load(
        model::world_services& world, const std::span<const Eigen::Vector3d> polyline, const float width)
    {
        const auto tiles = world.ground_corridor(polyline, width);
        if (!tiles)
        {
            return std::unexpected{ tiles.error() };
        }
        add(*tiles);
        return {};
    }

    void ground_cache::add(const std::span<const model::placed_tile> tiles)
    {
        for (const model::placed_tile& placed : tiles)
        {
            if (placed.mesh && !tiles_.contains(placed.handle.tile))
            {
                tiles_.emplace(placed.handle.tile, make_tile(placed));
            }
        }
    }

    ground_cache::tile ground_cache::make_tile(const model::placed_tile& placed)
    {
        const model::tile_mesh& mesh = *placed.mesh;
        const geo::rigid_transform to_run = placed.handle.mesh_to_run();
        tile made;
        made.minimum.setConstant(std::numeric_limits<double>::infinity());
        made.maximum = -made.minimum;
        made.faces.resize(mesh.indices.size() / 3);
        for (std::size_t i = 0; i < made.faces.size(); ++i)
        {
            face& face = made.faces[i];
            for (std::size_t corner = 0; corner < 3; ++corner)
            {
                face.corners[corner] = to_run.apply(mesh.positions[mesh.indices[3 * i + corner]].cast<double>());
                made.minimum = made.minimum.cwiseMin(face.corners[corner].head<2>());
                made.maximum = made.maximum.cwiseMax(face.corners[corner].head<2>());
            }
            face.class_id = mesh.face_class[i];
            face.material = mesh.face_material[i];
        }
        if (made.faces.empty())
        {
            return made;
        }
        made.minimum.array() -= weld_tolerance_m;
        made.maximum.array() += weld_tolerance_m;
        made.columns = cells_over(made.maximum.x() - made.minimum.x());
        made.rows = cells_over(made.maximum.y() - made.minimum.y());

        // Counted, then filled, so a cell's faces are in their order
        const auto for_each_cell = [&made](const face& face, const auto& visit)
        {
            const Eigen::Vector2d low =
                face.corners[0].cwiseMin(face.corners[1]).cwiseMin(face.corners[2]).head<2>().array() -
                weld_tolerance_m;
            const Eigen::Vector2d high =
                face.corners[0].cwiseMax(face.corners[1]).cwiseMax(face.corners[2]).head<2>().array() +
                weld_tolerance_m;
            const std::size_t last_row = cell_of(high.y(), made.minimum.y(), made.maximum.y(), made.rows);
            const std::size_t last_column = cell_of(high.x(), made.minimum.x(), made.maximum.x(), made.columns);
            for (std::size_t row = cell_of(low.y(), made.minimum.y(), made.maximum.y(), made.rows); row <= last_row;
                 ++row)
            {
                for (std::size_t column = cell_of(low.x(), made.minimum.x(), made.maximum.x(), made.columns);
                     column <= last_column;
                     ++column)
                {
                    visit(row * made.columns + column);
                }
            }
        };
        made.cell_starts.assign(made.columns * made.rows + 1, 0);
        for (const face& face : made.faces)
        {
            for_each_cell(face, [&](const std::size_t cell) { ++made.cell_starts[cell + 1]; });
        }
        for (std::size_t cell = 1; cell < made.cell_starts.size(); ++cell)
        {
            made.cell_starts[cell] += made.cell_starts[cell - 1];
        }
        made.cell_faces.resize(made.cell_starts.back());
        std::vector<std::uint32_t> next{ made.cell_starts.begin(), made.cell_starts.end() - 1 };
        for (std::size_t i = 0; i < made.faces.size(); ++i)
        {
            for_each_cell(
                made.faces[i],
                [&](const std::size_t cell) { made.cell_faces[next[cell]++] = static_cast<std::uint32_t>(i); });
        }
        return made;
    }

    ground_cache::hit ground_cache::find(const Eigen::Vector3d& point, const double tolerance) const
    {
        const Eigen::Vector2d at = point.head<2>();
        const double highest = point.z() + h_up_;
        const double lowest = point.z() - h_down_;
        hit best;
        for (const auto& [id, tile] : tiles_) // by id, so a later tile wins only when strictly higher
        {
            if (tile.faces.empty() || (at.array() < tile.minimum.array()).any() ||
                (at.array() > tile.maximum.array()).any())
            {
                continue;
            }
            const std::size_t cell = cell_of(at.y(), tile.minimum.y(), tile.maximum.y(), tile.rows) * tile.columns +
                                     cell_of(at.x(), tile.minimum.x(), tile.maximum.x(), tile.columns);
            for (std::uint32_t i = tile.cell_starts[cell]; i < tile.cell_starts[cell + 1]; ++i)
            {
                const face& face = tile.faces[tile.cell_faces[i]];
                const std::optional<double> height = height_at(face.corners, at, tolerance);
                if (height && *height >= lowest && *height <= highest && (best.on == nullptr || *height > best.height))
                {
                    best = { .height = *height, .on = &face };
                }
            }
        }
        return best;
    }

    std::optional<model::ground_sample> ground_cache::ground(const Eigen::Vector3d& point) const
    {
        hit found = find(point, 0.0);
        if (found.on == nullptr)
        {
            found = find(point, weld_tolerance_m); // in the gap between two tiles
        }
        if (found.on == nullptr)
        {
            return std::nullopt;
        }
        const auto& [a, b, c] = found.on->corners;
        return model::ground_sample{ .height = found.height,
                                     .normal = (b - a).cross(c - a).normalized().cast<float>(),
                                     .class_id = found.on->class_id,
                                     .material = found.on->material,
                                     .drivable = drivable_[found.on->class_id] };
    }

    std::vector<std::optional<model::ground_sample>>
        ground_cache::ground(const std::span<const Eigen::Vector3d> points) const
    {
        std::vector<std::optional<model::ground_sample>> samples;
        samples.reserve(points.size());
        for (const Eigen::Vector3d& point : points)
        {
            samples.push_back(ground(point));
        }
        return samples;
    }
} // namespace avis::driver_host::model_library
