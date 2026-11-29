#ifndef AVIS_DRIVER_HOST_MODEL_TYPES_H
#define AVIS_DRIVER_HOST_MODEL_TYPES_H

// The value types a driving model works with (docs/design/05a-driver-host.md §2). They're the model interface's own:
// the host converts them from and to the protocol, so a model includes no network header and the protocol can change
// without touching models.
//
// The run frame is ENU at the run's anchor (geo::run_frame): x east, y north, z up, metres. The vehicle frame is at the
// rear axle's centre on the ground: x forward, y left, z up.

#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace avis::driver_host::model
{
    using run_frame = geo::run_frame;

    // An entity of the scene, whoever created it: opaque, unique within a run
    using entity_id = std::uint64_t;

    inline constexpr entity_id no_entity = 0;

    // A frame's pose in the run frame, unless said otherwise. The host sends the orientation in single precision.
    struct pose
    {
        Eigen::Vector3d position = Eigen::Vector3d::Zero();
        Eigen::Quaterniond orientation = Eigen::Quaterniond::Identity(); // unit

        bool operator==(const pose& other) const noexcept
        {
            return position == other.position && orientation.coeffs() == other.orientation.coeffs();
        }
    };

    // sRGB
    struct color
    {
        std::uint8_t r = 255;
        std::uint8_t g = 255;
        std::uint8_t b = 255;
        std::uint8_t a = 255;

        bool operator==(const color&) const = default;
    };

    // The vehicle at one time (02a §3.2)
    struct vehicle_state
    {
        std::int64_t time_ns = 0; // in advance: exactly the step's t_k
        model::pose pose; // the vehicle frame
        Eigen::Vector3d linear_velocity = Eigen::Vector3d::Zero(); // m/s, vehicle frame
        Eigen::Vector3d angular_velocity = Eigen::Vector3d::Zero(); // rad/s, vehicle frame
        Eigen::Vector3d acceleration = Eigen::Vector3d::Zero(); // m/s², vehicle frame
        double speed = 0.0; // m/s, signed
        double steering_angle = 0.0; // rad, road-wheel angle; 0 for models without one
        bool discontinuity = false; // pose is a jump, not motion since the previous step

        bool operator==(const vehicle_state& other) const noexcept
        {
            return time_ns == other.time_ns && pose == other.pose && linear_velocity == other.linear_velocity &&
                   angular_velocity == other.angular_velocity && acceleration == other.acceleration &&
                   speed == other.speed && steering_angle == other.steering_angle &&
                   discontinuity == other.discontinuity;
        }
    };

    enum class contact_type : std::uint8_t
    {
        obstacle,
        kerb,
        actor,
        vehicle
    };

    // One of the vehicle's contacts at the step's time (02a §3.3)
    struct contact
    {
        entity_id other = no_entity; // no_entity for the world's mesh
        contact_type type = contact_type::obstacle;
        float depth = 0.0f; // m
        Eigen::Vector3f point = Eigen::Vector3f::Zero(); // vehicle frame
    };

    // --- Sensors (02a §4) ---

    enum class sensor_kind : std::uint8_t
    {
        camera,
        lidar,
        gnss_imu
    };

    std::string_view to_string(sensor_kind kind) noexcept;

    // What a sensor's mount is relative to
    enum class pose_binding : std::uint8_t
    {
        vehicle, // the model's own vehicle
        world // a fixed run-frame pose
    };

    enum class camera_model : std::uint8_t
    {
        pinhole, // with Brown–Conrady distortion
        mei // the unified omnidirectional model
    };

    // The calibration a camera uses: intrinsics in pixels for the image size
    struct camera_calibration
    {
        camera_model model = camera_model::pinhole;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        double fx = 0.0;
        double fy = 0.0;
        double cx = 0.0;
        double cy = 0.0;
        double xi = 0.0; // mei: the mirror parameter; 0 for pinhole
        double k1 = 0.0; // radial
        double k2 = 0.0;
        double k3 = 0.0; // pinhole only
        double p1 = 0.0; // tangential
        double p2 = 0.0;

        bool operator==(const camera_calibration&) const = default;
    };

    // One of the host setup's sensors, as the World delivers it (02a §4.5)
    struct sensor_info
    {
        std::string name; // the host setup's name for it
        sensor_kind kind = sensor_kind::lidar;
        std::string model; // the World's sensor model
        pose_binding binding = pose_binding::vehicle;
        pose mount; // relative to the binding's target
        std::string effective_parameters; // YAML text: rate_hz, phase_ns, parameters (parameter_node::parse reads it)
        std::optional<camera_calibration> calibration; // cameras
    };
} // namespace avis::driver_host::model

#endif
