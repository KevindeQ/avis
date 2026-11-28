#ifndef AVIS_WORLD_WORLD_CATALOGUE_H
#define AVIS_WORLD_WORLD_CATALOGUE_H

// The worlds describe offers (docs/design/02-communication.md §5.2, 05 §12): the usable packs of worlds.roots, from
// world_asset::scan_roots (task 16.5). Built once at startup; a pack added later needs a restart.

#include "avis/network/protocol/world/discovery.h"
#include "avis/world_asset/world_asset_pack.h"

#include <filesystem>
#include <span>
#include <vector>

namespace avis::world
{
    // describe's world_entry for one pack summary: the manifest hash as 16 lowercase hex digits (as a world setup pins
    // it, 04 §2.3), the anchor cells and WGS84 box as the extent
    network::protocol::world::world_entry catalogue_entry(const world_asset::pack_summary& summary);

    // The usable packs of a scan, in its order (roots in order, each root's packs by directory name)
    std::vector<network::protocol::world::world_entry> catalogue_of(const world_asset::pack_scan& scan);

    // Scans `roots` and builds the catalogue, logging on the "world" logger every root that can't be listed and every
    // pack that can't be used, with the reason
    std::vector<network::protocol::world::world_entry> scan_catalogue(std::span<const std::filesystem::path> roots);
} // namespace avis::world

#endif
