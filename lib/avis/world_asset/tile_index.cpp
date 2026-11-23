#include "avis/world_asset/tile_index.h"

#include "avis/world_asset/error.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <utility>

namespace avis::world_asset
{
    static_assert(std::endian::native == std::endian::little, "index.bin is little-endian and read in place");

    namespace
    {
        // Byte offsets in an entry (04a appendix C)
        namespace offset
        {
            constexpr std::size_t tile = 0;
            constexpr std::size_t anchor = 8;
            constexpr std::size_t origin = 16;
            constexpr std::size_t gltf_hash = 40;
            constexpr std::size_t appearance_hash = 48;
            constexpr std::size_t aabb_min = 56;
            constexpr std::size_t aabb_max = 68;
            constexpr std::size_t cell_version = 80;
            constexpr std::size_t texture_first = 84;
            constexpr std::size_t texture_count = 88;
            constexpr std::size_t source_drive = 92;
            constexpr std::size_t lod = 94;
            constexpr std::size_t appearance_kind = 95;
        } // namespace offset

        template<typename T>
        T load(const std::span<const std::byte> bytes, const std::size_t at) noexcept
        {
            T value{};
            std::memcpy(&value, bytes.data() + at, sizeof(T));
            return value;
        }

        template<typename T, int N>
        Eigen::Matrix<T, N, 1> load_vector(const std::span<const std::byte> bytes, const std::size_t at) noexcept
        {
            Eigen::Matrix<T, N, 1> value;
            for (int i = 0; i < N; ++i)
            {
                value[i] = load<T>(bytes, at + static_cast<std::size_t>(i) * sizeof(T));
            }
            return value;
        }

        // The key entries are sorted and searched by
        struct entry_key
        {
            std::uint64_t tile = 0;
            std::uint8_t lod = 0;
            std::uint32_t cell_version = 0;

            friend auto operator<=>(const entry_key&, const entry_key&) = default;
        };

        // The axis-aligned bounds, in the run frame, of a box in an anchor frame carried into it
        struct run_bounds
        {
            Eigen::Vector2d min;
            Eigen::Vector2d max;
        };

        run_bounds bounds_in_run(const tile_entry& entry, const geo::rigid_transform& anchor_to_run)
        {
            run_bounds bounds{
                .min = Eigen::Vector2d::Constant(std::numeric_limits<double>::infinity()),
                .max = Eigen::Vector2d::Constant(-std::numeric_limits<double>::infinity()),
            };
            for (int corner = 0; corner < 8; ++corner)
            {
                const Eigen::Vector3d local{
                    static_cast<double>((corner & 1) != 0 ? entry.aabb_max.x() : entry.aabb_min.x()),
                    static_cast<double>((corner & 2) != 0 ? entry.aabb_max.y() : entry.aabb_min.y()),
                    static_cast<double>((corner & 4) != 0 ? entry.aabb_max.z() : entry.aabb_min.z()),
                };
                const Eigen::Vector3d run = anchor_to_run.apply(entry.origin + local);
                bounds.min = bounds.min.cwiseMin(run.head<2>());
                bounds.max = bounds.max.cwiseMax(run.head<2>());
            }
            return bounds;
        }
    } // namespace

    result<tile_index> tile_index::open(const std::filesystem::path& path, const world_asset::manifest& manifest)
    {
        result<io::mapped_file> file = io::mapped_file::open(path);
        if (!file)
        {
            return std::unexpected(std::move(file.error()));
        }
        tile_index index;
        index.file_ = std::move(*file);
        index.bytes_ = index.file_.bytes();
        if (result<void> checked = index.check(manifest, path.filename().string()); !checked)
        {
            return std::unexpected(std::move(checked.error()));
        }
        return index;
    }

    result<tile_index> tile_index::from_bytes(
        const std::span<const std::byte> bytes, const world_asset::manifest& manifest, const std::string_view source)
    {
        tile_index index;
        index.owned_.assign(bytes.begin(), bytes.end());
        index.bytes_ = index.owned_;
        if (result<void> checked = index.check(manifest, source); !checked)
        {
            return std::unexpected(std::move(checked.error()));
        }
        return index;
    }

    result<void> tile_index::check(const world_asset::manifest& manifest, const std::string_view source)
    {
        const auto invalid = [&](const std::string_view message)
        {
            return std::unexpected(
                make_error(world_asset_error_kind::index_invalid, std::format("{}: {}", source, message)));
        };

        // --- Header ---
        if (bytes_.size() < index_header_size)
        {
            return invalid(
                std::format("{} bytes is shorter than the {}-byte header", bytes_.size(), index_header_size));
        }
        if (std::memcmp(bytes_.data(), index_magic.data(), index_magic.size()) != 0)
        {
            return invalid("doesn't start with \"AVWI\"");
        }
        format_version_ = { load<std::uint16_t>(bytes_, 4), load<std::uint16_t>(bytes_, 6) };
        if (format_version_.major != index_format_version.major)
        {
            return std::unexpected(make_error(
                world_asset_error_kind::unsupported_format_version,
                std::format(
                    "{}: format version {}.{}; this build reads major version {}",
                    source,
                    format_version_.major,
                    format_version_.minor,
                    index_format_version.major)));
        }
        const std::size_t header_size = load<std::uint32_t>(bytes_, 8);
        entry_size_ = load<std::uint32_t>(bytes_, 12);
        entry_count_ = load<std::uint32_t>(bytes_, 16);
        texture_hash_count_ = load<std::uint32_t>(bytes_, 20);
        const std::uint64_t texture_table_offset = load<std::uint64_t>(bytes_, 24);
        if (header_size < index_header_size || entry_size_ < index_entry_size)
        {
            return invalid(
                std::format(
                    "a {}-byte header or {}-byte entry is smaller than this version's {} and {}",
                    header_size,
                    entry_size_,
                    index_header_size,
                    index_entry_size));
        }
        if (header_size % 8 != 0 || entry_size_ % 8 != 0)
        {
            return invalid("the header and entry sizes aren't multiples of 8");
        }
        entries_offset_ = header_size;
        const std::uint64_t entries_end = std::uint64_t{ header_size } + std::uint64_t{ entry_size_ } * entry_count_;
        if (texture_table_offset < entries_end || texture_table_offset % 8 != 0 ||
            texture_table_offset + std::uint64_t{ texture_hash_count_ } * 8 > bytes_.size())
        {
            return invalid(
                std::format(
                    "the texture-hash table ({} hashes at byte {}) isn't 8-byte aligned after the {} entries, or runs "
                    "past "
                    "the file's {} bytes",
                    texture_hash_count_,
                    texture_table_offset,
                    entry_count_,
                    bytes_.size()));
        }
        texture_table_offset_ = static_cast<std::size_t>(texture_table_offset);

        // --- Entries ---
        pinned_.clear();
        std::optional<entry_key> previous;
        for (std::size_t i = 0; i < entry_count_; ++i)
        {
            const std::size_t at = entries_offset_ + i * entry_size_;
            const std::uint64_t tile_value = load<std::uint64_t>(bytes_, at + offset::tile);
            const std::uint64_t anchor_value = load<std::uint64_t>(bytes_, at + offset::anchor);
            const entry_key key{
                .tile = tile_value,
                .lod = load<std::uint8_t>(bytes_, at + offset::lod),
                .cell_version = load<std::uint32_t>(bytes_, at + offset::cell_version),
            };
            const auto entry_invalid = [&](const std::string_view message)
            {
                const result<geo::cell_id> tile = geo::cell_id::from_value(tile_value);
                return invalid(
                    std::format(
                        "entry {} (tile {}, lod {}, version {}): {}",
                        i,
                        tile ? tile->to_string() : std::format("{:#x}", tile_value),
                        key.lod,
                        key.cell_version,
                        message));
            };

            const result<geo::cell_id> tile = geo::cell_id::from_value(tile_value);
            if (!tile)
            {
                return entry_invalid("the tile isn't a cell id");
            }
            if (key.lod < geo::coarsest_lod_level || key.lod > geo::leaf_level)
            {
                return entry_invalid(std::format("the LOD isn't in {} … {}", geo::coarsest_lod_level, geo::leaf_level));
            }
            if (tile->level() != key.lod)
            {
                return entry_invalid(std::format("the tile is at level {}, not at its LOD", tile->level()));
            }
            const result<geo::cell_id> anchor = geo::cell_id::from_value(anchor_value);
            if (!anchor || anchor->level() != geo::anchor_level || tile->ancestor(geo::anchor_level) != *anchor)
            {
                return entry_invalid("the anchor cell isn't the tile's level-16 ancestor");
            }
            if (previous && !(*previous < key))
            {
                return entry_invalid("isn't after the entry before it in (tile, lod, cell version) order");
            }
            previous = key;

            const std::optional<std::uint32_t> pinned = manifest.pinned_version(*anchor);
            if (!pinned)
            {
                return entry_invalid(
                    std::format("its anchor cell {} isn't in the manifest's cell_versions", anchor->to_string()));
            }

            const Eigen::Vector3d origin = load_vector<double, 3>(bytes_, at + offset::origin);
            const Eigen::Vector3f aabb_min = load_vector<float, 3>(bytes_, at + offset::aabb_min);
            const Eigen::Vector3f aabb_max = load_vector<float, 3>(bytes_, at + offset::aabb_max);
            if (!origin.allFinite() || !aabb_min.allFinite() || !aabb_max.allFinite() ||
                (aabb_min.array() > aabb_max.array()).any())
            {
                return entry_invalid(
                    "the origin or the bounds aren't finite, or the bounds' minimum exceeds the maximum");
            }
            const std::uint64_t texture_first = load<std::uint32_t>(bytes_, at + offset::texture_first);
            const std::uint64_t texture_count = load<std::uint32_t>(bytes_, at + offset::texture_count);
            if (texture_first + texture_count > texture_hash_count_)
            {
                return entry_invalid(
                    std::format(
                        "its textures {} … {} run past the table's {} hashes",
                        texture_first,
                        texture_first + texture_count,
                        texture_hash_count_));
            }
            const std::uint16_t source_drive = load<std::uint16_t>(bytes_, at + offset::source_drive);
            if (source_drive >= manifest.drives.size())
            {
                return entry_invalid(
                    std::format(
                        "its source drive {} isn't one of the manifest's {} drives",
                        source_drive,
                        manifest.drives.size()));
            }
            if (key.cell_version == *pinned)
            {
                pinned_.push_back(static_cast<std::uint32_t>(i));
            }
        }
        return {};
    }

    std::uint64_t tile_index::texture_hash(const std::size_t index) const noexcept
    {
        return load<std::uint64_t>(bytes_, texture_table_offset_ + index * 8);
    }

    tile_entry tile_index::entry(const std::size_t index) const
    {
        const std::size_t at = entries_offset_ + index * entry_size_;
        tile_entry entry;
        // Checked at open
        entry.tile = *geo::cell_id::from_value(load<std::uint64_t>(bytes_, at + offset::tile));
        entry.anchor = *geo::cell_id::from_value(load<std::uint64_t>(bytes_, at + offset::anchor));
        entry.lod = load<std::uint8_t>(bytes_, at + offset::lod);
        entry.cell_version = load<std::uint32_t>(bytes_, at + offset::cell_version);
        entry.origin = load_vector<double, 3>(bytes_, at + offset::origin);
        entry.aabb_min = load_vector<float, 3>(bytes_, at + offset::aabb_min);
        entry.aabb_max = load_vector<float, 3>(bytes_, at + offset::aabb_max);
        entry.gltf_hash = load<std::uint64_t>(bytes_, at + offset::gltf_hash);
        const std::size_t texture_first = load<std::uint32_t>(bytes_, at + offset::texture_first);
        const std::size_t texture_count = load<std::uint32_t>(bytes_, at + offset::texture_count);
        entry.texture_hashes.reserve(texture_count);
        for (std::size_t t = 0; t < texture_count; ++t)
        {
            entry.texture_hashes.push_back(texture_hash(texture_first + t));
        }
        entry.source_drive = load<std::uint16_t>(bytes_, at + offset::source_drive);
        entry.appearance.kind = load<std::uint8_t>(bytes_, at + offset::appearance_kind);
        entry.appearance.asset_hash = load<std::uint64_t>(bytes_, at + offset::appearance_hash);
        return entry;
    }

    tile_entry tile_index::at(const std::size_t index) const
    {
        return entry(pinned_.at(index));
    }

    std::vector<tile_entry> tile_index::tiles() const
    {
        std::vector<tile_entry> tiles;
        tiles.reserve(pinned_.size());
        for (const std::uint32_t index : pinned_)
        {
            tiles.push_back(entry(index));
        }
        return tiles;
    }

    std::optional<tile_entry> tile_index::find(const geo::cell_id tile, const std::uint8_t lod) const
    {
        if (tile.level() < lod)
        {
            return std::nullopt;
        }
        const std::uint64_t wanted = tile.ancestor(lod).value();
        // The pinned entries keep the file's (tile, lod) order, with one version each
        const auto key_of = [&](const std::uint32_t index)
        {
            const std::size_t at = entries_offset_ + std::size_t{ index } * entry_size_;
            return std::pair{ load<std::uint64_t>(bytes_, at + offset::tile),
                              load<std::uint8_t>(bytes_, at + offset::lod) };
        };
        const auto found = std::ranges::lower_bound(pinned_, std::pair{ wanted, lod }, {}, key_of);
        if (found == pinned_.end() || key_of(*found) != std::pair{ wanted, lod })
        {
            return std::nullopt;
        }
        return entry(*found);
    }

    std::vector<tile_entry> tile_index::tiles_in(const geo::cell_id anchor) const
    {
        std::vector<tile_entry> tiles;
        for (const std::uint32_t index : pinned_)
        {
            const std::size_t at = entries_offset_ + std::size_t{ index } * entry_size_;
            if (load<std::uint64_t>(bytes_, at + offset::anchor) == anchor.value())
            {
                tiles.push_back(entry(index));
            }
        }
        return tiles;
    }

    std::vector<tile_entry> tile_index::tiles_near(
        const Eigen::Vector3d& point_in_run,
        const double radius_m,
        const geo::run_frame& frame,
        const std::uint8_t lod) const
    {
        std::vector<tile_entry> tiles;
        std::vector<std::pair<geo::cell_id, geo::rigid_transform>> transforms; // per anchor, few
        const Eigen::Vector2d centre = point_in_run.head<2>();
        for (const std::uint32_t index : pinned_)
        {
            const std::size_t at = entries_offset_ + std::size_t{ index } * entry_size_;
            if (load<std::uint8_t>(bytes_, at + offset::lod) != lod)
            {
                continue;
            }
            tile_entry candidate = entry(index);
            auto transform = std::ranges::find(transforms, candidate.anchor, &decltype(transforms)::value_type::first);
            if (transform == transforms.end())
            {
                transforms.emplace_back(candidate.anchor, geo::anchor_to_run(candidate.anchor, frame.anchor));
                transform = std::prev(transforms.end());
            }
            const run_bounds bounds = bounds_in_run(candidate, transform->second);
            const Eigen::Vector2d nearest = centre.cwiseMax(bounds.min).cwiseMin(bounds.max);
            if ((nearest - centre).squaredNorm() <= radius_m * radius_m)
            {
                tiles.push_back(std::move(candidate));
            }
        }
        return tiles;
    }
} // namespace avis::world_asset
