#ifndef AVIS_WORLD_ASSET_ACTORS_H
#define AVIS_WORLD_ASSET_ACTORS_H

// The actors of a world asset pack, actors.bin (docs/design/04a-mesh-world.md §7; the byte layout is in 04a appendix
// D): recorded actors with their tracks and stationary actors with one pose, each in the anchor frame of the cell
// where it starts. Reading is pure; the interpolation the World steps them with (05 §6.1) is here too.

#include "avis/error.h"
#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/world_asset/class_table.h"
#include "avis/world_asset/manifest.h"

#include <Eigen/Core>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace avis::world_asset
{
    inline constexpr std::array<char, 4> actors_magic{ 'A', 'V', 'W', 'A' };
    inline constexpr format_version actors_format_version{ 1, 0 };
    inline constexpr std::size_t actors_header_size = 48; // the smallest sizes this build reads
    inline constexpr std::size_t recorded_actor_size = 48;
    inline constexpr std::size_t stationary_actor_size = 96;
    inline constexpr std::size_t track_sample_size = 64;

    // An actor whose box floats or sinks more than this above or below the ground is flagged (D-225)
    inline constexpr double height_offset_flag_m = 0.10;

    // One pose of a track: the box's centre and orientation (body x forward, z up), box frame → anchor frame, at a
    // time on the recording's clock
    struct track_sample
    {
        std::int64_t time_ns = 0;
        geo::rigid_transform pose;
    };

    // What every actor has
    struct actor_box
    {
        std::uint32_t track_id = 0; // the source's object id, stable within the drive (04 §4.3)
        class_id actor_class = 0; // an id of the class table (04a §5)
        Eigen::Vector3f extent = Eigen::Vector3f::Zero(); // the box's full length, width and height in metres
        geo::cell_id anchor; // the level-16 cell whose frame the poses are in: where the actor starts
        float height_offset_m = 0.0F; // the box's bottom above the ground below (negative: below it), measured
        bool height_offset_large = false; // |height offset| above height_offset_flag_m, for the Workbench (D-225)
    };

    // An actor that moves along its track; it exists from its first sample to its last (05 §6.1)
    struct recorded_actor : actor_box
    {
        std::vector<track_sample> track; // at least one sample, strictly increasing times
    };

    // An actor with one pose, kept per drive and never merged across drives (04a §7)
    struct stationary_actor : actor_box
    {
        geo::rigid_transform pose;
        std::uint16_t source_drive = 0; // an index into manifest::drives
    };

    struct actor_set
    {
        world_asset::format_version format_version = actors_format_version;
        std::vector<recorded_actor> recorded; // sorted by track id, each once
        std::vector<stationary_actor> stationary; // sorted by (track id, source drive), each pair once

        // nullptr when there's no recorded actor with the id
        const recorded_actor* find_recorded(std::uint32_t track_id) const noexcept;
    };

    // Reads actors.bin. source names the file in messages. Fails with world_asset_error_kind:
    // - unsupported_format_version for another major version;
    // - actors_invalid for anything else that doesn't fit: the magic, the sizes, the order of the actors, a sample
    //   range that isn't the next one, a cell that isn't a level-16 cell, a class the table doesn't have, a source
    //   drive the manifest doesn't list, values that aren't finite, an extent that isn't positive, a rotation that
    //   isn't a unit quaternion (within 1e-6), sample times that don't increase.
    result<actor_set> read_actors(
        std::span<const std::byte> bytes,
        const manifest& manifest,
        std::string_view source = "actors.bin",
        const class_table& classes = avis_class_table());

    // The same from a file, memory-mapped while it's read; io errors when it can't be mapped
    result<actor_set> read_actors(
        const std::filesystem::path& path, const manifest& manifest, const class_table& classes = avis_class_table());

    // The pose at time_ns: a sample's own pose at its time, else between the two samples around it, the position
    // linear in f64 and the rotation by slerp (05 §6.1, 04 §4.5). Empty before the first sample and after the last.
    std::optional<geo::rigid_transform> pose_at(std::span<const track_sample> track, std::int64_t time_ns);
    std::optional<geo::rigid_transform> pose_at(const recorded_actor& actor, std::int64_t time_ns);

    // The actor in another frame: its poses carried by anchor_to_run(actor.anchor, frame.anchor), and its anchor the
    // run frame's (the run frame is its anchor's anchor frame, 04a §2.3)
    recorded_actor to_run_frame(const recorded_actor& actor, const geo::run_frame& frame);
    stationary_actor to_run_frame(const stationary_actor& actor, const geo::run_frame& frame);
} // namespace avis::world_asset

#endif
