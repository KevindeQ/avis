#include "avis/world_asset/error.h"

#include <utility>

namespace avis::world_asset
{
    std::string_view to_string(const world_asset_error_kind kind) noexcept
    {
        switch (kind)
        {
        case world_asset_error_kind::ok:
            return "ok";
        case world_asset_error_kind::pack_not_found:
            return "pack_not_found";
        case world_asset_error_kind::unsupported_format_version:
            return "unsupported_format_version";
        case world_asset_error_kind::manifest_invalid:
            return "manifest_invalid";
        case world_asset_error_kind::index_invalid:
            return "index_invalid";
        case world_asset_error_kind::tile_missing:
            return "tile_missing";
        case world_asset_error_kind::hash_mismatch:
            return "hash_mismatch";
        case world_asset_error_kind::tile_invalid:
            return "tile_invalid";
        case world_asset_error_kind::face_attributes_invalid:
            return "face_attributes_invalid";
        case world_asset_error_kind::actors_invalid:
            return "actors_invalid";
        case world_asset_error_kind::routes_invalid:
            return "routes_invalid";
        }
        return "unknown";
    }

    avis::error make_error(const world_asset_error_kind kind, std::string message, const std::source_location location)
    {
        return avis::error{
            .domain = error_domain::world,
            .code = static_cast<std::int32_t>(kind),
            .message = std::move(message),
            .location = location,
        };
    }

    bool is_error(const avis::error& error, const world_asset_error_kind kind) noexcept
    {
        return error.domain == error_domain::world && error.code == static_cast<std::int32_t>(kind);
    }
} // namespace avis::world_asset
