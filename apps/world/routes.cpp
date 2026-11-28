#include "world/routes.h"

#include "world/actors.h"

#include <algorithm>
#include <format>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;
    } // namespace

    run_route make_run_route(
        world_asset::route route, const geo::run_frame& frame, const std::uint64_t entity_local, const bool drawn)
    {
        run_route result{ .entity = protocol::make_entity_id(protocol::entity_source::world, 0, entity_local),
                          .route = world_asset::to_run_frame(route, frame),
                          .drawn = drawn };
        result.length_m = world_asset::route_length(result.route);
        return result;
    }

    const run_route* find_route(const std::span<const run_route> routes, const std::string_view name) noexcept
    {
        const auto found =
            std::ranges::find(routes, name, [](const run_route& r) -> std::string_view { return r.route.name; });
        return found != routes.end() ? &*found : nullptr;
    }

    wh::route_reply answer_route(
        const std::span<const run_route> routes,
        const std::optional<std::string_view> assigned,
        const wh::route_request& request,
        const std::int64_t window_start_ns)
    {
        wh::route_reply reply;
        const std::optional<std::string_view> name =
            request.name ? std::optional<std::string_view>{ *request.name } : assigned;
        const run_route* route = name ? find_route(routes, *name) : nullptr;
        if (route == nullptr)
        {
            reply.status = wh::request_status::not_found;
            reply.diagnostics.push_back(
                { .severity = protocol::severity::error,
                  .path = "name",
                  .message = name ? std::format("the run has no route '{}'", *name) :
                                    std::string{ "the scenario assigned this host no route: name one" } });
            return reply;
        }

        reply.name = route->route.name;
        reply.points = route->route.points;
        reply.speed_hints.reserve(route->route.speed_hints_mps.size());
        for (const double hint : route->route.speed_hints_mps)
        {
            reply.speed_hints.push_back(static_cast<float>(hint));
        }
        reply.length = route->length_m;
        if (request.timed && route->route.has_timing())
        {
            std::vector<wh::timed_pose>& poses = reply.poses.emplace();
            poses.reserve(route->route.timed.size());
            for (const world_asset::track_sample& sample : route->route.timed)
            {
                poses.push_back({ .time_ns = sample.time_ns - window_start_ns, .pose = to_protocol(sample.pose) });
            }
        }
        return reply;
    }

    protocol::entity_operation route_operation(const run_route& route)
    {
        return { .kind = protocol::entity_operation_kind::create,
                 .entity = route.entity,
                 .parent = protocol::no_entity,
                 .name = route.route.name,
                 .category = protocol::entity_category::route,
                 .flags = protocol::entity_flags::pickable };
    }
} // namespace avis::world
