#ifndef AVIS_WORLD_ROUTES_H
#define AVIS_WORLD_ROUTES_H

// The run's routes (docs/design/05-world.md §6.2, 04 §2.3, 02a §6.2): the world setup's routes in the run frame, pack
// routes carried over from the world asset pack and drawn ones with their heights from the ground, each with its
// length, speed hints and, for recorded_drive, the recorded timing; and the route world service's answer. Each route
// is a World entity of category route (02 §6.2). Pure: no thread; the loader finds the drawn points' ground.

#include "avis/geo/frames.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world_host/world_services.h"
#include "avis/world_asset/routes.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace avis::world
{
    // A route of the run, fixed for the run
    struct run_route
    {
        network::protocol::entity_id entity = network::protocol::no_entity;
        world_asset::route route; // in the run frame; its timed poses on the recording's clock
        double length_m = 0.0;
        bool drawn = false; // the setup's, not the pack's
    };

    // A route in the run frame with its entity id and length. A pack route is carried into `frame`; a route already in
    // it (a drawn one) is kept as it is.
    run_route make_run_route(
        world_asset::route route, const geo::run_frame& frame, std::uint64_t entity_local, bool drawn = false);

    // The run's route of a name, or nullptr
    const run_route* find_route(std::span<const run_route> routes, std::string_view name) noexcept;

    // The route world service (02a §6.2): the named route, or without a name the one the scenario assigned the host
    // (`assigned`, empty when it has none): its points, speed hints and length, and with `timed` the recorded poses of
    // a route with timing, every one of them with t = 0 at the window's start (window_start_ns, on the recording's
    // clock), so the poses before the window have negative times. A route the run doesn't have, or no name and no
    // assigned route, is not_found with a diagnostic at "name". `timed` on a route without timing gives no poses.
    network::protocol::world_host::route_reply answer_route(
        std::span<const run_route> routes,
        std::optional<std::string_view> assigned,
        const network::protocol::world_host::route_request& request,
        std::int64_t window_start_ns);

    // The scene-tree entry (02 §6.2): a root entity of category route, at the run frame's origin
    network::protocol::entity_operation route_operation(const run_route& route);
} // namespace avis::world

#endif
