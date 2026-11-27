#ifndef AVIS_TESTS_WORLD_ASSET_TEST_SUPPORT_H
#define AVIS_TESTS_WORLD_ASSET_TEST_SUPPORT_H

// Shared by the world asset pack tests: the checked-in two-tile fixture (written by
// tools/world-builder/scripts/make_world_asset_fixture.py), a small manifest, and an index.bin writer that follows
// docs/design/04a-mesh-world.md appendix C on its own, independent of the reader.

#include "avis/geo/cell_id.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace avis::tests::world_asset
{
    inline std::filesystem::path fixture_directory()
    {
        return std::filesystem::path{ AVIS_TEST_WORLD_ASSET_DIRECTORY } / "two_tiles";
    }

    // The fixture's cells (see the script)
    inline geo::cell_id fixture_anchor_p()
    {
        return *geo::cell_id::from_xyz(16, 34297, 22504); // pinned at version 2
    }

    inline geo::cell_id fixture_anchor_q()
    {
        return *geo::cell_id::from_xyz(16, 34298, 22504); // pinned at version 1
    }

    inline geo::cell_id fixture_tile_a()
    {
        return *geo::cell_id::from_xyz(20, 34297 * 16 + 7, 22504 * 16 + 7);
    }

    inline geo::cell_id fixture_tile_b()
    {
        return *geo::cell_id::from_xyz(20, 34297 * 16 + 8, 22504 * 16 + 7);
    }

    inline geo::cell_id fixture_tile_c()
    {
        return *geo::cell_id::from_xyz(20, 34298 * 16, 22504 * 16 + 7);
    }

    // Copies the fixture pack to directory/two_tiles (a pack's directory is its world id) and returns that path
    inline std::filesystem::path copy_fixture(const std::filesystem::path& directory)
    {
        const std::filesystem::path copy = directory / "two_tiles";
        std::filesystem::copy(fixture_directory(), copy, std::filesystem::copy_options::recursive);
        return copy;
    }

    // A valid manifest with one drive and the fixture's two anchors, P at version 2 and Q at version 1
    inline std::string small_manifest()
    {
        return R"(format_version: { major: 1, minor: 0 }
world_id: small
name: Small
licence: CC0-1.0
datum: { realisation: itrf2020, epoch: 2020.0 }
drives:
  - id: only
    recording_id: rec
    time_window: { start_ns: 0, end_ns: 10 }
    epoch: 2024.5
    sun: { azimuth_deg: 180.0, elevation_deg: 30.0 }
    main: true
cell_versions:
  "16/34297/22504": 2
  "16/34298/22504": 1
capabilities: []
class_table_version: 1
tool: { version: "1", configuration_hash: "0000000000000001", lock_hash: "0000000000000002" }
)";
    }

    // One index entry as written
    struct written_entry
    {
        std::uint64_t tile = 0;
        std::uint64_t anchor = 0;
        std::array<double, 3> origin{};
        std::uint64_t gltf_hash = 0;
        std::uint64_t appearance_hash = 0;
        std::array<float, 3> aabb_min{ -1.0F, -1.0F, -1.0F };
        std::array<float, 3> aabb_max{ 1.0F, 1.0F, 1.0F };
        std::uint32_t cell_version = 0;
        std::uint32_t texture_first = 0;
        std::uint32_t texture_count = 0;
        std::uint16_t source_drive = 0;
        std::uint8_t lod = 20;
        std::uint8_t appearance_kind = 0;
    };

    inline written_entry entry_for(const geo::cell_id tile, const std::uint32_t version)
    {
        written_entry entry;
        entry.tile = tile.value();
        entry.anchor = tile.ancestor(geo::anchor_level).value();
        entry.lod = tile.level();
        entry.cell_version = version;
        entry.gltf_hash = tile.value() ^ version;
        return entry;
    }

    // index.bin from its parts. The sizes and the table offset default to what the parts need.
    struct index_writer
    {
        std::array<char, 4> magic{ 'A', 'V', 'W', 'I' };
        std::uint16_t major = 1;
        std::uint16_t minor = 0;
        std::uint32_t header_size = 32;
        std::uint32_t entry_size = 104;
        std::vector<written_entry> entries;
        std::vector<std::uint64_t> textures;
        std::uint64_t texture_table_offset = 0; // 0: right after the entries
        std::size_t padding_after_entries = 0;

        std::vector<std::byte> bytes() const
        {
            std::vector<std::byte> out;
            const auto put = [&](const auto value)
            {
                const std::size_t at = out.size();
                out.resize(at + sizeof(value));
                std::memcpy(out.data() + at, &value, sizeof(value));
            };
            const std::uint64_t table =
                texture_table_offset != 0 ?
                    texture_table_offset :
                    header_size + std::uint64_t{ entry_size } * entries.size() + padding_after_entries;
            for (const char c : magic)
            {
                put(c);
            }
            put(major);
            put(minor);
            put(header_size);
            put(entry_size);
            put(static_cast<std::uint32_t>(entries.size()));
            put(static_cast<std::uint32_t>(textures.size()));
            put(table);
            out.resize(header_size);
            for (const written_entry& entry : entries)
            {
                const std::size_t start = out.size();
                put(entry.tile);
                put(entry.anchor);
                for (const double v : entry.origin)
                {
                    put(v);
                }
                put(entry.gltf_hash);
                put(entry.appearance_hash);
                for (const float v : entry.aabb_min)
                {
                    put(v);
                }
                for (const float v : entry.aabb_max)
                {
                    put(v);
                }
                put(entry.cell_version);
                put(entry.texture_first);
                put(entry.texture_count);
                put(entry.source_drive);
                put(entry.lod);
                put(entry.appearance_kind);
                out.resize(start + entry_size); // reserved bytes and a newer minor version's fields
            }
            out.resize(static_cast<std::size_t>(table));
            for (const std::uint64_t texture : textures)
            {
                put(texture);
            }
            return out;
        }
    };
} // namespace avis::tests::world_asset

#endif
