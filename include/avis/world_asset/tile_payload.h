#ifndef AVIS_WORLD_ASSET_TILE_PAYLOAD_H
#define AVIS_WORLD_ASSET_TILE_PAYLOAD_H

// Tile payloads for hosts (docs/design/04a-mesh-world.md §6.3, 02a §7.2): derived from a stored tile, never stored.
// z up in the tile's anchor frame, positions relative to the tile origin, indices, the per-face class, material and
// filled flag, and per-vertex normals; filtered by class. The derivation is pure and single-threaded, so a payload is
// content-addressed by the stored tile's hash, the filter and the LOD (the loaded tile's), and every run, on any
// thread count, gets the same bytes.

#include "avis/error.h"
#include "avis/geo/cell_id.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/world_asset/class_table.h"
#include "avis/world_asset/tile_mesh.h"

#include <Eigen/Dense>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world_asset
{
    using tile_filter = network::keys::tile_filter;

    // The slope of a face in degrees, 0 for a face looking straight up and 180 for one looking straight down (the
    // angle between its normal, by its winding, and the frame's z axis); 90 for a degenerate face. In f64.
    double face_slope_deg(const Eigen::Vector3f& a, const Eigen::Vector3f& b, const Eigen::Vector3f& c) noexcept;

    // Whether a face of a class and slope passes a filter (04a §5):
    // - ground: a ground class, or `unknown` (whose faces take ground or obstacle from geometry), at most the slope
    //   limit steep;
    // - drivable: a drivable class at most the slope limit steep;
    // - obstacle: every face that isn't ground;
    // - all: every face.
    bool passes(tile_filter filter, class_id face_class, double slope_deg, const class_table& table) noexcept;

    // The payload of a tile for a filter: the faces that pass, in the tile's order, and the vertices they use, in the
    // tile's order (unused vertices are dropped and the indices renumbered). normals is always set, since a stored
    // tile always has them.
    network::protocol::world_host::tile_payload
        make_tile_payload(const tile_mesh& mesh, tile_filter filter, const class_table& table = avis_class_table());

    // The payload's bytes as the tile queryable sends them (the message body, without the frame header)
    result<std::vector<std::byte>>
        derive_tile_payload(const tile_mesh& mesh, tile_filter filter, const class_table& table = avis_class_table());

    // The payload's session-independent key, avis/world/{world_id}/tile/{tile_id}/{lod}/{hash}/{filter} (02a §7.2,
    // network::keys::world_tile), hash being the stored tile's
    result<std::string> tile_payload_key(
        std::string_view world_id, geo::cell_id tile, std::uint8_t lod, std::uint64_t hash, tile_filter filter);

    // The key of a loaded tile's payload
    result<std::string> tile_payload_key(std::string_view world_id, const tile_mesh& mesh, tile_filter filter);
} // namespace avis::world_asset

#endif
