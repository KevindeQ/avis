#include "driver_host/model_conversions.h"

#include "avis/geo/cell_id.h"

#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        model::sensor_kind kind_of(const wh::sensor_kind kind) noexcept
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

    model::sensor_info
        to_sensor_info(const wh::sensor_subscription& subscription, const wh::subscribed_sensor& effective)
    {
        return { .name = subscription.name,
                 .kind = kind_of(subscription.kind),
                 .model = subscription.model,
                 .binding = subscription.pose_binding == wh::pose_binding::world ? model::pose_binding::world :
                                                                                   model::pose_binding::vehicle,
                 .mount = from_protocol(subscription.mount),
                 .effective_parameters = effective.effective_parameters,
                 .calibration =
                     effective.calibration ? std::optional{ calibration_of(*effective.calibration) } : std::nullopt };
    }
} // namespace avis::driver_host
