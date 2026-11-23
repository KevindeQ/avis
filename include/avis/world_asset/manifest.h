#ifndef AVIS_WORLD_ASSET_MANIFEST_H
#define AVIS_WORLD_ASSET_MANIFEST_H

// The manifest of a world asset pack, manifest.yaml (docs/design/04a-mesh-world.md §6.2, §6.4; the schema is in 04a
// appendix B). Parsing is pure: the bytes in, a manifest or a world error out.

#include "avis/error.h"
#include "avis/geo/cell_id.h"
#include "avis/geo/geodetic.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world_asset
{
    // A pack's format version (04a §6.4): append-only changes keep the major version; readers refuse an unknown major
    struct format_version
    {
        std::uint16_t major = 0;
        std::uint16_t minor = 0;

        bool operator==(const format_version&) const = default;
    };

    // The version this build writes and reads; a pack with another major version is refused
    inline constexpr format_version pack_format_version{ 1, 0 };

    // What a pack offers (04a §6.2, 02 §5.2's world_entry)
    enum class pack_capability : std::uint8_t
    {
        recorded_actors,
        stationary_actors,
        semantics,
        textures,
        reflectivity
    };

    std::string_view to_string(pack_capability capability) noexcept;

    // A drive's recorded time, on the recording's own clock (int64 nanoseconds)
    struct time_window
    {
        std::int64_t start_ns = 0;
        std::int64_t end_ns = 0;

        bool operator==(const time_window&) const = default;
    };

    // The sun as the drive saw it (04a §8): azimuth clockwise from north, elevation above the horizon, in degrees
    struct sun_position
    {
        double azimuth_deg = 0.0;
        double elevation_deg = 0.0;

        bool operator==(const sun_position&) const = default;
    };

    // One drive the world was built from
    struct drive
    {
        std::string id;
        std::string recording_id; // the sequence pack's directory under the World's dataset roots (04 §4.1)
        time_window window;
        double epoch = 0.0; // the recording's epoch (decimal year, 04a §2.1)
        sun_position sun;
        bool main = false; // the main drive: actors, routes, spawns and the sun come from it

        bool operator==(const drive&) const = default;
    };

    // The cell version the world pins for one anchor cell (04a §6.4)
    struct cell_version_pin
    {
        geo::cell_id anchor; // level 16
        std::uint32_t version = 0;

        bool operator==(const cell_version_pin&) const = default;
    };

    // How well one leaf tile was reconstructed (04a §1, provenance)
    struct tile_quality
    {
        geo::cell_id tile; // level 20
        double coverage = 0.0; // 0 … 1
        double pose_quality = 0.0; // 0 … 1
        double absolute_accuracy_m = 0.0; // ≥ 0

        bool operator==(const tile_quality&) const = default;
    };

    // The tool that built the pack (04b §10)
    struct tool_info
    {
        std::string version;
        std::uint64_t configuration_hash = 0; // xxh3 of the build configuration
        std::uint64_t lock_hash = 0; // xxh3 of the uv lock file

        bool operator==(const tool_info&) const = default;
    };

    // One reconstruction setting, its key path joined by '.' (list items by their index) and its value's text
    struct setting
    {
        std::string key;
        std::string value;

        bool operator==(const setting&) const = default;
    };

    struct manifest
    {
        world_asset::format_version format_version;
        std::string world_id; // also the pack's directory name
        std::string name;
        std::string licence;
        geo::datum datum;
        std::vector<drive> drives; // in the file's order; source_drive in the index counts in it
        std::vector<cell_version_pin> cell_versions; // sorted by anchor id
        std::vector<pack_capability> capabilities; // sorted, unique
        std::vector<std::string> unknown_capabilities; // names this build doesn't know (a newer minor), sorted
        std::uint32_t class_table_version = 0;
        std::vector<setting> reconstruction; // sorted by key
        std::vector<world_asset::tile_quality> tile_quality; // sorted by tile id
        tool_info tool;

        // xxh3 over the file's bytes: the value a world setup pins (04 §2.3)
        std::uint64_t manifest_hash = 0;

        bool has(pack_capability capability) const noexcept;

        // The one drive with main: true
        const drive& main_drive() const noexcept;

        // The pinned version of an anchor cell, if the world has the cell
        std::optional<std::uint32_t> pinned_version(geo::cell_id anchor) const noexcept;

        // The quality of a leaf tile, or null when the manifest has none for it
        const world_asset::tile_quality* quality_of(geo::cell_id tile) const noexcept;

        bool operator==(const manifest&) const = default;
    };

    // xxh3 over the manifest's bytes (04 §2.3)
    std::uint64_t manifest_hash(std::span<const std::byte> bytes) noexcept;

    // Parses manifest.yaml. source names the file in messages. Fails with world_asset_error_kind:
    // - unsupported_format_version for a major version other than pack_format_version's (read before anything else,
    //   so a newer pack is reported as such even when the rest doesn't parse);
    // - manifest_invalid for YAML that doesn't parse, a missing or mistyped field, or a value out of range, with the
    //   line, column and key path.
    // Unknown keys are ignored (a newer minor version may add them).
    result<manifest> parse_manifest(std::span<const std::byte> bytes, std::string_view source = "manifest.yaml");
    result<manifest> parse_manifest(std::string_view text, std::string_view source = "manifest.yaml");
} // namespace avis::world_asset

#endif
