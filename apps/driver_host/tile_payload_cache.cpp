#include "driver_host/tile_payload_cache.h"

#include "driver_host/model_conversions.h"

#include "avis/io/file_operations.h"
#include "avis/log.h"
#include "avis/network/framing.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/runtime.h"
#include "avis/threading/parallel_helpers.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>
#include <xxhash.h>

namespace avis::driver_host
{
    namespace
    {
        namespace wh = network::protocol::world_host;

        constexpr std::string_view extension = ".tile";
        constexpr std::chrono::hours abandoned_after{ 24 }; // a temporary file whose writer is gone

        std::string name_of(const network::keys::tile_key& key)
        {
            return std::format("{:016x}-{}-{}{}", key.hash, +key.lod, network::keys::to_string(key.filter), extension);
        }

        // UTF-8: path::string throws for what the code page doesn't have
        std::string text_of(const std::filesystem::path& path)
        {
            const std::u8string text = path.u8string();
            return { text.begin(), text.end() };
        }

        std::uint64_t checksum(const std::span<const std::byte> bytes) noexcept
        {
            return XXH3_64bits(bytes.data(), bytes.size());
        }

        result<std::shared_ptr<const model::tile_mesh>> decode(const std::span<const std::byte> frame)
        {
            auto payload = network::decode_message<wh::tile_payload>(frame);
            if (!payload)
            {
                return std::unexpected{ std::move(payload).error() };
            }
            auto mesh = from_protocol(std::move(payload->second));
            if (!mesh)
            {
                return std::unexpected{ std::move(mesh).error() };
            }
            return std::make_shared<const model::tile_mesh>(std::move(*mesh));
        }

        std::uint64_t size_of(const model::tile_mesh& mesh) noexcept
        {
            const auto bytes = [](const auto& values) -> std::uint64_t
            { return values.capacity() * sizeof(typename std::remove_cvref_t<decltype(values)>::value_type); };
            return sizeof(mesh) + bytes(mesh.positions) + bytes(mesh.indices) + bytes(mesh.face_class) +
                   bytes(mesh.face_material) + bytes(mesh.face_filled) + bytes(mesh.normals);
        }
    } // namespace

    tile_payload_cache::tile_payload_cache(
        std::filesystem::path directory, const std::uint64_t size_limit, const std::uint64_t memory_limit) :
        directory_{ std::move(directory) },
        size_limit_{ size_limit },
        memory_limit_{ memory_limit }
    {
        std::error_code failure;
        std::filesystem::create_directories(directory_, failure);
        if (failure)
        {
            log::get("driver_host")
                ->warn("the tile cache '{}' can't be used: {}", text_of(directory_), failure.message());
            return;
        }
        on_disk_ = true;
        scan();
        evict({});
    }

    result<std::shared_ptr<const model::tile_mesh>> tile_payload_cache::get(
        const network::keys::tile_key& key, const std::function<result<network::message_buffer>()>& fetch)
    {
        const std::string name = name_of(key);
        if (const auto found = meshes_.find(name); found != meshes_.end())
        {
            recent_.splice(recent_.begin(), recent_, found->second);
            mark_used(name);
            return found->second->mesh;
        }
        if (auto mesh = read(name))
        {
            keep(name, mesh);
            return mesh;
        }
        ++fetches_;
        const auto frame = fetch();
        if (!frame)
        {
            return std::unexpected{ frame.error() };
        }
        auto mesh = decode(frame->span());
        if (!mesh)
        {
            return std::unexpected{ std::move(mesh).error() };
        }
        write(name, frame->span());
        keep(name, *mesh);
        return mesh;
    }

    // ---- Memory

    void tile_payload_cache::keep(const std::string& name, std::shared_ptr<const model::tile_mesh> mesh)
    {
        const std::uint64_t size = size_of(*mesh);
        recent_.push_front({ .name = name, .mesh = std::move(mesh), .size = size });
        meshes_.emplace(name, recent_.begin());
        memory_size_ += size;
        while (memory_size_ > memory_limit_ && recent_.size() > 1)
        {
            memory_size_ -= recent_.back().size;
            meshes_.erase(recent_.back().name);
            recent_.pop_back();
        }
    }

    // ---- Disk

    void tile_payload_cache::scan()
    {
        std::error_code failure;
        const auto oldest_write = std::filesystem::file_time_type::clock::now() - abandoned_after;
        for (std::filesystem::directory_iterator entry{ directory_, failure }, end; !failure && entry != end;
             entry.increment(failure))
        {
            std::error_code ignored;
            const std::string name = text_of(entry->path().filename());
            const auto used = entry->last_write_time(ignored);
            if (ignored || !entry->is_regular_file(ignored))
            {
                continue;
            }
            if (name.ends_with(extension))
            {
                const std::uint64_t size = entry->file_size(ignored);
                if (!ignored)
                {
                    note(name, size, used);
                }
            }
            else if (name.ends_with(".tmp") && name.contains(extension) && used < oldest_write)
            {
                std::filesystem::remove(entry->path(), ignored);
            }
        }
        if (failure)
        {
            log::get("driver_host")
                ->warn("the tile cache '{}' can't be listed: {}", text_of(directory_), failure.message());
        }
    }

    std::shared_ptr<const model::tile_mesh> tile_payload_cache::read(const std::string& name)
    {
        if (!on_disk_)
        {
            return nullptr;
        }
        const std::filesystem::path path = directory_ / name;
        const auto contents = threading::sync_wait_result(io::read_file(runtime::io_context(), path));
        if (!contents)
        {
            forget(name); // never there, or another process evicted it
            return nullptr;
        }
        const std::span<const std::byte> bytes{ *contents };
        std::uint64_t expected = 0;
        if (bytes.size() >= sizeof(expected))
        {
            std::memcpy(&expected, bytes.data(), sizeof(expected));
            const auto frame = bytes.subspan(sizeof(expected));
            if (checksum(frame) == expected)
            {
                if (auto mesh = decode(frame))
                {
                    note(name, bytes.size(), {});
                    mark_used(name);
                    return std::move(*mesh);
                }
            }
        }
        log::get("driver_host")->warn("the cached tile '{}' is damaged or of another version", text_of(path));
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        forget(name);
        return nullptr;
    }

    void tile_payload_cache::write(const std::string& name, const std::span<const std::byte> frame)
    {
        const std::uint64_t size = sizeof(std::uint64_t) + frame.size();
        if (!on_disk_ || size > size_limit_)
        {
            return;
        }
        std::vector<std::byte> contents(size);
        const std::uint64_t sum = checksum(frame);
        std::memcpy(contents.data(), &sum, sizeof(sum));
        std::ranges::copy(frame, contents.begin() + sizeof(sum));
        const std::filesystem::path path = directory_ / name;
        const auto written =
            threading::sync_wait_result(io::write_file(runtime::io_context(), path, std::move(contents)));
        if (!written)
        {
            log::get("driver_host")->warn("the tile '{}' can't be cached: {}", text_of(path), written.error().message);
            return;
        }
        note(name, size, {});
        mark_used(name);
        evict(name);
    }

    // The file's time keeps the order of use for the next process
    void tile_payload_cache::mark_used(const std::string& name)
    {
        const auto found = files_.find(name);
        if (found == files_.end())
        {
            return;
        }
        found->second.used = now();
        std::error_code ignored;
        std::filesystem::last_write_time(directory_ / name, found->second.used, ignored);
    }

    void tile_payload_cache::note(
        const std::string& name, const std::uint64_t size, const std::filesystem::file_time_type used)
    {
        forget(name);
        files_.emplace(name, disk_entry{ .size = size, .used = used });
        disk_size_ += size;
    }

    void tile_payload_cache::forget(const std::string& name)
    {
        if (const auto found = files_.find(name); found != files_.end())
        {
            disk_size_ -= found->second.size;
            files_.erase(found);
        }
    }

    void tile_payload_cache::evict(const std::string& newest)
    {
        if (disk_size_ <= size_limit_)
        {
            return;
        }
        std::vector<std::pair<std::filesystem::file_time_type, std::string>> oldest_first;
        oldest_first.reserve(files_.size());
        for (const auto& [name, file] : files_)
        {
            if (name != newest)
            {
                oldest_first.emplace_back(file.used, name);
            }
        }
        std::ranges::sort(oldest_first);
        for (const auto& [used, name] : oldest_first)
        {
            if (disk_size_ <= size_limit_)
            {
                break;
            }
            std::error_code ignored; // a file another process has open stays until the next start
            std::filesystem::remove(directory_ / name, ignored);
            forget(name);
        }
    }

    std::filesystem::file_time_type tile_payload_cache::now()
    {
        last_used_ = std::max(
            std::filesystem::file_time_type::clock::now(), last_used_ + std::filesystem::file_time_type::duration{ 1 });
        return last_used_;
    }
} // namespace avis::driver_host
