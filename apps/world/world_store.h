#ifndef AVIS_WORLD_WORLD_STORE_H
#define AVIS_WORLD_WORLD_STORE_H

// The world store (docs/design/05-world.md §5.1, §5.2, §3): the tiles of the run's world, resident on demand, and
// each step's active set (D-221). It implements tile_source and tile_residency (tile_source.h).
//
// - Loading. A tile is loaded on a loader thread (a long-running pool thread; 05 §2.1's IO threads) with task 16.6's
//   loader: its .glb through the asset cache, then into the run frame, then welded. Active tiles and reads go before
//   prefetch.
// - Welding is deterministic: a tile is welded against the borders of every neighbour the world has, as loaded, not
//   against whichever neighbours happen to be resident. A neighbour that isn't resident is loaded for its borders
//   only, which are kept (they're small). So a tile's vertices never depend on load order or timing, and a step's
//   results never depend on what was prefetched (05 §3).
// - Eviction is least recently used over the resident tiles outside the active set, whenever the resident bytes are
//   over the memory budget. Active tiles are never evicted, even when they alone are over it (that's warned once per
//   world).
// - A restart of the same world in the same run frame keeps the resident tiles (05 §4).
//
// Only full-detail tiles (geo::leaf_level) are resident; the far ring's coarse LODs come with the cameras (task 22).

#include "world/tile_source.h"

#include "avis/error.h"
#include "avis/io/io_context.h"
#include "avis/threading/thread_pool.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace avis::world
{
    struct world_store_options
    {
        std::uint64_t memory_budget = std::uint64_t{ 8 } << 30; // world_store.memory_budget
        std::chrono::milliseconds prefetch_horizon{ 2'000 }; // world_store.prefetch_horizon
        std::size_t loader_threads = 2;
    };

    // Counters for telemetry, from the store's creation
    struct world_store_telemetry
    {
        std::size_t resident_tiles = 0;
        std::uint64_t resident_bytes = 0;
        std::size_t active_tiles = 0;
        std::uint64_t loads = 0; // tiles made resident
        std::uint64_t border_loads = 0; // neighbours loaded only for their borders
        std::uint64_t load_failures = 0;
        std::uint64_t evictions = 0;
        std::uint64_t prefetch_hits = 0; // tiles resident when they became active
        std::uint64_t prefetch_misses = 0; // tiles an ensure_active had to load
        std::uint64_t waits = 0; // ensure_active calls that waited for a tile
        std::chrono::nanoseconds wait_time{ 0 }; // their total wait
    };

    class world_store final : public tile_source, public tile_residency
    {
    public:
        // Starts the loader threads on `pool`; tiles are read on `io`. Fails with the pool's errors.
        static result<std::unique_ptr<world_store>>
            create(io::io_context& io, threading::thread_pool& pool, world_store_options options = {});

        // Stops the loader threads (a load in progress finishes); pending reads and ensure_actives fail with
        // generic cancelled
        ~world_store() override;

        world_store(const world_store&) = delete;
        world_store& operator=(const world_store&) = delete;

        // tile_source
        std::shared_ptr<const active_set> active() const override;
        std::vector<geo::cell_id> tiles_near(const Eigen::Vector3d& point_in_run, double radius_m) const override;
        void read(geo::cell_id tile, read_completion done) override;

        // tile_residency
        using tile_residency::open;
        void open(std::shared_ptr<const world_asset::world_asset_pack> pack, const geo::run_frame& frame) override;
        void set_active_radius(double radius_m) override;
        void ensure_active(std::span<const active_centre> centres, ensure_completion done) override;
        void close() override;

        // Any thread
        world_store_telemetry telemetry() const;

        // True when the tile is resident (tests and diagnostics)
        bool resident(geo::cell_id tile) const;

        // Waits until no load is queued or running (tests: after a prefetch)
        void wait_idle() const;

    private:
        struct impl;
        explicit world_store(std::unique_ptr<impl> state) noexcept;

        std::unique_ptr<impl> impl_;
    };
} // namespace avis::world

#endif
