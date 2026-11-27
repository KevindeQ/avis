#include "avis/world_asset/world_asset_pack.h"

#include "avis/world_asset/class_table.h"
#include "avis/world_asset/error.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <limits>
#include <system_error>
#include <utility>

namespace avis::world_asset
{
    namespace
    {
        bool is_file(const std::filesystem::path& path) noexcept
        {
            std::error_code error;
            return std::filesystem::is_regular_file(path, error);
        }

        // Reads and checks the manifest of the pack in directory
        result<manifest> read_manifest(const std::filesystem::path& directory)
        {
            const std::filesystem::path path = directory / "manifest.yaml";
            if (!is_file(path))
            {
                return std::unexpected(make_error(
                    world_asset_error_kind::pack_not_found,
                    std::format("no world asset pack at '{}': it has no manifest.yaml", directory.string())));
            }
            result<io::mapped_file> file = io::mapped_file::open(path);
            if (!file)
            {
                return std::unexpected(std::move(file.error()));
            }
            result<manifest> manifest = parse_manifest(file->bytes(), path.string());
            if (!manifest)
            {
                return manifest;
            }
            if (manifest->world_id != directory.filename().string())
            {
                return std::unexpected(make_error(
                    world_asset_error_kind::manifest_invalid,
                    std::format(
                        "{}: world_id '{}' isn't the pack's directory name '{}'",
                        path.string(),
                        manifest->world_id,
                        directory.filename().string())));
            }
            const std::uint32_t built_in = avis_class_table().version();
            if (manifest->class_table_version > built_in)
            {
                return std::unexpected(make_error(
                    world_asset_error_kind::unsupported_format_version,
                    std::format(
                        "{}: the pack uses class table version {}; this build has version {}",
                        path.string(),
                        manifest->class_table_version,
                        built_in)));
            }
            return manifest;
        }

        result<tile_index> read_index(const std::filesystem::path& directory, const manifest& manifest)
        {
            const std::filesystem::path path = directory / "index.bin";
            if (!is_file(path))
            {
                return std::unexpected(make_error(
                    world_asset_error_kind::index_invalid,
                    std::format("the pack at '{}' has no index.bin", directory.string())));
            }
            return tile_index::open(path, manifest);
        }

        // routes.yaml of the pack in directory; no routes when there's no file
        result<route_set> read_routes_of(const std::filesystem::path& directory)
        {
            const std::filesystem::path path = directory / "routes.yaml";
            if (!is_file(path))
            {
                return route_set{};
            }
            result<io::mapped_file> file = io::mapped_file::open(path);
            if (!file)
            {
                return std::unexpected(std::move(file.error()));
            }
            return parse_routes(file->bytes(), path.string());
        }

        std::string file_name_of(const geo::cell_id cell)
        {
            return std::format("{}_{}_{}", cell.level(), cell.x(), cell.y());
        }
    } // namespace

    result<world_asset_pack> world_asset_pack::open(const std::filesystem::path& path)
    {
        // "packs/world/" names the same pack as "packs/world"
        std::filesystem::path directory = path.lexically_normal();
        if (!directory.has_filename())
        {
            directory = directory.parent_path();
        }
        std::error_code error;
        if (!std::filesystem::is_directory(directory, error))
        {
            return std::unexpected(make_error(
                world_asset_error_kind::pack_not_found,
                std::format("no world asset pack at '{}': it isn't a directory", directory.string())));
        }
        result<world_asset::manifest> manifest = read_manifest(directory);
        if (!manifest)
        {
            return std::unexpected(std::move(manifest.error()));
        }
        result<tile_index> index = read_index(directory, *manifest);
        if (!index)
        {
            return std::unexpected(std::move(index.error()));
        }
        world_asset_pack pack;
        pack.directory_ = directory;
        pack.manifest_ = std::move(*manifest);
        pack.index_ = std::move(*index);
        return pack;
    }

    std::filesystem::path world_asset_pack::tile_path(const tile_entry& entry) const
    {
        return directory_ / "tiles" / file_name_of(entry.anchor) /
               std::format("{}.{}.{:016x}.glb", file_name_of(entry.tile), entry.lod, entry.gltf_hash);
    }

    std::filesystem::path world_asset_pack::texture_path(const std::uint64_t hash) const
    {
        return directory_ / "textures" / std::format("{:016x}.ktx2", hash);
    }

    std::filesystem::path world_asset_pack::actors_path() const
    {
        return directory_ / "actors.bin";
    }

    std::filesystem::path world_asset_pack::routes_path() const
    {
        return directory_ / "routes.yaml";
    }

    result<actor_set> world_asset_pack::read_actors() const
    {
        const std::filesystem::path path = actors_path();
        if (!is_file(path))
        {
            if (manifest_.has(pack_capability::recorded_actors) || manifest_.has(pack_capability::stationary_actors))
            {
                return std::unexpected(make_error(
                    world_asset_error_kind::actors_invalid,
                    std::format(
                        "the pack at '{}' lists actors in its capabilities but has no actors.bin",
                        directory_.string())));
            }
            return actor_set{};
        }
        return world_asset::read_actors(path, manifest_);
    }

    result<route_set> world_asset_pack::read_routes() const
    {
        return read_routes_of(directory_);
    }

    pack_summary summarize(const manifest& manifest, const route_set* const routes)
    {
        pack_summary summary{
            .world_id = manifest.world_id,
            .name = manifest.name,
            .manifest_hash = manifest.manifest_hash,
            .format_version = manifest.format_version,
            .capabilities = manifest.capabilities,
            .main_drive = manifest.main_drive().id,
            .recorded_time = manifest.main_drive().window,
        };
        bool first = true;
        for (const cell_version_pin& pin : manifest.cell_versions)
        {
            summary.anchors.push_back(pin.anchor);
            // Mercator y grows southwards: the cell's north-west corner and its south-east one
            const geo::geodetic north_west =
                geo::grid_corner_geodetic(pin.anchor.level(), pin.anchor.x(), pin.anchor.y());
            const geo::geodetic south_east =
                geo::grid_corner_geodetic(pin.anchor.level(), pin.anchor.x() + 1.0, pin.anchor.y() + 1.0);
            if (first)
            {
                summary.wgs84_min = { south_east.latitude_deg, north_west.longitude_deg, 0.0 };
                summary.wgs84_max = { north_west.latitude_deg, south_east.longitude_deg, 0.0 };
                first = false;
            }
            summary.wgs84_min.latitude_deg = std::min(summary.wgs84_min.latitude_deg, south_east.latitude_deg);
            summary.wgs84_min.longitude_deg = std::min(summary.wgs84_min.longitude_deg, north_west.longitude_deg);
            summary.wgs84_max.latitude_deg = std::max(summary.wgs84_max.latitude_deg, north_west.latitude_deg);
            summary.wgs84_max.longitude_deg = std::max(summary.wgs84_max.longitude_deg, south_east.longitude_deg);
        }
        if (routes != nullptr)
        {
            for (const route& route : routes->routes)
            {
                summary.routes.push_back(route.name);
            }
            for (const spawn& spawn : routes->spawns)
            {
                summary.spawns.push_back(spawn.name);
            }
        }
        return summary;
    }

    pack_scan scan_roots(const std::span<const std::filesystem::path> roots)
    {
        pack_scan scan;
        for (const std::filesystem::path& root : roots)
        {
            std::error_code error;
            if (!std::filesystem::is_directory(root, error))
            {
                scan.root_errors.push_back(make_error(
                    world_asset_error_kind::pack_not_found,
                    std::format("the world asset root '{}' isn't a directory", root.string())));
                continue;
            }
            std::vector<std::filesystem::path> directories;
            for (std::filesystem::directory_iterator it{ root, error }, end; !error && it != end; it.increment(error))
            {
                std::error_code entry_error;
                if (it->is_directory(entry_error) && is_file(it->path() / "manifest.yaml"))
                {
                    directories.push_back(it->path());
                }
            }
            if (error)
            {
                scan.root_errors.push_back(make_error(
                    world_asset_error_kind::pack_not_found,
                    std::format("the world asset root '{}' can't be listed: {}", root.string(), error.message())));
                continue;
            }
            std::ranges::sort(directories);

            for (std::filesystem::path& directory : directories)
            {
                pack_listing listing{ .directory = std::move(directory) };
                result<manifest> manifest = read_manifest(listing.directory);
                if (!manifest)
                {
                    listing.problem = std::move(manifest.error());
                    scan.packs.push_back(std::move(listing));
                    continue;
                }
                result<route_set> routes = read_routes_of(listing.directory);
                listing.summary = summarize(*manifest, routes ? &*routes : nullptr);
                const auto served = std::ranges::find_if(
                    scan.packs,
                    [&](const pack_listing& other)
                    { return other.usable() && other.summary->world_id == manifest->world_id; });
                if (served != scan.packs.end())
                {
                    listing.problem = avis::make_error(
                        generic_error_kind::already_exists,
                        std::format(
                            "world '{}' is already served from '{}'", manifest->world_id, served->directory.string()));
                }
                else if (result<tile_index> index = read_index(listing.directory, *manifest); !index)
                {
                    listing.problem = std::move(index.error());
                }
                else if (!routes)
                {
                    listing.problem = std::move(routes.error());
                }
                scan.packs.push_back(std::move(listing));
            }
        }
        return scan;
    }

    scene::aabb world_bounds(const world_asset_pack& pack, const geo::run_frame& frame)
    {
        // The f32 just below (above) an f64, so the box never shrinks in the rounding
        const auto down = [](const double value)
        {
            const auto rounded = static_cast<float>(value);
            return static_cast<double>(rounded) > value ?
                       std::nextafter(rounded, -std::numeric_limits<float>::infinity()) :
                       rounded;
        };
        const auto up = [](const double value)
        {
            const auto rounded = static_cast<float>(value);
            return static_cast<double>(rounded) < value ?
                       std::nextafter(rounded, std::numeric_limits<float>::infinity()) :
                       rounded;
        };

        std::vector<std::pair<geo::cell_id, geo::rigid_transform>> transforms; // per anchor, few
        Eigen::Vector3d minimum = Eigen::Vector3d::Constant(std::numeric_limits<double>::infinity());
        Eigen::Vector3d maximum = Eigen::Vector3d::Constant(-std::numeric_limits<double>::infinity());
        const tile_index& index = pack.index();
        for (std::size_t at = 0; at < index.size(); ++at)
        {
            const tile_entry entry = index.at(at);
            auto transform = std::ranges::find(transforms, entry.anchor, &decltype(transforms)::value_type::first);
            if (transform == transforms.end())
            {
                transforms.emplace_back(entry.anchor, geo::anchor_to_run(entry.anchor, frame.anchor));
                transform = std::prev(transforms.end());
            }
            const Eigen::Vector3d low = entry.origin + entry.aabb_min.cast<double>();
            const Eigen::Vector3d high = entry.origin + entry.aabb_max.cast<double>();
            for (int corner = 0; corner < 8; ++corner)
            {
                const Eigen::Vector3d point{ (corner & 1) != 0 ? high.x() : low.x(),
                                             (corner & 2) != 0 ? high.y() : low.y(),
                                             (corner & 4) != 0 ? high.z() : low.z() };
                const Eigen::Vector3d in_run = transform->second.apply(point);
                minimum = minimum.cwiseMin(in_run);
                maximum = maximum.cwiseMax(in_run);
            }
        }

        scene::aabb bounds;
        if (index.size() != 0)
        {
            bounds.minimum = { down(minimum.x()), down(minimum.y()), down(minimum.z()) };
            bounds.maximum = { up(maximum.x()), up(maximum.y()), up(maximum.z()) };
        }
        return bounds;
    }
} // namespace avis::world_asset
