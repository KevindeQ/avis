#ifndef AVIS_WORLD_REQUESTS_TILE_REQUESTS_H
#define AVIS_WORLD_REQUESTS_TILE_REQUESTS_H

// The requests about the world's tiles: world_geometry (docs/design/02a-world-host-protocol.md §7.1, behind the
// privilege gate), and the session-independent fetches by key: tile (02a §7.2) and asset (02 §5.10). A fetched file is
// looked for in the run's pack, then in the packs the World offers; its bytes are checked against the key's hash. What
// isn't there is an error reply.
//
// Threads: the request threads; a fetch waits for its file.

#include "world/requests/request_handler.h"
#include "world/world_catalogue.h"

#include "avis/network/protocol/world/asset.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/world_asset/tile_index.h"
#include "avis/world_asset/world_asset_pack.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world
{
    class world_geometry_handler final :
        public message_handler<
            network::protocol::world_host::world_geometry_request,
            network::protocol::world_host::world_geometry_reply>
    {
    public:
        // `world_id` is the World's, in the tile keys
        world_geometry_handler(const run_access& access, std::string world_id) :
            access_{ access },
            world_id_{ std::move(world_id) }
        {}

        std::string_view name() const noexcept override
        {
            return "world_geometry";
        }

        reply_type reply_to(const request_type& request) override;

        // Handing out tile keys is what's marked
        bool gave_something(const reply_type& reply) const override
        {
            return !reply.tiles.empty();
        }

    private:
        const run_access& access_;
        std::string world_id_;
    };

    // The packs a fetch looks in: the run's, then the offered ones, opened for the fetch so that a pack on disk can be
    // replaced
    class offered_packs
    {
    public:
        using pack_handle = std::shared_ptr<const world_asset::world_asset_pack>;

        offered_packs(const run_access& access, std::vector<world_location> worlds) :
            access_{ access },
            worlds_{ std::move(worlds) }
        {}

        struct found_tile
        {
            pack_handle pack;
            world_asset::tile_entry entry;
        };

        // The stored tile of a hash, of any cell version
        std::optional<found_tile> find_tile(std::uint64_t tile_id, std::uint8_t lod, std::uint64_t hash) const;

        // The first pack with the texture's file
        pack_handle find_texture(std::uint64_t hash) const;

    private:
        // Calls visit(pack) until it returns true
        void visit(const std::function<bool(const pack_handle&)>& visitor) const;

        const run_access& access_;
        std::vector<world_location> worlds_;
    };

    // Requests that are their key
    class fetch_handler : public request_handler
    {
    public:
        // The exception is logged; a key's reply has no status to carry it
        result<network::message_buffer> internal_error(std::string_view what) override;
    };

    class tile_handler final : public fetch_handler
    {
    public:
        tile_handler(const offered_packs& packs, scene::asset_cache& cache) noexcept : packs_{ packs }, cache_{ cache }
        {}

        std::string_view name() const noexcept override
        {
            return "tile";
        }

        result<network::message_buffer> answer(const request& raw) override;

    private:
        const offered_packs& packs_;
        scene::asset_cache& cache_;
    };

    // A tile's glTF or a texture, exactly as in the pack
    class asset_handler final : public fetch_handler
    {
    public:
        explicit asset_handler(const offered_packs& packs) noexcept : packs_{ packs } {}

        std::string_view name() const noexcept override
        {
            return "asset";
        }

        result<network::message_buffer> answer(const request& raw) override;

    private:
        const offered_packs& packs_;
    };
} // namespace avis::world

#endif
