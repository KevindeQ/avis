#ifndef AVIS_DRIVER_HOST_MODEL_LIBRARY_GROUND_CACHE_H
#define AVIS_DRIVER_HOST_MODEL_LIBRARY_GROUND_CACHE_H

// The corridor's ground (docs/design/05a-driver-host.md §5.4, D-226): holds the ground faces of ground_corridor's tiles
// and answers `ground` from them by the World's rule (02a §6.2), for models that need many dependent samples within a
// step. One batched world_services::ground per step is the norm; this costs the tiles' memory and no round trips.
//
// Its answers are the World's where it holds the tile, up to the millimetre by which the World's tiles are welded to
// each other at their borders (04a §3.5): between two tiles, a point that far from a face is still on it.

#include "driver_host/model/world_services.h"

#include "avis/error.h"
#include "avis/geo/cell_id.h"

#include <Eigen/Core>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace avis::driver_host::model_library
{
    class ground_cache
    {
    public:
        // With the world's class table and its rule's h_up and h_down
        explicit ground_cache(const model::world_description& world);

        // Asks for the corridor and adds its tiles. Fails with the request's error.
        result<void> load(model::world_services& world, std::span<const Eigen::Vector3d> polyline, float width);

        // Ground tiles of one LOD; a tile that's already held stays
        void add(std::span<const model::placed_tile> tiles);

        // Drops every tile
        void clear() noexcept
        {
            tiles_.clear();
        }

        std::size_t tile_count() const noexcept
        {
            return tiles_.size();
        }

        // The first ground face under a run-frame point. nullopt without ground there, or without its tile: the
        // corridor has to be wide enough.
        std::optional<model::ground_sample> ground(const Eigen::Vector3d& point) const;

        // In order
        std::vector<std::optional<model::ground_sample>> ground(std::span<const Eigen::Vector3d> points) const;

    private:
        struct face
        {
            std::array<Eigen::Vector3d, 3> corners; // run frame
            std::uint8_t class_id = 0;
            std::uint8_t material = 0;
        };

        // A tile's faces, in a grid over their horizontal bounds: the faces of cell i are
        // cell_faces[cell_starts[i] … cell_starts[i + 1])
        struct tile
        {
            Eigen::Vector2d minimum = Eigen::Vector2d::Zero();
            Eigen::Vector2d maximum = Eigen::Vector2d::Zero();
            std::size_t columns = 0;
            std::size_t rows = 0;
            std::vector<std::uint32_t> cell_starts;
            std::vector<std::uint32_t> cell_faces;
            std::vector<face> faces;
        };

        struct hit
        {
            double height = 0.0;
            const face* on = nullptr;
        };

        static tile make_tile(const model::placed_tile& placed);

        // The highest face under the point that's within `tolerance` metres of it horizontally
        hit find(const Eigen::Vector3d& point, double tolerance) const;

        double h_up_;
        double h_down_;
        std::array<bool, 256> drivable_{}; // by class
        std::map<geo::cell_id, tile> tiles_;
    };
} // namespace avis::driver_host::model_library

#endif
