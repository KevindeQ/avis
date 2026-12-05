#include "world_tiles/tile_cache.h"

#include "avis/io/error.h"
#include "avis/io/file_operations.h"
#include "avis/log.h"

#include <stdexec/execution.hpp>

#include <algorithm>
#include <charconv>
#include <format>
#include <string>
#include <system_error>
#include <utility>
#include <xxhash.h>

namespace avis::workbench::world_tiles
{
    namespace
    {
        constexpr const char* logger_name = "workbench";
        constexpr std::string_view extension = ".glb";
        constexpr std::size_t hash_digits = 16;
    } // namespace

    std::optional<std::uint64_t> tile_hash_of(const std::filesystem::path& file)
    {
        const std::u8string name = file.filename().u8string();
        if (name.size() != hash_digits + extension.size() ||
            !std::equal(extension.begin(), extension.end(), name.begin() + hash_digits))
        {
            return std::nullopt;
        }
        const std::string digits{ name.begin(), name.begin() + hash_digits };
        if (!std::ranges::all_of(digits, [](const char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
        {
            return std::nullopt;
        }
        std::uint64_t hash = 0;
        const auto [end, failure] = std::from_chars(digits.data(), digits.data() + digits.size(), hash, 16);
        if (failure != std::errc{} || end != digits.data() + digits.size())
        {
            return std::nullopt;
        }
        return hash;
    }

    result<std::unique_ptr<tile_cache>> tile_cache::open(io::io_context& io, tile_cache_settings settings)
    {
        std::error_code failure;
        std::filesystem::create_directories(settings.path, failure);
        if (failure)
        {
            return std::unexpected{ io::make_error(failure, "create the tile cache", settings.path) };
        }

        struct found_file
        {
            std::uint64_t hash = 0;
            std::uint64_t size = 0;
            std::filesystem::file_time_type written;
        };
        std::vector<found_file> files;
        std::filesystem::directory_iterator walk{ settings.path, failure };
        if (failure)
        {
            return std::unexpected{ io::make_error(failure, "read the tile cache", settings.path) };
        }
        for (const std::filesystem::directory_entry& item : walk)
        {
            std::error_code ignored;
            if (!item.is_regular_file(ignored))
            {
                continue;
            }
            if (item.path().extension() == ".tmp") // a write that didn't finish (io::write_policy::atomic_replace)
            {
                std::filesystem::remove(item.path(), ignored);
                continue;
            }
            const std::optional<std::uint64_t> hash = tile_hash_of(item.path());
            if (!hash)
            {
                continue;
            }
            files.push_back(
                { .hash = *hash, .size = item.file_size(ignored), .written = item.last_write_time(ignored) });
        }
        std::ranges::sort(files, {}, &found_file::written);

        std::unique_ptr<tile_cache> cache{ new tile_cache{ io, std::move(settings) } };
        const std::scoped_lock lock{ cache->mutex_ };
        for (const found_file& file : files)
        {
            cache->entries_[file.hash] = { .size = file.size, .last_use = ++cache->uses_ };
            cache->total_ += file.size;
        }
        cache->evict(std::nullopt);
        return cache;
    }

    std::optional<std::filesystem::path> tile_cache::find(const std::uint64_t hash)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            const auto found = entries_.find(hash);
            if (found == entries_.end())
            {
                return std::nullopt;
            }
            found->second.last_use = ++uses_;
        }
        std::filesystem::path path = path_of(hash);
        std::error_code ignored; // the order is only lost for the next session
        std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ignored);
        return path;
    }

    bool tile_cache::contains(const std::uint64_t hash) const
    {
        const std::scoped_lock lock{ mutex_ };
        return entries_.contains(hash);
    }

    any_sender_of<std::filesystem::path> tile_cache::store(const std::uint64_t hash, std::vector<std::byte> contents)
    {
        const std::uint64_t actual = XXH3_64bits(contents.data(), contents.size());
        if (actual != hash)
        {
            return stdexec::just_error(make_error(
                generic_error_kind::invalid_configuration,
                std::format("tile cache: the World sent {:016x} for the tile {:016x}", actual, hash)));
        }
        const auto size = static_cast<std::uint64_t>(contents.size());
        std::filesystem::path path = path_of(hash);
        return io::write_file(io_, path, std::move(contents)) | stdexec::then(
                                                                    [this, hash, size, path]() mutable noexcept
                                                                    {
                                                                        added(hash, size);
                                                                        return std::move(path);
                                                                    });
    }

    std::filesystem::path tile_cache::path_of(const std::uint64_t hash) const
    {
        return settings_.path / std::format("{:016x}{}", hash, extension);
    }

    std::size_t tile_cache::count() const
    {
        const std::scoped_lock lock{ mutex_ };
        return entries_.size();
    }

    std::uint64_t tile_cache::size_bytes() const
    {
        const std::scoped_lock lock{ mutex_ };
        return total_;
    }

    void tile_cache::added(const std::uint64_t hash, const std::uint64_t size) noexcept
    {
        try
        {
            const std::scoped_lock lock{ mutex_ };
            entry& stored = entries_[hash];
            total_ = total_ - stored.size + size;
            stored = { .size = size, .last_use = ++uses_ };
            evict(hash);
        }
        catch (...)
        {
            // Out of memory: the file is there but not indexed, so it's fetched again and overwritten
        }
    }

    void tile_cache::evict(const std::optional<std::uint64_t> keep)
    {
        while (total_ > settings_.size_limit)
        {
            auto oldest = entries_.end();
            for (auto at = entries_.begin(); at != entries_.end(); ++at)
            {
                if ((!keep || at->first != *keep) &&
                    (oldest == entries_.end() || at->second.last_use < oldest->second.last_use))
                {
                    oldest = at;
                }
            }
            if (oldest == entries_.end())
            {
                return; // only the file kept: it stays, over the limit
            }
            std::error_code failure;
            std::filesystem::remove(path_of(oldest->first), failure);
            if (failure)
            {
                // In use by a load: it goes from the index anyway, and is overwritten if it's stored again
                log::get(logger_name)
                    ->warn("tile cache: {:016x} couldn't be removed: {}", oldest->first, failure.message());
            }
            total_ -= oldest->second.size;
            entries_.erase(oldest);
        }
    }
} // namespace avis::workbench::world_tiles
