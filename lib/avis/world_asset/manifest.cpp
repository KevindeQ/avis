#include "avis/world_asset/manifest.h"

#include "avis/world_asset/error.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <utility>
#include <xxhash.h>

namespace avis::world_asset
{
    namespace
    {
        constexpr std::array<std::pair<std::string_view, pack_capability>, 5> capability_names{ {
            { "recorded_actors", pack_capability::recorded_actors },
            { "stationary_actors", pack_capability::stationary_actors },
            { "semantics", pack_capability::semantics },
            { "textures", pack_capability::textures },
            { "reflectivity", pack_capability::reflectivity },
        } };

        // Thrown inside the parser and turned into the result at its boundary, so each check stays one line
        struct parse_failure
        {
            avis::error error;
        };

        bool valid_world_id(const std::string_view id) noexcept
        {
            if (id.empty() || id == "." || id == "..")
            {
                return false;
            }
            return std::ranges::all_of(
                id,
                [](const char c)
                {
                    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
                           c == '-' || c == '.';
                });
        }

        class manifest_parser
        {
        public:
            explicit manifest_parser(const std::string_view source) : source_{ source } {}

            [[noreturn]] void fail(
                const YAML::Node& node,
                const std::string_view path,
                const std::string_view message,
                const world_asset_error_kind kind = world_asset_error_kind::manifest_invalid) const
            {
                fail_at(node.Mark(), path, message, kind);
            }

            [[noreturn]] void fail_at(
                const YAML::Mark& mark,
                const std::string_view path,
                const std::string_view message,
                const world_asset_error_kind kind = world_asset_error_kind::manifest_invalid) const
            {
                // yaml-cpp counts from 0 and uses -1 when it has no position
                const int line = mark.line >= 0 ? mark.line + 1 : 0;
                const int column = mark.column >= 0 ? mark.column + 1 : 0;
                throw parse_failure{ make_error(
                    kind,
                    path.empty() ? std::format("{}:{}:{}: {}", source_, line, column, message) :
                                   std::format("{}:{}:{}: {}: {}", source_, line, column, path, message)) };
            }

            YAML::Node member(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
            {
                YAML::Node node = parent[std::string{ key }];
                if (!node.IsDefined() || node.IsNull())
                {
                    fail(parent, path, "is missing");
                }
                return node;
            }

            YAML::Node map(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
            {
                YAML::Node node = member(parent, key, path);
                if (!node.IsMap())
                {
                    fail(node, path, "isn't a mapping");
                }
                return node;
            }

            YAML::Node sequence(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
            {
                YAML::Node node = member(parent, key, path);
                if (!node.IsSequence())
                {
                    fail(node, path, "isn't a list");
                }
                return node;
            }

            std::string text(const YAML::Node& node, const std::string_view path) const
            {
                if (!node.IsScalar())
                {
                    fail(node, path, "isn't a string");
                }
                return node.Scalar();
            }

            std::string text(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
            {
                return text(member(parent, key, path), path);
            }

            std::int64_t integer(
                const YAML::Node& node,
                const std::string_view path,
                const std::int64_t minimum = std::numeric_limits<std::int64_t>::min(),
                const std::int64_t maximum = std::numeric_limits<std::int64_t>::max()) const
            {
                std::int64_t value = 0;
                if (!node.IsScalar() || !YAML::convert<std::int64_t>::decode(node, value))
                {
                    fail(node, path, "isn't an integer");
                }
                if (value < minimum || value > maximum)
                {
                    fail(node, path, std::format("{} isn't in {} … {}", value, minimum, maximum));
                }
                return value;
            }

            std::int64_t integer(
                const YAML::Node& parent,
                const std::string_view key,
                const std::string_view path,
                const std::int64_t minimum = std::numeric_limits<std::int64_t>::min(),
                const std::int64_t maximum = std::numeric_limits<std::int64_t>::max()) const
            {
                return integer(member(parent, key, path), path, minimum, maximum);
            }

            double number(
                const YAML::Node& parent,
                const std::string_view key,
                const std::string_view path,
                const double minimum = -std::numeric_limits<double>::infinity(),
                const double maximum = std::numeric_limits<double>::infinity()) const
            {
                const YAML::Node node = member(parent, key, path);
                double value = 0.0;
                if (!node.IsScalar() || !YAML::convert<double>::decode(node, value) || !std::isfinite(value))
                {
                    fail(node, path, "isn't a finite number");
                }
                if (value < minimum || value > maximum)
                {
                    fail(node, path, std::format("{} isn't in {} … {}", value, minimum, maximum));
                }
                return value;
            }

            bool boolean(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
            {
                const YAML::Node node = member(parent, key, path);
                bool value = false;
                if (!node.IsScalar() || !YAML::convert<bool>::decode(node, value))
                {
                    fail(node, path, "isn't true or false");
                }
                return value;
            }

            std::uint64_t hash(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
            {
                const YAML::Node node = member(parent, key, path);
                const std::string value = text(node, path);
                std::uint64_t hash = 0;
                if (value.size() != 16)
                {
                    fail(node, path, "isn't 16 lowercase hexadecimal digits");
                }
                for (const char c : value)
                {
                    std::uint64_t digit = 0;
                    if (c >= '0' && c <= '9')
                    {
                        digit = static_cast<std::uint64_t>(c - '0');
                    }
                    else if (c >= 'a' && c <= 'f')
                    {
                        digit = static_cast<std::uint64_t>(c - 'a' + 10);
                    }
                    else
                    {
                        fail(node, path, "isn't 16 lowercase hexadecimal digits");
                    }
                    hash = (hash << 4) | digit;
                }
                return hash;
            }

            geo::cell_id cell(const YAML::Node& node, const std::string_view path, const std::uint8_t level) const
            {
                const result<geo::cell_id> cell = geo::cell_id::from_string(text(node, path));
                if (!cell)
                {
                    fail(node, path, std::format("isn't a cell id (z/x/y): {}", cell.error().message));
                }
                if (cell->level() != level)
                {
                    fail(
                        node,
                        path,
                        std::format("'{}' is at level {}, not {}", cell->to_string(), cell->level(), level));
                }
                return *cell;
            }

            world_asset::format_version format_version(const YAML::Node& root) const
            {
                const YAML::Node node = map(root, "format_version", "format_version");
                world_asset::format_version version{
                    .major = static_cast<std::uint16_t>(integer(node, "major", "format_version.major", 0, 65'535)),
                    .minor = static_cast<std::uint16_t>(integer(node, "minor", "format_version.minor", 0, 65'535)),
                };
                if (version.major != pack_format_version.major)
                {
                    fail(
                        node,
                        "format_version",
                        std::format(
                            "the pack has format version {}.{}; this build reads major version {}",
                            version.major,
                            version.minor,
                            pack_format_version.major),
                        world_asset_error_kind::unsupported_format_version);
                }
                return version;
            }

            geo::datum datum(const YAML::Node& root) const
            {
                const YAML::Node node = map(root, "datum", "datum");
                const YAML::Node realisation = member(node, "realisation", "datum.realisation");
                if (text(realisation, "datum.realisation") != "itrf2020")
                {
                    fail(realisation, "datum.realisation", "isn't itrf2020");
                }
                return geo::datum{
                    .realisation = geo::realisation::itrf2020,
                    .epoch = number(node, "epoch", "datum.epoch"),
                };
            }

            std::vector<drive> drives(const YAML::Node& root) const
            {
                const YAML::Node list = sequence(root, "drives", "drives");
                if (list.size() == 0)
                {
                    fail(list, "drives", "is empty");
                }
                std::vector<drive> drives;
                for (std::size_t i = 0; i < list.size(); ++i)
                {
                    const YAML::Node node = list[i];
                    const std::string path = std::format("drives[{}]", i);
                    if (!node.IsMap())
                    {
                        fail(node, path, "isn't a mapping");
                    }
                    drive drive;
                    drive.id = text(node, "id", path + ".id");
                    drive.recording_id = text(node, "recording_id", path + ".recording_id");
                    if (drive.id.empty() || drive.recording_id.empty())
                    {
                        fail(node, path, "has an empty id or recording_id");
                    }
                    const YAML::Node window = map(node, "time_window", path + ".time_window");
                    drive.window.start_ns = integer(window, "start_ns", path + ".time_window.start_ns");
                    drive.window.end_ns = integer(window, "end_ns", path + ".time_window.end_ns");
                    if (drive.window.end_ns < drive.window.start_ns)
                    {
                        fail(window, path + ".time_window", "ends before it starts");
                    }
                    drive.epoch = number(node, "epoch", path + ".epoch");
                    const YAML::Node sun = map(node, "sun", path + ".sun");
                    drive.sun.azimuth_deg = number(sun, "azimuth_deg", path + ".sun.azimuth_deg", 0.0, 360.0);
                    drive.sun.elevation_deg = number(sun, "elevation_deg", path + ".sun.elevation_deg", -90.0, 90.0);
                    if (node["main"].IsDefined())
                    {
                        drive.main = boolean(node, "main", path + ".main");
                    }
                    if (std::ranges::any_of(drives, [&](const auto& other) { return other.id == drive.id; }))
                    {
                        fail(node, path + ".id", std::format("'{}' is listed twice", drive.id));
                    }
                    drives.push_back(std::move(drive));
                }
                if (std::ranges::count_if(drives, &drive::main) != 1)
                {
                    fail(list, "drives", "doesn't have exactly one drive with main: true");
                }
                return drives;
            }

            std::vector<cell_version_pin> cell_versions(const YAML::Node& root) const
            {
                const YAML::Node node = map(root, "cell_versions", "cell_versions");
                if (node.size() == 0)
                {
                    fail(node, "cell_versions", "is empty");
                }
                std::vector<cell_version_pin> pins;
                for (const auto& entry : node)
                {
                    const geo::cell_id anchor = cell(entry.first, "cell_versions", geo::anchor_level);
                    const std::string path = std::format("cell_versions.{}", anchor.to_string());
                    const auto version = static_cast<std::uint32_t>(
                        integer(entry.second, path, 0, std::numeric_limits<std::uint32_t>::max()));
                    if (std::ranges::any_of(pins, [&](const auto& pin) { return pin.anchor == anchor; }))
                    {
                        fail(entry.first, path, "is listed twice");
                    }
                    pins.push_back({ anchor, version });
                }
                std::ranges::sort(pins, {}, &cell_version_pin::anchor);
                return pins;
            }

            void capabilities(const YAML::Node& root, manifest& manifest) const
            {
                const YAML::Node list = sequence(root, "capabilities", "capabilities");
                for (std::size_t i = 0; i < list.size(); ++i)
                {
                    const std::string name = text(list[i], std::format("capabilities[{}]", i));
                    const auto known =
                        std::ranges::find(capability_names, name, &decltype(capability_names)::value_type::first);
                    if (known != capability_names.end())
                    {
                        manifest.capabilities.push_back(known->second);
                    }
                    else
                    {
                        manifest.unknown_capabilities.push_back(name);
                    }
                }
                std::ranges::sort(manifest.capabilities);
                manifest.capabilities.erase(
                    std::ranges::unique(manifest.capabilities).begin(), manifest.capabilities.end());
                std::ranges::sort(manifest.unknown_capabilities);
                manifest.unknown_capabilities.erase(
                    std::ranges::unique(manifest.unknown_capabilities).begin(), manifest.unknown_capabilities.end());
            }

            void flatten(const YAML::Node& node, const std::string& key, std::vector<setting>& settings) const
            {
                if (node.IsMap())
                {
                    for (const auto& entry : node)
                    {
                        const std::string name = text(entry.first, key);
                        flatten(entry.second, key.empty() ? name : key + "." + name, settings);
                    }
                }
                else if (node.IsSequence())
                {
                    for (std::size_t i = 0; i < node.size(); ++i)
                    {
                        flatten(node[i], std::format("{}.{}", key, i), settings);
                    }
                }
                else
                {
                    settings.push_back({ key, node.IsNull() ? std::string{ "null" } : node.Scalar() });
                }
            }

            std::vector<setting> reconstruction(const YAML::Node& root) const
            {
                const YAML::Node node = root["reconstruction"];
                if (!node.IsDefined() || node.IsNull())
                {
                    return {};
                }
                if (!node.IsMap())
                {
                    fail(node, "reconstruction", "isn't a mapping");
                }
                std::vector<setting> settings;
                flatten(node, "", settings);
                std::ranges::sort(settings, {}, &setting::key);
                return settings;
            }

            std::vector<world_asset::tile_quality>
                tile_quality(const YAML::Node& root, const std::vector<cell_version_pin>& pins) const
            {
                const YAML::Node list = root["tile_quality"];
                if (!list.IsDefined() || list.IsNull())
                {
                    return {};
                }
                if (!list.IsSequence())
                {
                    fail(list, "tile_quality", "isn't a list");
                }
                std::vector<world_asset::tile_quality> qualities;
                for (std::size_t i = 0; i < list.size(); ++i)
                {
                    const YAML::Node node = list[i];
                    const std::string path = std::format("tile_quality[{}]", i);
                    if (!node.IsMap())
                    {
                        fail(node, path, "isn't a mapping");
                    }
                    world_asset::tile_quality quality{
                        .tile = cell(member(node, "tile", path + ".tile"), path + ".tile", geo::leaf_level),
                        .coverage = number(node, "coverage", path + ".coverage", 0.0, 1.0),
                        .pose_quality = number(node, "pose_quality", path + ".pose_quality", 0.0, 1.0),
                        .absolute_accuracy_m = number(node, "absolute_accuracy_m", path + ".absolute_accuracy_m", 0.0),
                    };
                    const geo::cell_id anchor = quality.tile.ancestor(geo::anchor_level);
                    if (std::ranges::none_of(pins, [&](const auto& pin) { return pin.anchor == anchor; }))
                    {
                        fail(
                            node,
                            path + ".tile",
                            std::format("its anchor cell {} isn't in cell_versions", anchor.to_string()));
                    }
                    if (std::ranges::any_of(qualities, [&](const auto& other) { return other.tile == quality.tile; }))
                    {
                        fail(node, path + ".tile", std::format("'{}' is listed twice", quality.tile.to_string()));
                    }
                    qualities.push_back(quality);
                }
                std::ranges::sort(qualities, {}, &world_asset::tile_quality::tile);
                return qualities;
            }

            manifest parse(const std::string& text) const
            {
                YAML::Node root;
                try
                {
                    root = YAML::Load(text);
                }
                catch (const YAML::ParserException& exception)
                {
                    fail_at(exception.mark, "", std::format("isn't valid YAML: {}", exception.msg));
                }
                if (!root.IsMap())
                {
                    fail(root, "", "isn't a mapping");
                }

                manifest manifest;
                manifest.format_version = format_version(root);
                manifest.world_id = this->text(root, "world_id", "world_id");
                if (!valid_world_id(manifest.world_id))
                {
                    fail(root["world_id"], "world_id", "has characters other than letters, digits, '_', '-' and '.'");
                }
                manifest.name = this->text(root, "name", "name");
                manifest.licence = this->text(root, "licence", "licence");
                manifest.datum = datum(root);
                manifest.drives = drives(root);
                manifest.cell_versions = cell_versions(root);
                capabilities(root, manifest);
                manifest.class_table_version = static_cast<std::uint32_t>(integer(
                    root, "class_table_version", "class_table_version", 1, std::numeric_limits<std::uint32_t>::max()));
                manifest.reconstruction = reconstruction(root);
                manifest.tile_quality = tile_quality(root, manifest.cell_versions);

                const YAML::Node tool = map(root, "tool", "tool");
                manifest.tool.version = this->text(tool, "version", "tool.version");
                manifest.tool.configuration_hash = hash(tool, "configuration_hash", "tool.configuration_hash");
                manifest.tool.lock_hash = hash(tool, "lock_hash", "tool.lock_hash");
                return manifest;
            }

        private:
            std::string_view source_;
        };
    } // namespace

    std::string_view to_string(const pack_capability capability) noexcept
    {
        for (const auto& [name, value] : capability_names)
        {
            if (value == capability)
            {
                return name;
            }
        }
        return "unknown";
    }

    bool manifest::has(const pack_capability capability) const noexcept
    {
        return std::ranges::binary_search(capabilities, capability);
    }

    const drive& manifest::main_drive() const noexcept
    {
        const auto main = std::ranges::find_if(drives, &drive::main);
        return main != drives.end() ? *main : drives.front();
    }

    std::optional<std::uint32_t> manifest::pinned_version(const geo::cell_id anchor) const noexcept
    {
        const auto pin = std::ranges::lower_bound(cell_versions, anchor, {}, &cell_version_pin::anchor);
        if (pin == cell_versions.end() || pin->anchor != anchor)
        {
            return std::nullopt;
        }
        return pin->version;
    }

    const world_asset::tile_quality* manifest::quality_of(const geo::cell_id tile) const noexcept
    {
        const auto quality = std::ranges::lower_bound(tile_quality, tile, {}, &world_asset::tile_quality::tile);
        return quality != tile_quality.end() && quality->tile == tile ? &*quality : nullptr;
    }

    std::uint64_t manifest_hash(const std::span<const std::byte> bytes) noexcept
    {
        return XXH3_64bits(bytes.data(), bytes.size());
    }

    result<manifest> parse_manifest(const std::span<const std::byte> bytes, const std::string_view source)
    {
        return parse_manifest(std::string_view{ reinterpret_cast<const char*>(bytes.data()), bytes.size() }, source);
    }

    result<manifest> parse_manifest(const std::string_view text, const std::string_view source)
    {
        try
        {
            manifest manifest = manifest_parser{ source }.parse(std::string{ text });
            manifest.manifest_hash = XXH3_64bits(text.data(), text.size());
            return manifest;
        }
        catch (const parse_failure& failure)
        {
            return std::unexpected(failure.error);
        }
        catch (const YAML::Exception& exception)
        {
            return std::unexpected(make_error(
                world_asset_error_kind::manifest_invalid,
                std::format("{}: isn't a valid manifest: {}", source, exception.what())));
        }
    }
} // namespace avis::world_asset
