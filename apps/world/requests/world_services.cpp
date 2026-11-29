#include "world/requests/world_services.h"

#include "world/requests/tile_handles.h"
#include "world/routes.h"

#include "avis/geo/cell_id.h"
#include "avis/log.h"
#include "avis/world_asset/class_table.h"
#include "avis/world_asset/manifest.h"

#include <algorithm>
#include <format>
#include <numbers>
#include <optional>
#include <utility>
#include <variant>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        void log_request(const std::string_view name, const wh::request_prefix& prefix, const std::string_view what)
        {
            log::get("world")->debug(
                "{} from {} (step {}, request {}): {}",
                name,
                prefix.host_id,
                prefix.step_index,
                prefix.request_index,
                what);
        }

        // Where the world comes from: its drives' recordings, what built it, its licence
        std::string provenance_of(const world_asset::manifest& manifest)
        {
            std::string recordings;
            for (const world_asset::drive& drive : manifest.drives)
            {
                recordings += std::format("{}{}", recordings.empty() ? "" : ", ", drive.recording_id);
            }
            return std::format(
                "recordings {}; built by avis-world-builder {}; licence {}",
                recordings,
                manifest.tool.version,
                manifest.licence);
        }
    } // namespace

    world_info_handler::world_info_handler(
        const run_access& access, const geometry::ground_rule_settings ground) noexcept :
        access_{ access },
        ground_{ ground }
    {}

    wh::world_info_reply world_info_handler::reply_to(const wh::world_info_request& request)
    {
        wh::world_info_reply reply;
        const auto who = requester_of(access_, request.prefix, reply);
        if (!who)
        {
            return reply;
        }
        const loaded_run& run = *who->view->run;
        const world_asset::manifest& manifest = run.manifest;
        reply.name = manifest.name;
        reply.provenance = provenance_of(manifest);
        reply.run_frame = run.protocol_frame;
        reply.anchor_level = geo::anchor_level;
        reply.tile_level = geo::leaf_level;
        reply.coarsest_lod_level = geo::coarsest_lod_level;
        if (run.pack)
        {
            const world_asset::tile_index& index = run.pack->index();
            for (std::size_t i = 0; i < index.size(); ++i)
            {
                if (const world_asset::tile_entry entry = index.at(i); entry.lod == geo::leaf_level)
                {
                    reply.extent.push_back(entry.tile.value());
                }
            }
        }
        reply.h_up = static_cast<float>(ground_.h_up_m);
        reply.h_down = static_cast<float>(ground_.h_down_m);
        const world_asset::class_table& table = world_asset::avis_class_table();
        const auto slope_limit = static_cast<float>(table.slope_limit_deg() * std::numbers::pi / 180.0);
        for (const world_asset::class_info& info : table.classes())
        {
            reply.classes.push_back(
                { .id = info.id,
                  .name = std::string{ info.name },
                  .ground = info.ground,
                  .drivable = info.drivable,
                  .slope_limit = slope_limit });
            if (info.default_friction)
            {
                reply.materials.push_back(
                    { .class_id = info.id,
                      .friction = static_cast<float>(*info.default_friction),
                      .rolling_resistance = static_cast<float>(info.default_rolling_resistance.value_or(0.0)) });
            }
        }
        for (const world_asset::tile_quality& quality : manifest.tile_quality)
        {
            // The pack has one figure per tile, for both directions
            const auto accuracy = static_cast<float>(quality.absolute_accuracy_m);
            reply.accuracies.push_back(
                { .tile_id = quality.tile.value(), .horizontal = accuracy, .vertical = accuracy });
        }
        log_request(name(), request.prefix, manifest.world_id);
        return reply;
    }

    ground_handler::ground_handler(
        const run_access& access,
        tile_source& tiles,
        std::string world_id,
        const geometry::ground_rule_settings ground) :
        access_{ access },
        rule_{ tiles, ground },
        world_id_{ std::move(world_id) }
    {}

    wh::ground_reply ground_handler::reply_to(const wh::ground_request& request)
    {
        wh::ground_reply reply;
        const auto who = requester_of(access_, request.prefix, reply);
        if (!who)
        {
            return reply;
        }
        if (const auto* corridor = std::get_if<wh::ground_corridor>(&request.query))
        {
            tile_handle_list handles = tile_handles(
                *who->view->run,
                corridor->corridor,
                corridor->lod,
                network::keys::tile_filter::ground,
                world_id_,
                corridor->known_keys);
            if (handles.problem)
            {
                return declined<wh::ground_reply>(
                    wh::request_status::invalid_request, "query." + handles.problem->path, handles.problem->message);
            }
            reply.tiles = std::move(handles.tiles);
            reply.anchors = std::move(handles.anchors);
            log_request(name(), request.prefix, std::format("a corridor of {} tiles", reply.tiles.size()));
            return reply;
        }
        const auto& points = std::get<wh::ground_points>(request.query).points;
        if (!std::ranges::all_of(points, [](const Eigen::Vector3d& point) { return point.allFinite(); }))
        {
            return declined<wh::ground_reply>(
                wh::request_status::invalid_request, "query.points", "every point must be finite");
        }
        auto samples = rule_.answer(points);
        if (!samples)
        {
            return declined<wh::ground_reply>(wh::request_status::failed, {}, samples.error().message);
        }
        reply.samples = std::move(*samples);
        log_request(name(), request.prefix, std::format("{} points", points.size()));
        return reply;
    }

    wh::route_reply route_handler::reply_to(const wh::route_request& request)
    {
        wh::route_reply reply;
        const auto who = requester_of(access_, request.prefix, reply);
        if (!who)
        {
            return reply;
        }
        const loaded_run& run = *who->view->run;
        const run_route* assigned = run.assigned_route(who->host);
        reply = answer_route(
            run.routes,
            assigned != nullptr ? std::optional<std::string_view>{ assigned->route.name } : std::nullopt,
            request,
            run.window_start_ns);
        log_request(
            name(),
            request.prefix,
            reply.name.empty() ? std::string_view{ "not found" } : std::string_view{ reply.name });
        return reply;
    }
} // namespace avis::world
