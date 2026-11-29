#ifndef AVIS_WORLD_REQUESTS_TILE_HANDLES_H
#define AVIS_WORLD_REQUESTS_TILE_HANDLES_H

// The tiles of a region, as handles a host fetches payloads by (docs/design/02a-world-host-protocol.md §7.1): shared by
// world_geometry and the ground corridor. Pure, from the run's pack and frame.

#include "world/run_loader.h"

#include "avis/network/key_expressions.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/network/protocol/world_host/world_services.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world
{
    struct tile_handle_list
    {
        std::vector<network::protocol::world_host::tile_handle> tiles; // sorted by tile id
        std::vector<network::protocol::tile_anchor> anchors; // of tiles' anchor cells, sorted
        std::optional<network::protocol::diagnostic> problem; // why the region or the LOD is invalid
    };

    // The pack's tiles at `lod` whose run-frame bounds meet the region horizontally, without those whose key the host
    // already has. An lod of 0 is the tile level; otherwise it's one of the pack's, 17 to 20.
    tile_handle_list tile_handles(
        const loaded_run& run,
        const network::protocol::world_host::region& region,
        std::uint8_t lod,
        network::keys::tile_filter filter,
        std::string_view world_id,
        std::span<const std::string> known_keys);
} // namespace avis::world

#endif
