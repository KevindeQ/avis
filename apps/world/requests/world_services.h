#ifndef AVIS_WORLD_REQUESTS_WORLD_SERVICES_H
#define AVIS_WORLD_REQUESTS_WORLD_SERVICES_H

// The world services (docs/design/02a-world-host-protocol.md §6.2): world_info, ground and route. Static: an answer
// depends on the run only, never on the step, so they're pure and run in parallel. Logged at debug level, not marked.
//
// Threads: the request threads. A ground answer may wait for a tile.

#include "world/geometry/ground_rule.h"
#include "world/requests/request_handler.h"
#include "world/tile_source.h"

#include "avis/network/protocol/world_host/world_services.h"

#include <string>
#include <string_view>

namespace avis::world
{
    class world_info_handler final :
        public message_handler<
            network::protocol::world_host::world_info_request,
            network::protocol::world_host::world_info_reply>
    {
    public:
        explicit world_info_handler(const run_access& access, geometry::ground_rule_settings ground = {}) noexcept;

        std::string_view name() const noexcept override
        {
            return "world_info";
        }

        reply_type reply_to(const request_type& request) override;

    private:
        const run_access& access_;
        geometry::ground_rule_settings ground_;
    };

    // Points: the ground rule (D-222). A corridor: its tiles' ground-only payloads, as world_geometry's handles.
    class ground_handler final :
        public message_handler<
            network::protocol::world_host::ground_request,
            network::protocol::world_host::ground_reply>
    {
    public:
        // `world_id` is the World's, in the tile keys
        ground_handler(
            const run_access& access,
            tile_source& tiles,
            std::string world_id,
            geometry::ground_rule_settings ground = {});

        std::string_view name() const noexcept override
        {
            return "ground";
        }

        reply_type reply_to(const request_type& request) override;

    private:
        const run_access& access_;
        geometry::ground_rule rule_;
        std::string world_id_;
    };

    class route_handler final :
        public message_handler<network::protocol::world_host::route_request, network::protocol::world_host::route_reply>
    {
    public:
        explicit route_handler(const run_access& access) noexcept : access_{ access } {}

        std::string_view name() const noexcept override
        {
            return "route";
        }

        reply_type reply_to(const request_type& request) override;

    private:
        const run_access& access_;
    };
} // namespace avis::world

#endif
