#include "driver_host/model_conversions.h"

#include "avis/geo/cell_id.h"
#include "avis/network/error.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace avis::driver_host
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        model::camera_calibration calibration_of(const wh::camera_calibration& calibration) noexcept
        {
            return { .model = calibration.model == wh::camera_model::mei ? model::camera_model::mei :
                                                                           model::camera_model::pinhole,
                     .width = calibration.width,
                     .height = calibration.height,
                     .fx = calibration.fx,
                     .fy = calibration.fy,
                     .cx = calibration.cx,
                     .cy = calibration.cy,
                     .xi = calibration.xi,
                     .k1 = calibration.k1,
                     .k2 = calibration.k2,
                     .k3 = calibration.k3,
                     .p1 = calibration.p1,
                     .p2 = calibration.p2 };
        }

        model::object_origin origin_of(const wh::object_origin origin) noexcept
        {
            switch (origin)
            {
            case wh::object_origin::recorded_actor:
                break;
            case wh::object_origin::stationary_actor:
                return model::object_origin::stationary_actor;
            case wh::object_origin::hosted_vehicle:
                return model::object_origin::hosted_vehicle;
            }
            return model::object_origin::recorded_actor;
        }

        std::unexpected<error> invalid_reply(std::string message)
        {
            return std::unexpected{ network::make_error(
                network::protocol_error_kind::invalid_value, std::move(message)) };
        }

        result<geo::cell_id> cell_of(const std::uint64_t value)
        {
            auto cell = geo::cell_id::from_value(value);
            if (!cell)
            {
                return invalid_reply(std::format("{:#x} isn't a cell", value));
            }
            return cell;
        }
    } // namespace

    result<model::run_frame> from_protocol(const protocol::run_frame& frame)
    {
        const auto invalid = [](std::string message)
        { return std::unexpected{ make_error(generic_error_kind::invalid_configuration, std::move(message)) }; };

        const auto anchor = geo::cell_id::from_value(frame.anchor_cell);
        if (!anchor || anchor->level() != geo::anchor_level)
        {
            return invalid(
                std::format(
                    "the run frame's anchor {:#x} isn't a level-{} cell", frame.anchor_cell, +geo::anchor_level));
        }
        if (!frame.origin_wgs84.allFinite() || !std::isfinite(frame.datum.epoch))
        {
            return invalid("the run frame's origin or epoch isn't finite");
        }
        if (frame.datum.realisation != 0) // 0: ITRF2020, the only one
        {
            return invalid(std::format("the run frame's datum {} is unknown", +frame.datum.realisation));
        }
        return model::run_frame{ .anchor = *anchor,
                                 .origin_wgs84 = { .latitude_deg = frame.origin_wgs84.x(),
                                                   .longitude_deg = frame.origin_wgs84.y(),
                                                   .height_m = frame.origin_wgs84.z() },
                                 .datum = { .realisation = geo::realisation::itrf2020, .epoch = frame.datum.epoch } };
    }

    model::pose from_protocol(const protocol::pose& pose)
    {
        return { .position = pose.position, .orientation = pose.orientation.cast<double>().normalized() };
    }

    model::vehicle_state from_protocol(const protocol::vehicle_state& state)
    {
        return { .time_ns = state.simulation_time_ns,
                 .pose = from_protocol(state.pose),
                 .linear_velocity = state.linear_velocity,
                 .angular_velocity = state.angular_velocity,
                 .acceleration = state.acceleration,
                 .speed = state.speed,
                 .steering_angle = static_cast<double>(state.steering_angle),
                 .discontinuity = state.discontinuity };
    }

    model::sensor_kind from_protocol(const wh::sensor_kind kind) noexcept
    {
        switch (kind)
        {
        case wh::sensor_kind::camera:
            return model::sensor_kind::camera;
        case wh::sensor_kind::lidar:
            return model::sensor_kind::lidar;
        case wh::sensor_kind::gnss_imu:
            return model::sensor_kind::gnss_imu;
        }
        return model::sensor_kind::camera;
    }

    model::contact from_protocol(const wh::contact& contact) noexcept
    {
        model::contact_type type = model::contact_type::obstacle;
        switch (contact.type)
        {
        case wh::contact_type::obstacle:
            break;
        case wh::contact_type::kerb:
            type = model::contact_type::kerb;
            break;
        case wh::contact_type::actor:
            type = model::contact_type::actor;
            break;
        case wh::contact_type::vehicle:
            type = model::contact_type::vehicle;
            break;
        }
        return { .other = contact.other, .type = type, .depth = contact.depth, .point = contact.point };
    }

    protocol::vehicle_state to_protocol(const model::vehicle_state& state)
    {
        return { .simulation_time_ns = state.time_ns,
                 .pose = to_protocol(state.pose),
                 .linear_velocity = state.linear_velocity,
                 .angular_velocity = state.angular_velocity,
                 .acceleration = state.acceleration,
                 .speed = state.speed,
                 .steering_angle = static_cast<float>(state.steering_angle),
                 .discontinuity = state.discontinuity };
    }

    model::sensor_info
        to_sensor_info(const wh::sensor_subscription& subscription, const wh::subscribed_sensor& effective)
    {
        return { .name = subscription.name,
                 .kind = from_protocol(subscription.kind),
                 .model = subscription.model,
                 .binding = subscription.pose_binding == wh::pose_binding::world ? model::pose_binding::world :
                                                                                   model::pose_binding::vehicle,
                 .mount = from_protocol(subscription.mount),
                 .effective_parameters = effective.effective_parameters,
                 .calibration =
                     effective.calibration ? std::optional{ calibration_of(*effective.calibration) } : std::nullopt };
    }

    // ---- World requests

    result<model::world_description> from_protocol(wh::world_info_reply reply)
    {
        auto frame = from_protocol(reply.run_frame);
        if (!frame)
        {
            return invalid_reply(std::move(frame).error().message);
        }
        model::world_description description{ .name = std::move(reply.name),
                                              .provenance = std::move(reply.provenance),
                                              .run_frame = *frame,
                                              .anchor_level = reply.anchor_level,
                                              .tile_level = reply.tile_level,
                                              .coarsest_lod_level = reply.coarsest_lod_level,
                                              .h_up = reply.h_up,
                                              .h_down = reply.h_down };
        description.extent.reserve(reply.extent.size());
        for (const std::uint64_t value : reply.extent)
        {
            const auto tile = cell_of(value);
            if (!tile)
            {
                return std::unexpected{ tile.error() };
            }
            description.extent.push_back(*tile);
        }
        for (wh::world_class& entry : reply.classes)
        {
            description.classes.push_back(
                { .id = entry.id,
                  .name = std::move(entry.name),
                  .ground = entry.ground,
                  .drivable = entry.drivable,
                  .slope_limit = entry.slope_limit });
        }
        for (const wh::world_material& material : reply.materials)
        {
            description.materials.push_back(
                { .class_id = material.class_id,
                  .friction = material.friction,
                  .rolling_resistance = material.rolling_resistance });
        }
        for (const wh::tile_accuracy& accuracy : reply.accuracies)
        {
            const auto tile = cell_of(accuracy.tile_id);
            if (!tile)
            {
                return std::unexpected{ tile.error() };
            }
            description.accuracies.push_back(
                { .tile = *tile, .horizontal = accuracy.horizontal, .vertical = accuracy.vertical });
        }
        return description;
    }

    std::optional<model::ground_sample> from_protocol(const wh::ground_sample& sample)
    {
        if (sample.no_ground)
        {
            return std::nullopt;
        }
        return model::ground_sample{ .height = sample.height,
                                     .normal = sample.normal,
                                     .class_id = sample.class_id,
                                     .material = sample.material,
                                     .drivable = sample.drivable };
    }

    result<model::route> from_protocol(wh::route_reply reply)
    {
        if (!reply.speed_hints.empty() && reply.speed_hints.size() != reply.points.size())
        {
            return invalid_reply(
                std::format("{} speed hints for {} points", reply.speed_hints.size(), reply.points.size()));
        }
        model::route route{ .name = std::move(reply.name),
                            .points = std::move(reply.points),
                            .speed_hints = std::move(reply.speed_hints),
                            .length = reply.length };
        if (reply.poses)
        {
            route.poses.reserve(reply.poses->size());
            for (const wh::timed_pose& pose : *reply.poses)
            {
                route.poses.push_back({ .time_ns = pose.time_ns, .pose = from_protocol(pose.pose) });
            }
        }
        return route;
    }

    result<std::vector<model::tile_handle>> from_protocol(
        const std::span<const wh::tile_handle> tiles, const std::span<const protocol::tile_anchor> anchors)
    {
        std::vector<model::tile_handle> handles;
        handles.reserve(tiles.size());
        for (const wh::tile_handle& tile : tiles)
        {
            const auto cell = cell_of(tile.tile_id);
            const auto anchor_cell = cell_of(tile.anchor_cell);
            if (!cell || !anchor_cell)
            {
                return std::unexpected{ !cell ? cell.error() : anchor_cell.error() };
            }
            const auto anchor = std::ranges::find(anchors, tile.anchor_cell, &protocol::tile_anchor::anchor_cell);
            if (anchor == anchors.end())
            {
                return invalid_reply(
                    std::format("tile {}'s anchor {} has no transform", cell->to_string(), anchor_cell->to_string()));
            }
            handles.push_back(
                { .tile = *cell,
                  .anchor = *anchor_cell,
                  .hash = tile.hash,
                  .origin = tile.origin,
                  .bounds_min = tile.bounds_min,
                  .bounds_max = tile.bounds_max,
                  .anchor_to_run = { .translation = anchor->translation, .rotation = anchor->rotation },
                  .key = tile.key });
        }
        return handles;
    }

    result<model::tile_mesh> from_protocol(wh::tile_payload payload)
    {
        const std::size_t faces = payload.indices.size() / 3;
        if (payload.indices.size() % 3 != 0 || payload.face_class.size() != faces ||
            payload.face_material.size() != faces || payload.face_filled.size() != faces ||
            (payload.normals && payload.normals->size() != payload.positions.size()))
        {
            return invalid_reply("the arrays of a tile have different lengths");
        }
        if (std::ranges::any_of(
                payload.indices, [&](const std::uint32_t index) { return index >= payload.positions.size(); }))
        {
            return invalid_reply("a face of a tile uses a vertex it doesn't have");
        }
        model::tile_mesh mesh{ .positions = std::move(payload.positions),
                               .indices = std::move(payload.indices),
                               .face_class = std::move(payload.face_class),
                               .face_material = std::move(payload.face_material),
                               .face_filled = std::move(payload.face_filled) };
        if (payload.normals)
        {
            mesh.normals = std::move(*payload.normals);
        }
        return mesh;
    }

    model::ideal_objects from_protocol(const wh::ideal_objects_reply& reply)
    {
        model::ideal_objects answer{ .step_index = reply.step_index,
                                     .time_ns = reply.simulation_time_ns,
                                     .effective_range = reply.effective_range };
        answer.objects.reserve(reply.objects.size());
        for (const wh::ideal_object& object : reply.objects)
        {
            answer.objects.push_back(
                { .track_id = object.track_id,
                  .class_id = object.class_id,
                  .centre = object.centre,
                  .extent = object.extent,
                  .yaw = object.yaw,
                  .velocity = object.velocity,
                  .acceleration = object.acceleration,
                  .confidence = object.confidence,
                  .origin = origin_of(object.origin_type) });
        }
        return answer;
    }

    protocol::pose to_protocol(const model::pose& pose)
    {
        return { .position = pose.position, .orientation = pose.orientation.cast<float>() };
    }

    network::keys::tile_filter to_protocol(const model::tile_filter filter) noexcept
    {
        switch (filter)
        {
        case model::tile_filter::ground:
            return network::keys::tile_filter::ground;
        case model::tile_filter::drivable:
            return network::keys::tile_filter::drivable;
        case model::tile_filter::obstacle:
            return network::keys::tile_filter::obstacle;
        case model::tile_filter::all:
            break;
        }
        return network::keys::tile_filter::all;
    }

    wh::region to_protocol(const model::region& region)
    {
        if (const auto* const circle = std::get_if<model::circle>(&region))
        {
            return wh::circle{ .centre = circle->centre, .radius = circle->radius };
        }
        const model::corridor& corridor = std::get<model::corridor>(region);
        return wh::corridor{ .polyline = corridor.polyline, .width = corridor.width };
    }

    wh::ideal_objects_request to_protocol(const model::ideal_objects_request& request)
    {
        wh::ideal_objects_request wanted{
            .range = request.range,
            .classes = request.classes,
            .occlusion =
                request.occlusion == model::occlusion_mode::none ? wh::occlusion_mode::none : wh::occlusion_mode::mesh,
            .min_visible = request.min_visible,
            .frame = request.frame == model::object_frame::run ? wh::object_frame::run : wh::object_frame::vehicle,
        };
        if (request.origin)
        {
            wanted.origin = to_protocol(*request.origin);
        }
        if (request.noise)
        {
            wanted.noise = { .position_stddev = request.noise->position_stddev,
                             .yaw_stddev = request.noise->yaw_stddev,
                             .dropout_probability = request.noise->dropout_probability,
                             .size_bias_stddev = request.noise->size_bias_stddev };
        }
        return wanted;
    }
} // namespace avis::driver_host
