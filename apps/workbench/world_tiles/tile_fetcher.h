#ifndef AVIS_WORKBENCH_WORLD_TILES_TILE_FETCHER_H
#define AVIS_WORKBENCH_WORLD_TILES_TILE_FETCHER_H

// Fetches the world tiles the tile cache lacks from the World (docs/design/12-workbench.md §12; `asset`, 02 §5.10): in
// the order the representation wants them (visible and near first), at most 4 in flight, each into the cache.
//
// - want() replaces the queue with the tiles wanted now, most wanted first; a tile already cached, in flight or failed
//   is skipped. Fetches start at once, up to the limit, and more as they finish (poll).
// - A tile whose fetch failed isn't asked for again until set_fetch() (the next run), so a World that can't serve it
//   isn't asked at every update. The failure is logged once.
// - Without a fetch function (no run yet) nothing is fetched; the queue waits for one.
//
// Threads: the owner's (the simulation thread's) for every call; the fetches complete on the IO context and wait for
// poll().

#include "world_tiles/tile_cache.h"

#include "avis/any_sender_of.h"
#include "avis/network/protocol/world/asset.h"

#include <exec/async_scope.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace avis::workbench::world_tiles
{
    // A tile's glTF from the World: world_endpoint::asset, with no Zenoh in it
    using tile_fetch = std::function<any_sender_of<network::protocol::world::asset_reply>(
        std::uint64_t tile_id, std::uint8_t lod, std::uint64_t hash)>;

    struct tile_request
    {
        std::uint64_t tile_id = 0;
        std::uint8_t lod = 0;
        std::uint64_t hash = 0;

        friend bool operator==(const tile_request&, const tile_request&) = default;
    };

    class tile_fetcher
    {
    public:
        static constexpr std::size_t maximum_in_flight = 4;

        // The cache outlives this object
        explicit tile_fetcher(tile_cache& cache) : cache_{ cache } {}

        ~tile_fetcher(); // stops the fetches and waits for them

        tile_fetcher(const tile_fetcher&) = delete;
        tile_fetcher& operator=(const tile_fetcher&) = delete;

        // A new source (a new run's World), or none; the failed tiles may be asked for again. Fetches in flight finish.
        void set_fetch(tile_fetch fetch);

        // The missing tiles wanted now, most wanted first
        void want(std::vector<tile_request> wanted);

        // The fetches that finished: the hashes now in the cache. Starts the next ones.
        std::vector<std::uint64_t> poll();

        std::size_t in_flight() const noexcept
        {
            return in_flight_.size();
        }

        std::size_t queued() const noexcept
        {
            return queue_.size();
        }

        // Fetches started, for tests and the statistics
        std::uint64_t started() const noexcept
        {
            return started_;
        }

    private:
        struct outcome
        {
            tile_request tile;
            result<void> stored;
        };

        void start_next();
        void finish(const tile_request& tile, result<void> stored) noexcept;

        tile_cache& cache_;
        tile_fetch fetch_;
        std::vector<tile_request> queue_;
        std::unordered_set<std::uint64_t> in_flight_; // hashes
        std::unordered_set<std::uint64_t> failed_;
        std::uint64_t started_ = 0;

        std::mutex mutex_;
        std::vector<outcome> finished_;

        exec::async_scope fetches_;
    };
} // namespace avis::workbench::world_tiles

#endif
