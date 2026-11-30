#ifndef AVIS_DRIVER_HOST_TILE_PAYLOAD_CACHE_H
#define AVIS_DRIVER_HOST_TILE_PAYLOAD_CACHE_H

// The tile payloads fetched from Worlds (docs/design/05a-driver-host.md §5.2, 02a §7.2): decoded in memory, and on disk
// across runs and processes (driver_host.yaml's `tile_cache`), each with its own limit and the least recently used
// payload evicted first. A payload is content-addressed by the stored tile's hash, the LOD and the filter, so one that
// is cached is valid for every run and World.
//
// On disk: <hash>-<lod>-<filter>.tile, an xxh3 of the rest (8 bytes, little endian) and the reply's frame. A file
// that's damaged, or of another protocol version, is fetched again. Processes may share the directory: a file that's
// gone is a miss. The disk is an optimisation, so a directory that can't be used is a warning, not an error.
//
// On the step executor, except the sizes and the count, which any thread may read; the files go through the runtime's
// IO context.

#include "driver_host/model/world_services.h"

#include "avis/error.h"
#include "avis/network/key_expressions.h"
#include "avis/network/message_buffer.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>

namespace avis::driver_host
{
    class tile_payload_cache
    {
    public:
        // Of the meshes the cache itself keeps in memory; a model's own are its business
        static constexpr std::uint64_t default_memory_limit = std::uint64_t{ 512 } << 20;

        // Creates the directory and reads what it holds. The limits are in bytes.
        tile_payload_cache(
            std::filesystem::path directory,
            std::uint64_t size_limit,
            std::uint64_t memory_limit = default_memory_limit);

        tile_payload_cache(const tile_payload_cache&) = delete;
        tile_payload_cache& operator=(const tile_payload_cache&) = delete;

        // The payload's mesh, from memory, from disk, or from `fetch`, which gives the World's reply (a frame of
        // tile_payload). Fails with fetch's errors, and with the protocol's when the reply isn't a tile.
        result<std::shared_ptr<const model::tile_mesh>>
            get(const network::keys::tile_key& key, const std::function<result<network::message_buffer>()>& fetch);

        // What's on disk, in bytes, as far as this process knows
        std::uint64_t disk_size() const noexcept
        {
            return disk_size_;
        }

        // The meshes it keeps in memory, in bytes
        std::uint64_t memory_size() const noexcept
        {
            return memory_size_;
        }

        // The payloads asked of a World so far
        std::uint64_t fetches() const noexcept
        {
            return fetches_;
        }

    private:
        struct memory_entry
        {
            std::string name;
            std::shared_ptr<const model::tile_mesh> mesh;
            std::uint64_t size = 0;
        };

        struct disk_entry
        {
            std::uint64_t size = 0;
            std::filesystem::file_time_type used;
        };

        void scan();
        std::shared_ptr<const model::tile_mesh> read(const std::string& name);
        void write(const std::string& name, std::span<const std::byte> frame);
        void keep(const std::string& name, std::shared_ptr<const model::tile_mesh> mesh);
        void mark_used(const std::string& name);
        void note(const std::string& name, std::uint64_t size, std::filesystem::file_time_type used);
        void forget(const std::string& name);
        void evict(const std::string& newest);
        std::filesystem::file_time_type now();

        std::filesystem::path directory_;
        std::uint64_t size_limit_;
        std::uint64_t memory_limit_;
        bool on_disk_ = false;

        std::map<std::string, disk_entry> files_;
        std::atomic<std::uint64_t> disk_size_ = 0;
        std::filesystem::file_time_type last_used_{}; // every use has its own time

        std::list<memory_entry> recent_; // the most recently used first
        std::unordered_map<std::string, std::list<memory_entry>::iterator> meshes_;
        std::atomic<std::uint64_t> memory_size_ = 0;
        std::atomic<std::uint64_t> fetches_ = 0;
    };
} // namespace avis::driver_host

#endif
