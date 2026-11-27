#ifndef AVIS_WORLD_ASSET_WORLD_ASSET_PACK_H
#define AVIS_WORLD_ASSET_WORLD_ASSET_PACK_H

// A world asset pack on disk, <pack_root>/<world_id>/ (docs/design/04a-mesh-world.md §6.1): its manifest and tile
// index, and the scan of the World's worlds.roots (01 §7) for world_describe's catalogue (02 §5.2). Synchronous: the
// manifest is small and the index is memory-mapped.

#include "avis/error.h"
#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/geo/geodetic.h"
#include "avis/scene/bounds.h"
#include "avis/world_asset/actors.h"
#include "avis/world_asset/manifest.h"
#include "avis/world_asset/routes.h"
#include "avis/world_asset/tile_index.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace avis::world_asset
{
    class world_asset_pack
    {
    public:
        // Reads manifest.yaml and index.bin of the pack in directory. Fails with world_asset_error_kind:
        // - pack_not_found when directory or its manifest.yaml doesn't exist;
        // - unsupported_format_version for another major version of the manifest or the index, or a class table
        //   version newer than this build's;
        // - manifest_invalid (also when world_id isn't the directory's name) and index_invalid as parse_manifest and
        //   tile_index::open report them, index_invalid too when index.bin is missing;
        // and with io errors when a file exists but can't be read.
        static result<world_asset_pack> open(const std::filesystem::path& directory);

        const std::filesystem::path& directory() const noexcept
        {
            return directory_;
        }

        const world_asset::manifest& manifest() const noexcept
        {
            return manifest_;
        }

        const tile_index& index() const noexcept
        {
            return index_;
        }

        // tiles/<anchor z_x_y>/<tile z_x_y>.<lod>.<gltf hash>.glb under the pack (04a §6.1); the hash is 16 lowercase
        // hexadecimal digits
        std::filesystem::path tile_path(const tile_entry& entry) const;

        // textures/<hash>.ktx2 under the pack
        std::filesystem::path texture_path(std::uint64_t hash) const;

        // actors.bin and routes.yaml under the pack (04a §6.1, §7)
        std::filesystem::path actors_path() const;
        std::filesystem::path routes_path() const;

        // Reads actors.bin (read_actors). A pack without the file has no actors, unless its manifest lists
        // recorded_actors or stationary_actors, which makes the missing file actors_invalid.
        result<actor_set> read_actors() const;

        // Reads routes.yaml (parse_routes); a pack without the file has no routes and no spawns
        result<route_set> read_routes() const;

    private:
        std::filesystem::path directory_;
        world_asset::manifest manifest_;
        tile_index index_;
    };

    // The world's extent in the run frame, for world_tiles and the scene's world bounds: the union of every pinned
    // index entry's box (every LOD), each carried into the run frame by its anchor's anchor_to_run through its eight
    // corners in f64, then rounded out to f32. Empty for a pack without tiles.
    scene::aabb world_bounds(const world_asset_pack& pack, const geo::run_frame& frame);

    // What the catalogue shows of a pack (02 §5.2's world_entry)
    struct pack_summary
    {
        std::string world_id;
        std::string name;
        std::uint64_t manifest_hash = 0;
        world_asset::format_version format_version;
        std::vector<pack_capability> capabilities;
        std::string main_drive; // its id
        time_window recorded_time; // the main drive's window
        std::vector<geo::cell_id> anchors; // the pinned anchor cells, sorted
        geo::geodetic wgs84_min; // the anchors' corners' smallest latitude and longitude (height 0); the box
        geo::geodetic wgs84_max; // doesn't handle a world across the antimeridian
        std::vector<std::string> routes; // their names, sorted
        std::vector<std::string> spawns;

        bool operator==(const pack_summary&) const = default;
    };

    // The summary of a manifest, and of the routes file when there's one
    pack_summary summarize(const manifest& manifest, const route_set* routes = nullptr);

    // One pack directory a scan found: a directory under a root that has a manifest.yaml
    struct pack_listing
    {
        std::filesystem::path directory;
        std::optional<pack_summary> summary; // when the manifest parsed
        std::optional<avis::error> problem; // why the pack can't be used, or empty

        bool usable() const noexcept
        {
            return summary.has_value() && !problem.has_value();
        }
    };

    struct pack_scan
    {
        std::vector<pack_listing> packs; // roots in the given order, each root's packs by directory name
        std::vector<avis::error> root_errors; // roots that don't exist or can't be listed (pack_not_found, io)
    };

    // Lists every pack directly under each root, opening it as world_asset_pack::open does and reading its routes.yaml
    // for the summary's routes and spawns (actors.bin isn't read). A pack that fails to open or whose routes don't
    // parse is listed with the reason, and with its summary when the manifest parsed (a newer major version has none);
    // one whose world_id an earlier root or directory already serves is listed with an already_exists problem.
    pack_scan scan_roots(std::span<const std::filesystem::path> roots);
} // namespace avis::world_asset

#endif
