#include "world/requests/tile_requests.h"

#include "world/requests/tile_handles.h"

#include "avis/io/file_operations.h"
#include "avis/log.h"
#include "avis/network/key_expressions.h"
#include "avis/runtime.h"
#include "avis/threading/parallel_helpers.h"
#include "avis/world_asset/error.h"
#include "avis/world_asset/manifest.h"
#include "avis/world_asset/tile_mesh.h"
#include "avis/world_asset/tile_payload.h"

#include <filesystem>
#include <format>
#include <system_error>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace wh = network::protocol::world_host;
        namespace keys = network::keys;

        std::unexpected<error> missing(const std::string_view key)
        {
            return std::unexpected{ make_error(
                world_asset::world_asset_error_kind::tile_missing, std::format("no world of this World has {}", key)) };
        }

        result<network::message_buffer> stored_file(const std::filesystem::path& path, const std::uint64_t hash)
        {
            auto contents = threading::sync_wait_result(io::read_file(runtime::io_context(), path));
            if (!contents)
            {
                return std::unexpected{ std::move(contents).error() };
            }
            if (world_asset::manifest_hash(*contents) != hash)
            {
                return std::unexpected{ make_error(
                    world_asset::world_asset_error_kind::hash_mismatch,
                    std::format("{:016x}: the file's bytes have another hash", hash)) };
            }
            return network::encode_message(0, network::protocol::world::asset_reply{ std::move(*contents) });
        }
    } // namespace

    wh::world_geometry_reply world_geometry_handler::reply_to(const wh::world_geometry_request& request)
    {
        wh::world_geometry_reply reply;
        const auto who = requester_of(access_, request.prefix, reply);
        if (!who)
        {
            return reply;
        }
        tile_handle_list handles =
            tile_handles(*who->view->run, request.region, request.lod, request.filter, world_id_, request.known_keys);
        if (handles.problem)
        {
            return declined<wh::world_geometry_reply>(
                wh::request_status::invalid_request, handles.problem->path, handles.problem->message);
        }
        reply.tiles = std::move(handles.tiles);
        reply.anchors = std::move(handles.anchors);
        return reply;
    }

    // ---- The packs

    void offered_packs::visit(const std::function<bool(const pack_handle&)>& visitor) const
    {
        pack_handle loaded;
        if (const auto view = access_.view())
        {
            loaded = view->run->pack;
            if (loaded && visitor(loaded))
            {
                return;
            }
        }
        for (const world_location& world : worlds_)
        {
            if (loaded && loaded->directory() == world.directory)
            {
                continue;
            }
            auto pack = world_asset::world_asset_pack::open(world.directory);
            if (!pack)
            {
                log::get("world")->warn("the world '{}' doesn't open: {}", world.world_id, pack.error().message);
                continue;
            }
            if (visitor(std::make_shared<const world_asset::world_asset_pack>(std::move(*pack))))
            {
                return;
            }
        }
    }

    std::optional<offered_packs::found_tile>
        offered_packs::find_tile(const std::uint64_t tile_id, const std::uint8_t lod, const std::uint64_t hash) const
    {
        std::optional<found_tile> found;
        visit(
            [&](const pack_handle& pack)
            {
                // Every cell version, sorted by (tile, lod, version)
                const world_asset::tile_index& index = pack->index();
                std::size_t low = 0;
                std::size_t high = index.entry_count();
                while (low < high)
                {
                    const std::size_t middle = low + (high - low) / 2;
                    const world_asset::tile_entry entry = index.entry(middle);
                    if (std::pair{ entry.tile.value(), entry.lod } < std::pair{ tile_id, lod })
                    {
                        low = middle + 1;
                    }
                    else
                    {
                        high = middle;
                    }
                }
                for (; low < index.entry_count(); ++low)
                {
                    world_asset::tile_entry entry = index.entry(low);
                    if (entry.tile.value() != tile_id || entry.lod != lod)
                    {
                        break;
                    }
                    if (entry.gltf_hash == hash)
                    {
                        found = { .pack = pack, .entry = std::move(entry) };
                        return true;
                    }
                }
                return false;
            });
        return found;
    }

    offered_packs::pack_handle offered_packs::find_texture(const std::uint64_t hash) const
    {
        pack_handle found;
        visit(
            [&](const pack_handle& pack)
            {
                std::error_code ignored;
                if (!std::filesystem::exists(pack->texture_path(hash), ignored))
                {
                    return false;
                }
                found = pack;
                return true;
            });
        return found;
    }

    // ---- The fetches

    result<network::message_buffer> fetch_handler::internal_error(const std::string_view what)
    {
        return std::unexpected{ make_error(
            generic_error_kind::unhandled_exception, std::format("internal_error: {}", what)) };
    }

    result<network::message_buffer> tile_handler::answer(const request& raw)
    {
        const auto key = keys::parse_world_tile(raw.key);
        if (!key)
        {
            return std::unexpected{ key.error() };
        }
        const auto found = packs_.find_tile(key->tile_id, key->lod, key->hash);
        if (!found)
        {
            return missing(raw.key);
        }
        auto mesh = threading::sync_wait_result(world_asset::load_tile(cache_, *found->pack, found->entry));
        if (!mesh)
        {
            return std::unexpected{ std::move(mesh).error() };
        }
        return network::encode_message(0, world_asset::make_tile_payload(*mesh, key->filter));
    }

    result<network::message_buffer> asset_handler::answer(const request& raw)
    {
        if (const auto texture = keys::parse_world_asset_texture(raw.key))
        {
            const auto pack = packs_.find_texture(texture->hash);
            return pack ? stored_file(pack->texture_path(texture->hash), texture->hash) : missing(raw.key);
        }
        const auto tile = keys::parse_world_asset_tile(raw.key);
        if (!tile)
        {
            return std::unexpected{ tile.error() };
        }
        const auto found = packs_.find_tile(tile->tile_id, tile->lod, tile->hash);
        if (!found)
        {
            return missing(raw.key);
        }
        return stored_file(found->pack->tile_path(found->entry), tile->hash);
    }
} // namespace avis::world
