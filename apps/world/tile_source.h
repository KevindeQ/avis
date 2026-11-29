#ifndef AVIS_WORLD_TILE_SOURCE_H
#define AVIS_WORLD_TILE_SOURCE_H

// The world store's two interfaces (docs/design/05-world.md §2.2, §5.1, §5.2):
// - tile_source, read access to the run's tiles: the step's active set, and any tile of the world, loaded for the read
//   when it isn't resident (ground answers outside the active set, A-88). Sensors, contacts and request handlers get
//   only this one, so they can't change the active set.
// - tile_residency, which the step executor uses: open a world in a run frame, fix the active radius, and make each
//   step's active set resident before the step runs (D-221).
//
// Both are implemented by world_store (world_store.h).

#include "world/geometry/bvh.h"

#include "avis/error.h"
#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/world_asset/tile_mesh.h"
#include "avis/world_asset/world_asset_pack.h"

#include <Eigen/Core>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace avis::world
{
    // A resident tile: immutable once it's resident, shared by every reader that holds it (a reader keeps it alive
    // past its eviction)
    struct resident_tile
    {
        world_asset::run_tile mesh; // run frame, welded against its neighbours (world_store.h)
        geometry::mesh_bvh bvh; // over mesh, with the face flags (05 §5.3)
        std::uint64_t bytes = 0; // the CPU memory it holds, against world_store.memory_budget
        // Its bottom-level structure is sensors::tile_shapes' (05 §5.4)
    };

    using tile_handle = std::shared_ptr<const resident_tile>;

    // The tiles that take part in a step (05 §5.2): resident, at full detail, sorted by tile id
    struct active_set
    {
        double radius_m = 0.0; // R
        bool whole_world = false; // the world lies within R everywhere, so every tile is active
        std::vector<tile_handle> tiles;
    };

    class tile_source
    {
    public:
        using read_completion = std::move_only_function<void(result<tile_handle>)>;

        virtual ~tile_source() = default;

        // The active set of the last ensure_active that completed; empty before the first. Any thread.
        virtual std::shared_ptr<const active_set> active() const = 0;

        // The world's full-detail tiles whose run-frame bounds meet the horizontal circle around point (z is
        // ignored), sorted by tile id: where ground looks for a point. Any thread.
        virtual std::vector<geo::cell_id> tiles_near(const Eigen::Vector3d& point_in_run, double radius_m) const = 0;

        // The tile, resident or loaded for this read (the read then waits for it). Completes on the calling thread
        // when it's resident, else on a loader thread. Fails with tile_missing for a tile the world doesn't have,
        // and with the load's errors (world_asset_error_kind, io). Any thread.
        virtual void read(geo::cell_id tile, read_completion done) = 0;

        // read, waiting on the calling thread; never on a parallel worker or an IO thread
        result<tile_handle> read_now(geo::cell_id tile);
    };

    // A point an active set is centred on: a hosted vehicle's pose or a world-bound sensor's position, in the run
    // frame, with its velocity for prefetch (zero for a sensor)
    struct active_centre
    {
        Eigen::Vector3d position = Eigen::Vector3d::Zero();
        Eigen::Vector3d velocity = Eigen::Vector3d::Zero();
    };

    // R from the subscriptions (05 §5.2): the largest lidar range or camera max_distance, the cameras' capped at
    // R_active_max (200 m), plus the 25 m margin; a world setup's active_radius makes it larger, never smaller.
    // Without sensors, R is the margin.
    double active_radius(
        std::span<const double> lidar_ranges_m,
        std::span<const double> camera_max_distances_m,
        std::optional<double> setup_active_radius_m = std::nullopt);

    inline constexpr double active_radius_margin_m = 25.0;
    inline constexpr double active_radius_camera_cap_m = 200.0;

    class tile_residency
    {
    public:
        using ensure_completion = std::move_only_function<void(result<void>)>;

        virtual ~tile_residency() = default;

        // Opens the world of a load in its run frame. A restart of the same world (the same pack and manifest) in
        // the same run frame keeps every resident tile; any other world or frame drops them. The active set is empty
        // until the next ensure_active. Never while an ensure_active is pending.
        virtual void open(std::shared_ptr<const world_asset::world_asset_pack> pack, const geo::run_frame& frame) = 0;

        void open(world_asset::world_asset_pack pack, const geo::run_frame& frame)
        {
            open(std::make_shared<const world_asset::world_asset_pack>(std::move(pack)), frame);
        }

        // R, fixed once every host has subscribed (05 §4 step 7). Never while an ensure_active is pending.
        virtual void set_active_radius(double radius_m) = 0;

        // Makes the active set for the centres resident: every full-detail tile within R of any centre, or every
        // tile when the world lies within R everywhere. Completes once all of them are resident (a step waits only
        // here, for a missing active tile), then publishes it as tile_source::active(). Then prefetches, in the
        // background, the tiles within R of each centre's position extrapolated by its velocity over
        // prefetch_horizon. Fails with a tile's load error. One at a time; completes on the calling thread when
        // nothing is missing, else on a loader thread.
        virtual void ensure_active(std::span<const active_centre> centres, ensure_completion done) = 0;

        // Drops the world and every tile (a load of another world calls open instead)
        virtual void close() = 0;
    };
} // namespace avis::world

#endif
