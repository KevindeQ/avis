#ifndef AVIS_WORLD_ASSET_ERROR_H
#define AVIS_WORLD_ASSET_ERROR_H

// World asset pack errors in error_domain::world (docs/tasks/16-geo-and-world-assets.md, conventions). Errors of the
// layers below pass through unchanged: error_domain::io, parse and scene.

#include "avis/error.h"

#include <cstdint>
#include <format>
#include <source_location>
#include <string>
#include <string_view>

namespace avis::world_asset
{
    enum class world_asset_error_kind : std::int32_t
    {
        ok = 0,
        pack_not_found, // no pack at the path
        unsupported_format_version, // a major version the reader doesn't know (04a §6.4)
        manifest_invalid,
        index_invalid,
        tile_missing, // the index names a tile whose file isn't there
        hash_mismatch, // a file's xxh3 differs from the one recorded for it
        tile_invalid,
        face_attributes_invalid, // AVIS_face_attributes: a count, an accessor or a class id that doesn't fit
        actors_invalid, // actors.bin: a layout, a range, a class or a sample that doesn't fit (04a appendix D)
        routes_invalid // routes.yaml: a missing or mistyped key, a value out of range, a name that doesn't resolve
    };

    std::string_view to_string(world_asset_error_kind kind) noexcept;

    avis::error make_error(
        world_asset_error_kind kind,
        std::string message,
        std::source_location location = std::source_location::current());

    // True when error is in error_domain::world with the given kind
    bool is_error(const avis::error& error, world_asset_error_kind kind) noexcept;
} // namespace avis::world_asset

// Formats a world_asset_error_kind by name, for example "tile_missing"
template<>
struct std::formatter<avis::world_asset::world_asset_error_kind> : std::formatter<std::string_view>
{
    template<typename FormatContext>
    auto format(const avis::world_asset::world_asset_error_kind kind, FormatContext& context) const
    {
        return std::formatter<std::string_view>::format(avis::world_asset::to_string(kind), context);
    }
};

#endif
