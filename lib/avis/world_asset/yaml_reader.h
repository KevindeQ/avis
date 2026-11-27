#ifndef AVIS_LIB_WORLD_ASSET_YAML_READER_H
#define AVIS_LIB_WORLD_ASSET_YAML_READER_H

// Private to avis::world_asset: the checked reads of a pack's YAML files (manifest.yaml, routes.yaml), the shared
// avis::detail::yaml_reader (lib/avis/detail/yaml_reader.h) with world_asset_error_kind and the pack's format version.

#include "avis/detail/yaml_reader.h"
#include "avis/world_asset/error.h"
#include "avis/world_asset/manifest.h"

#include <yaml-cpp/yaml.h>

#include <cstdint>
#include <format>
#include <string_view>

namespace avis::world_asset::detail
{
    using avis::detail::yaml_failure;

    class yaml_reader : public avis::detail::yaml_reader<world_asset_error_kind>
    {
    public:
        using avis::detail::yaml_reader<world_asset_error_kind>::yaml_reader;

        // format_version { major, minor }, refused as unsupported_format_version unless its major is supported's
        world_asset::format_version format_version(
            const YAML::Node& root, const world_asset::format_version supported, const std::string_view what) const
        {
            const YAML::Node node = map(root, "format_version", "format_version");
            const world_asset::format_version version{
                .major = static_cast<std::uint16_t>(integer(node, "major", "format_version.major", 0, 65'535)),
                .minor = static_cast<std::uint16_t>(integer(node, "minor", "format_version.minor", 0, 65'535)),
            };
            if (version.major != supported.major)
            {
                fail(
                    node,
                    "format_version",
                    std::format(
                        "the {} has format version {}.{}; this build reads major version {}",
                        what,
                        version.major,
                        version.minor,
                        supported.major),
                    world_asset_error_kind::unsupported_format_version);
            }
            return version;
        }
    };
} // namespace avis::world_asset::detail

#endif
