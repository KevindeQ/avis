#ifndef AVIS_WORLD_ASSET_TILE_INDEX_H
#define AVIS_WORLD_ASSET_TILE_INDEX_H

// The tile index of a world asset pack, index.bin (docs/design/04a-mesh-world.md §6.2, the byte layout in 04a
// appendix C): one entry per tile, LOD and cell version, memory-mapped and checked once at open. Every query answers
// for the cell versions the manifest pins; older versions stay in the file, unreachable through the queries.

#include "avis/error.h"
#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/io/mapped_file.h"
#include "avis/world_asset/manifest.h"

#include <Eigen/Core>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world_asset
{
    inline constexpr std::array<char, 4> index_magic{ 'A', 'V', 'W', 'I' };
    inline constexpr format_version index_format_version{ 1, 0 };
    inline constexpr std::size_t index_header_size = 32; // the smallest header this build reads
    inline constexpr std::size_t index_entry_size = 104; // the smallest entry this build reads

    // The appearance slot's kinds (04a §8, D-257). None is defined yet; readers ignore kinds they don't know.
    enum class appearance_kind : std::uint8_t
    {
        none = 0
    };

    // An optional reference to a later appearance layer; empty (kind none) by default
    struct appearance_slot
    {
        std::uint8_t kind = 0; // an appearance_kind, or one this build doesn't know
        std::uint64_t asset_hash = 0;

        bool operator==(const appearance_slot&) const = default;
    };

    // One index entry: a tile mesh at one LOD and cell version
    struct tile_entry
    {
        geo::cell_id tile; // the cell the mesh covers; its level is the LOD
        std::uint8_t lod = geo::leaf_level; // 17 … 20 (04a §3.2)
        std::uint32_t cell_version = 0;
        geo::cell_id anchor; // the level-16 cell whose frame the tile is stored in
        Eigen::Vector3d origin = Eigen::Vector3d::Zero(); // the tile origin in the anchor frame
        Eigen::Vector3f aabb_min = Eigen::Vector3f::Zero(); // the bounds in the anchor frame, relative to the origin
        Eigen::Vector3f aabb_max = Eigen::Vector3f::Zero();
        std::uint64_t gltf_hash = 0; // xxh3 of the tile's .glb
        std::vector<std::uint64_t> texture_hashes; // textures/<hash>.ktx2, in the entry's order
        std::uint16_t source_drive = 0; // an index into manifest::drives (04a §8)
        appearance_slot appearance;

        bool operator==(const tile_entry&) const = default;
    };

    class tile_index
    {
    public:
        tile_index() = default; // empty

        // Maps and checks index.bin against the manifest. Fails with io errors when the file can't be mapped,
        // unsupported_format_version for another major version, and index_invalid for anything that doesn't fit
        // (layout, ordering, cells, ranges, an anchor the manifest doesn't pin, a source drive it doesn't list).
        static result<tile_index> open(const std::filesystem::path& path, const world_asset::manifest& manifest);

        // The same checks on bytes in memory, which the index copies; source names them in messages
        static result<tile_index> from_bytes(
            std::span<const std::byte> bytes,
            const world_asset::manifest& manifest,
            std::string_view source = "index.bin");

        world_asset::format_version format_version() const noexcept
        {
            return format_version_;
        }

        // Every entry in the file, all cell versions, sorted by (tile, lod, cell version)
        std::size_t entry_count() const noexcept
        {
            return entry_count_;
        }

        tile_entry entry(std::size_t index) const;

        // The entries of the pinned cell versions, sorted by (tile, lod): what the queries answer from
        std::size_t size() const noexcept
        {
            return pinned_.size();
        }

        tile_entry at(std::size_t index) const;

        std::vector<tile_entry> tiles() const;

        // The pinned entry of the mesh covering tile at lod: tile itself when its level is lod, else its ancestor at
        // lod. Empty when there's none, or when tile is coarser than lod.
        std::optional<tile_entry> find(geo::cell_id tile, std::uint8_t lod) const;

        // The pinned entries stored in an anchor cell's frame, every LOD, sorted by (tile, lod)
        std::vector<tile_entry> tiles_in(geo::cell_id anchor) const;

        // The pinned entries at lod whose bounds, in the run frame, meet the horizontal circle around point_in_run:
        // each tile's anchor-frame box is carried into the run frame (anchor_to_run), bounded by the run frame's axes
        // and tested in x and y (z is ignored). Sorted by tile.
        std::vector<tile_entry> tiles_near(
            const Eigen::Vector3d& point_in_run,
            double radius_m,
            const geo::run_frame& frame,
            std::uint8_t lod = geo::leaf_level) const;

    private:
        result<void> check(const world_asset::manifest& manifest, std::string_view source);
        std::uint64_t texture_hash(std::size_t index) const noexcept;

        io::mapped_file file_;
        std::vector<std::byte> owned_; // from_bytes's copy
        std::span<const std::byte> bytes_;

        world_asset::format_version format_version_;
        std::size_t entry_size_ = index_entry_size;
        std::size_t entry_count_ = 0;
        std::size_t entries_offset_ = 0;
        std::size_t texture_table_offset_ = 0;
        std::size_t texture_hash_count_ = 0;
        std::vector<std::uint32_t> pinned_; // indices of the pinned entries, in file order
    };
} // namespace avis::world_asset

#endif
