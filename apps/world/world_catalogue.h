#ifndef AVIS_WORLD_WORLD_CATALOGUE_H
#define AVIS_WORLD_WORLD_CATALOGUE_H

// The worlds describe offers (docs/design/02-communication.md §5.2, 05 §12): the usable packs of worlds.roots, from
// world_asset::scan_roots (task 16.5). Built once at startup; a pack added later needs a restart.

#include "avis/network/protocol/world/discovery.h"
#include "avis/world_asset/world_asset_pack.h"

#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace avis::world
{
    // describe's world_entry for one pack summary: the manifest hash as 16 lowercase hex digits (as a world setup pins
    // it, 04 §2.3), the anchor cells and WGS84 box as the extent
    network::protocol::world::world_entry catalogue_entry(const world_asset::pack_summary& summary);

    // The usable packs of a scan, in its order (roots in order, each root's packs by directory name)
    std::vector<network::protocol::world::world_entry> catalogue_of(const world_asset::pack_scan& scan);

    // Where a load finds a world of the catalogue (05 §4): its pack's directory. A load opens the pack again, so it
    // checks the setup's pinned manifest hash against the pack on disk as it is then.
    struct world_location
    {
        std::string world_id;
        std::filesystem::path directory;
    };

    // The usable packs' directories, in the scan's order. A world id found in two roots is served from the first.
    std::vector<world_location> locations_of(const world_asset::pack_scan& scan);

    struct scanned_worlds
    {
        std::vector<network::protocol::world::world_entry> catalogue; // what describe offers
        std::vector<world_location> locations; // what a load opens
    };

    // Scans `roots` and builds the catalogue, logging on the "world" logger every root that can't be listed and every
    // pack that can't be used, with the reason
    scanned_worlds scan_catalogue(std::span<const std::filesystem::path> roots);
} // namespace avis::world

#endif
