#include "driver_host/model_testing/scripted_samples.h"

#include "avis/geo/frames.h"

#include <cmath>
#include <numbers>
#include <utility>

namespace avis::driver_host::model_testing
{
    namespace
    {
        model::pose place(const model::sensor_info& info, const model::pose& vehicle)
        {
            if (info.binding == model::pose_binding::world)
            {
                return info.mount;
            }
            return { .position = vehicle.position + vehicle.orientation * info.mount.position,
                     .orientation = vehicle.orientation * info.mount.orientation };
        }

        struct payload_view
        {
            decltype(model::sensor_sample_view::payload) operator()(std::monostate) const
            {
                return std::monostate{};
            }
            decltype(model::sensor_sample_view::payload) operator()(const scripted_lidar& lidar) const
            {
                return model::lidar_points_view{ .positions = lidar.positions,
                                                 .intensity = lidar.intensity,
                                                 .ring = lidar.ring,
                                                 .colors = lidar.colors,
                                                 .time_offsets = lidar.time_offsets,
                                                 .labels = lidar.labels };
            }
            decltype(model::sensor_sample_view::payload) operator()(const model::gnss_imu_record& record) const
            {
                return record;
            }
        };
    } // namespace

    std::vector<model::sensor_info> scripted_samples::infos() const
    {
        std::vector<model::sensor_info> infos;
        for (const scripted_sensor& sensor : sensors_)
        {
            infos.push_back(sensor.info);
        }
        return infos;
    }

    std::span<const model::sensor_sample_view>
        scripted_samples::capture(const std::uint64_t step, const model::vehicle_state& vehicle)
    {
        views_.clear();
        samples_.clear();
        samples_.reserve(sensors_.size()); // the views point into them
        for (const scripted_sensor& sensor : sensors_)
        {
            if (step % sensor.every_steps != 0)
            {
                continue;
            }
            const scripted_sample& sample = samples_.emplace_back(sensor.capture(step, vehicle));
            views_.push_back(
                { .name = sensor.info.name,
                  .kind = sensor.info.kind,
                  .model = sensor.info.model,
                  .step_index = step,
                  .capture_time_ns = vehicle.time_ns,
                  .capture_end_time_ns = sample.capture_end_time_ns,
                  .sensor_pose = place(sensor.info, vehicle.pose),
                  .status = sample.status,
                  .status_message = sample.status_message,
                  .payload = std::visit(payload_view{}, sample.payload) });
        }
        return views_;
    }

    scripted_sensor plane_lidar(
        std::string name, const float height, const std::uint64_t every_steps, const int rings, const int columns)
    {
        return { .info = { .name = std::move(name),
                           .kind = model::sensor_kind::lidar,
                           .model = "raycast_mesh",
                           .mount = { .position = { 1.0, 0.0, static_cast<double>(height) } },
                           .effective_parameters = "rate_hz: 10\nphase_ns: 0\nparameters: {}\n" },
                 .every_steps = every_steps,
                 .capture = [height, rings, columns](const std::uint64_t, const model::vehicle_state&)
                 {
                     scripted_lidar lidar;
                     for (int ring = 0; ring < rings; ++ring)
                     {
                         const float radius = 3.0f * static_cast<float>(ring + 1);
                         for (int column = 0; column < columns; ++column)
                         {
                             const float angle = 2.0f * std::numbers::pi_v<float> * static_cast<float>(column) /
                                                 static_cast<float>(columns);
                             lidar.positions.emplace_back(radius * std::cos(angle), radius * std::sin(angle), -height);
                             lidar.intensity.push_back(128);
                             lidar.ring.push_back(static_cast<std::uint8_t>(ring));
                         }
                     }
                     return scripted_sample{ .payload = std::move(lidar) };
                 } };
    }

    scripted_sensor exact_gnss_imu(std::string name, const std::uint64_t every_steps)
    {
        return { .info = { .name = std::move(name),
                           .kind = model::sensor_kind::gnss_imu,
                           .model = "ideal_gnss_imu",
                           .effective_parameters = "rate_hz: 50\nphase_ns: 0\nparameters: {}\n" },
                 .every_steps = every_steps,
                 .capture = [](const std::uint64_t, const model::vehicle_state& vehicle)
                 {
                     const Eigen::Vector3d forward = vehicle.pose.orientation * Eigen::Vector3d::UnitX();
                     const Eigen::Vector3d up = vehicle.pose.orientation.conjugate() * Eigen::Vector3d::UnitZ();
                     return scripted_sample{ .payload = model::gnss_imu_record{
                                                 .position_run = vehicle.pose.position,
                                                 .velocity = vehicle.pose.orientation * vehicle.linear_velocity,
                                                 .attitude = vehicle.pose.orientation,
                                                 .heading = std::remainder(
                                                     0.5 * std::numbers::pi - std::atan2(forward.y(), forward.x()),
                                                     2.0 * std::numbers::pi),
                                                 .angular_rate = vehicle.angular_velocity,
                                                 .specific_force = vehicle.acceleration + 9.80665 * up,
                                                 .fix_type = model::gnss_fix_type::rtk_fixed } };
                 } };
    }
} // namespace avis::driver_host::model_testing
