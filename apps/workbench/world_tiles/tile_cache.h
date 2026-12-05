#ifndef AVIS_WORKBENCH_WORLD_TILES_TILE_CACHE_H
#define AVIS_WORKBENCH_WORLD_TILES_TILE_CACHE_H

// The Workbench's tile cache (docs/design/12-workbench.md §12, D-270): the world tiles' glTF files the World sent,
// one file per hash, "<16 lowercase hex digits>.glb" in one folder. A hash identifies content, so a cached tile is
// valid for every world and run that uses it. Textures join with milestone 2 (task 22).
//
// - Least recently used files go first once the files are over the size limit, but never the file just stored. The
//   order is kept in the files' last-write times, so it survives a restart: find() sets the time of the file it finds.
// - store() checks the content's XXH3-64 against the hash and writes the file atomically through the IO layer (a
//   temporary file renamed over it), so a half-written file is never found. Leftover temporary files are removed when
//   the cache opens.
//
// Threads: any. The index is under a mutex; store() completes on a parallel worker.

#include "avis/any_sender_of.h"
#include "avis/error.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

namespace avis::io
{
    class io_context;
} // namespace avis::io

namespace avis::workbench::world_tiles
{
    struct tile_cache_settings
    {
        std::filesystem::path path; // the folder; created when it isn't there
        std::uint64_t size_limit = std::uint64_t{ 8 } << 30; // bytes; 8 GiB

        friend bool operator==(const tile_cache_settings&, const tile_cache_settings&) = default;
    };

    class tile_cache
    {
    public:
        // Opens the folder, creating it, and indexes its tile files; files over the limit are evicted at once. Fails
        // with an io error when the folder can't be made or read.
        static result<std::unique_ptr<tile_cache>> open(io::io_context& io, tile_cache_settings settings);

        tile_cache(const tile_cache&) = delete;
        tile_cache& operator=(const tile_cache&) = delete;

        // The tile's file, now the most recently used one; nullopt when it isn't cached
        std::optional<std::filesystem::path> find(std::uint64_t hash);

        bool contains(std::uint64_t hash) const;

        // Writes the tile's file and evicts what goes over the limit; the file's path. Fails with
        // invalid_configuration when the content's XXH3-64 isn't the hash, and with the IO layer's errors.
        any_sender_of<std::filesystem::path> store(std::uint64_t hash, std::vector<std::byte> contents);

        // Where the tile's file is, cached or not
        std::filesystem::path path_of(std::uint64_t hash) const;

        std::size_t count() const;
        std::uint64_t size_bytes() const;

        const tile_cache_settings& settings() const noexcept
        {
            return settings_;
        }

    private:
        struct entry
        {
            std::uint64_t size = 0;
            std::uint64_t last_use = 0; // larger: more recent
        };

        tile_cache(io::io_context& io, tile_cache_settings settings) : io_{ io }, settings_{ std::move(settings) } {}

        // Under the lock: drops least recently used files until the total fits, keeping `keep`
        void evict(std::optional<std::uint64_t> keep);
        void added(std::uint64_t hash, std::uint64_t size) noexcept;

        io::io_context& io_;
        const tile_cache_settings settings_;

        mutable std::mutex mutex_;
        std::unordered_map<std::uint64_t, entry> entries_;
        std::uint64_t total_ = 0;
        std::uint64_t uses_ = 0; // the last last_use given
    };

    // The hash a tile file's name gives, or nullopt for a name that isn't one
    std::optional<std::uint64_t> tile_hash_of(const std::filesystem::path& file);
} // namespace avis::workbench::world_tiles

#endif
