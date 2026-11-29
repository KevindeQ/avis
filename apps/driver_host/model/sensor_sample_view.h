#ifndef AVIS_DRIVER_HOST_MODEL_SENSOR_SAMPLE_VIEW_H
#define AVIS_DRIVER_HOST_MODEL_SENSOR_SAMPLE_VIEW_H

// A sensor sample as a model gets it in observe (docs/design/05a-driver-host.md §2, 02a §5): its header and a typed
// view of its payload. Lidar and GNSS/IMU; cameras come with task 22. The views point into the host's buffers and are
// valid during the observe call only: a model copies what it keeps.

#include "driver_host/model/types.h"

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <variant>

namespace avis::driver_host::model
{
    enum class sample_status : std::uint8_t
    {
        ok,
        no_data, // a capture was due but produced nothing
        degraded,
        unavailable
    };

    // A lidar's points in the sensor frame. Each channel has one element per point, or none when it wasn't delivered.
    struct lidar_points_view
    {
        std::span<const Eigen::Vector3f> positions; // m, whatever encoding they travelled in
        std::span<const std::uint8_t> intensity;
        std::span<const std::uint8_t> ring;
        std::span<const color> colors;
        std::span<const std::int32_t> time_offsets; // ns from the capture time
        std::span<const std::uint16_t> labels; // class ids

        std::size_t size() const noexcept
        {
            return positions.size();
        }
    };

    enum class gnss_fix_type : std::uint8_t
    {
        none,
        autonomous,
        differential,
        rtk_float,
        rtk_fixed,
        dead_reckoning
    };

    // The IMU's own measurements in its sensor frame, before compensation
    struct raw_imu
    {
        Eigen::Vector3d angular_rate = Eigen::Vector3d::Zero(); // rad/s
        Eigen::Vector3d specific_force = Eigen::Vector3d::Zero(); // m/s²
    };

    struct raw_gnss
    {
        std::uint8_t satellites = 0;
        float hdop = 0.0f;
        float vdop = 0.0f;
    };

    // A navigation record. Accuracies are 1σ, in the value's units and frame.
    struct gnss_imu_record
    {
        Eigen::Vector3d position_wgs84 = Eigen::Vector3d::Zero(); // latitude, longitude (deg), ellipsoidal height (m)
        Eigen::Vector3d position_run = Eigen::Vector3d::Zero(); // run frame
        Eigen::Vector3d velocity = Eigen::Vector3d::Zero(); // m/s, run frame
        Eigen::Quaterniond attitude = Eigen::Quaterniond::Identity(); // body to run frame
        double heading = 0.0; // rad, compass: clockwise from north
        Eigen::Vector3d angular_rate = Eigen::Vector3d::Zero(); // rad/s, body frame
        Eigen::Vector3d specific_force = Eigen::Vector3d::Zero(); // m/s², body frame
        Eigen::Vector3f position_accuracy = Eigen::Vector3f::Zero(); // m, east, north, up
        Eigen::Vector3f velocity_accuracy = Eigen::Vector3f::Zero();
        Eigen::Vector3f attitude_accuracy = Eigen::Vector3f::Zero(); // rad, roll, pitch, yaw
        float heading_accuracy = 0.0f;
        Eigen::Vector3f angular_rate_accuracy = Eigen::Vector3f::Zero();
        Eigen::Vector3f specific_force_accuracy = Eigen::Vector3f::Zero();
        gnss_fix_type fix_type = gnss_fix_type::none;
        std::optional<model::raw_imu> raw_imu;
        std::optional<model::raw_gnss> raw_gnss;
    };

    struct sensor_sample_view
    {
        std::string_view name; // the host setup's name of the sensor
        sensor_kind kind = sensor_kind::lidar;
        std::string_view model; // the World's sensor model
        std::uint64_t step_index = 0;
        std::int64_t capture_time_ns = 0; // always the step's t_k
        std::optional<std::int64_t> capture_end_time_ns; // sweeps and rolling shutters
        pose sensor_pose; // the sensor frame in the run frame
        sample_status status = sample_status::ok;
        std::string_view status_message;

        // Nothing for a sample without data, and for kinds without a view
        std::variant<std::monostate, lidar_points_view, gnss_imu_record> payload;

        // nullptr when the payload isn't of the kind
        const lidar_points_view* lidar() const noexcept
        {
            return std::get_if<lidar_points_view>(&payload);
        }

        const gnss_imu_record* gnss_imu() const noexcept
        {
            return std::get_if<gnss_imu_record>(&payload);
        }
    };
} // namespace avis::driver_host::model

#endif
