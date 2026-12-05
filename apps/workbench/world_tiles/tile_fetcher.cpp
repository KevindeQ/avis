#include "world_tiles/tile_fetcher.h"

#include "avis/log.h"

#include <stdexec/execution.hpp>

#include <algorithm>
#include <exception>
#include <type_traits>
#include <utility>

namespace avis::workbench::world_tiles
{
    namespace
    {
        constexpr const char* logger_name = "workbench";
    } // namespace

    tile_fetcher::~tile_fetcher()
    {
        fetches_.request_stop();
        stdexec::sync_wait(fetches_.on_empty());
    }

    void tile_fetcher::set_fetch(tile_fetch fetch)
    {
        fetch_ = std::move(fetch);
        failed_.clear();
        start_next();
    }

    void tile_fetcher::want(std::vector<tile_request> wanted)
    {
        queue_ = std::move(wanted);
        start_next();
    }

    std::vector<std::uint64_t> tile_fetcher::poll()
    {
        std::vector<outcome> finished;
        {
            const std::scoped_lock lock{ mutex_ };
            finished.swap(finished_);
        }
        std::vector<std::uint64_t> stored;
        for (outcome& done : finished)
        {
            in_flight_.erase(done.tile.hash);
            if (done.stored)
            {
                stored.push_back(done.tile.hash);
            }
            else
            {
                failed_.insert(done.tile.hash);
                log::get(logger_name)
                    ->warn(
                        "world tiles: tile {:#x} at LOD {} ({:016x}) couldn't be fetched, so its bounds stay drawn: {}",
                        done.tile.tile_id,
                        done.tile.lod,
                        done.tile.hash,
                        done.stored.error());
            }
        }
        start_next();
        return stored;
    }

    void tile_fetcher::start_next()
    {
        if (!fetch_)
        {
            return;
        }
        auto next = queue_.begin();
        for (; next != queue_.end() && in_flight_.size() < maximum_in_flight; ++next)
        {
            const tile_request tile = *next;
            if (in_flight_.contains(tile.hash) || failed_.contains(tile.hash) || cache_.contains(tile.hash))
            {
                continue;
            }
            in_flight_.insert(tile.hash);
            ++started_;
            fetches_.spawn(
                fetch_(tile.tile_id, tile.lod, tile.hash) |
                stdexec::let_value([this, tile](network::protocol::world::asset_reply& reply)
                                   { return cache_.store(tile.hash, std::move(reply.contents)); }) |
                stdexec::then([this, tile](const std::filesystem::path&) noexcept { finish(tile, {}); }) |
                stdexec::upon_error(
                    [this, tile]<typename Failure>(Failure failure) noexcept
                    {
                        if constexpr (std::is_same_v<Failure, error>)
                        {
                            finish(tile, std::unexpected{ std::move(failure) });
                        }
                        else
                        {
                            finish(tile, std::unexpected{ make_error(std::exception_ptr{ std::move(failure) }) });
                        }
                    }) |
                stdexec::upon_stopped(
                    [this, tile]() noexcept
                    { finish(tile, std::unexpected{ make_error(generic_error_kind::cancelled, "stopped") }); }));
        }
        queue_.erase(queue_.begin(), next);
    }

    void tile_fetcher::finish(const tile_request& tile, result<void> stored) noexcept
    {
        try
        {
            const std::scoped_lock lock{ mutex_ };
            finished_.push_back({ .tile = tile, .stored = std::move(stored) });
        }
        catch (...)
        {
            // Out of memory: the tile stays in flight and is never asked for again in this session
        }
    }
} // namespace avis::workbench::world_tiles
