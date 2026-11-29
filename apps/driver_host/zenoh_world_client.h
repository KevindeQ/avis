#ifndef AVIS_DRIVER_HOST_ZENOH_WORLD_CLIENT_H
#define AVIS_DRIVER_HOST_ZENOH_WORLD_CLIENT_H

// A model's requests to the run's World (docs/design/05a-driver-host.md §5.2, 02a §6, §7): synchronous, on the step
// executor. One per run. Errors are model/request_error.h's.
//
// Every request carries the step and a request index, which counts the step's requests from 0 across both phases
// (02a §6.1), so a step's noise seeds never repeat. Tile fetches aren't counted: whether one happens depends on the
// cache, which must not show in an answer.

#include "driver_host/model/privileged_world.h"
#include "driver_host/model/world_services.h"
#include "driver_host/tile_payload_cache.h"
#include "driver_host/world_connection.h"

#include "avis/error.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/network/protocol/world_host/world_services.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::driver_host
{
    class zenoh_world_client final : public model::world_services, public model::privileged_world
    {
    public:
        // At step 0, where the load's requests count. `world` and `tiles` outlive the client.
        zenoh_world_client(const world_connection& world, tile_payload_cache& tiles, std::string host_id);

        // Before each phase: request_count starts over, and the request index when the step is another
        void begin_phase(std::uint64_t step) noexcept;

        // The requests sent since begin_phase, answered or not (02a §3.2, §3.3)
        std::uint32_t request_count() const noexcept
        {
            return request_count_;
        }

        // world_services
        result<model::world_description> world_info() override;
        result<std::vector<std::optional<model::ground_sample>>>
            ground(std::span<const Eigen::Vector3d> points) override;
        result<std::vector<model::placed_tile>>
            ground_corridor(std::span<const Eigen::Vector3d> polyline, float width) override;
        result<model::route> route(std::optional<std::string_view> name, bool timed) override;

        // privileged_world
        result<std::vector<model::tile_handle>>
            world_geometry(const model::region& region, model::tile_filter filter, std::uint8_t lod) override;
        // Only of a key this run's World handed out: a model can't make one up (02a §7.1)
        result<std::shared_ptr<const model::tile_mesh>> tile(const model::tile_handle& handle) override;
        result<model::ideal_objects> ideal_objects(const model::ideal_objects_request& request) override;

    private:
        network::protocol::world_host::request_prefix next_prefix();

        template<typename Reply, typename Request>
        result<Reply> ask(network::keys::world_method method, std::string_view what, const Request& request);

        // The handles of a reply, whose keys may be fetched from now on
        result<std::vector<model::tile_handle>> take(
            std::string_view what,
            std::span<const network::protocol::world_host::tile_handle> tiles,
            std::span<const network::protocol::tile_anchor> anchors,
            network::keys::tile_filter filter);

        const world_connection* world_;
        tile_payload_cache* tiles_;
        std::string host_id_;
        std::uint64_t step_ = 0;
        std::uint32_t request_index_ = 0;
        std::uint32_t request_count_ = 0;
        std::set<std::string, std::less<>> handed_out_; // the tile keys of this run
    };
} // namespace avis::driver_host

#endif
