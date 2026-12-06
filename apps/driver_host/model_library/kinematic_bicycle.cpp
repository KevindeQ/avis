#include "driver_host/model_library/kinematic_bicycle.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>

namespace avis::driver_host::model_library
{
    namespace
    {
        // The steering's change within a step is integrated in pieces of at most this; each is a circle's arc
        constexpr std::int64_t piece_ns = 5'000'000;

        // sin(x) / x
        double sinc(const double x) noexcept
        {
            return std::abs(x) < 1e-6 ? 1.0 - x * x / 6.0 : std::sin(x) / x;
        }
    } // namespace

    void kinematic_bicycle::reset(const model::vehicle_state& state) noexcept
    {
        state_ = state;
        const Eigen::Vector3d forward = state.pose.orientation * Eigen::Vector3d::UnitX();
        heading_ = std::atan2(forward.y(), forward.x());
    }

    void kinematic_bicycle::move(const bicycle_command& command, const std::int64_t delta_time_ns) noexcept
    {
        state_.time_ns += delta_time_ns;
        state_.discontinuity = false;
        const double direction = command.reverse_gear ? -1.0 : 1.0; // of travel, in the gear
        const double wanted = direction * std::clamp(direction * command.acceleration,
                                                     -parameters_.maximum_deceleration,
                                                     parameters_.maximum_acceleration);
        const double steering_target =
            std::clamp(command.steering_angle, -parameters_.maximum_steering_angle, parameters_.maximum_steering_angle);
        const Eigen::Vector3d forward = state_.pose.orientation * Eigen::Vector3d::UnitX();
        const double level = forward.head<2>().norm(); // how much of a distance along the vehicle is horizontal

        double speed = parameters_.reverse ? state_.speed : direction * std::max(direction * state_.speed, 0.0);
        double steering = state_.steering_angle;
        double acceleration = 0.0;
        Eigen::Vector3d& position = state_.pose.position;
        const double heading_before = heading_;

        const auto pieces = std::max<std::int64_t>((delta_time_ns + piece_ns - 1) / piece_ns, 1);
        const double seconds = static_cast<double>(delta_time_ns) * 1e-9 / static_cast<double>(pieces);
        for (std::int64_t piece = 0; piece < pieces; ++piece)
        {
            // The steering at the piece's middle, reached at its rate
            const double reach = parameters_.maximum_steering_rate * seconds;
            const double turned = std::clamp(steering_target - steering, -reach, reach);
            const double curvature = std::tan(steering + 0.5 * turned) / parameters_.wheelbase;
            steering += turned;

            // Braking ends at standstill
            double distance = speed * seconds + 0.5 * wanted * seconds * seconds;
            acceleration = wanted;
            if (!parameters_.reverse && direction * (speed + wanted * seconds) < 0.0)
            {
                distance = -0.5 * speed * speed / wanted;
                acceleration = 0.0;
                speed = 0.0;
            }
            else
            {
                speed += wanted * seconds;
            }

            // Along an arc: its chord points to its middle's heading
            const double angle = curvature * distance;
            const double chord = distance * sinc(0.5 * angle) * level;
            const double middle = heading_ + 0.5 * angle;
            position.x() += chord * std::cos(middle);
            position.y() += chord * std::sin(middle);
            heading_ += angle;
        }

        // Turned about the vertical, with the tilt it had
        state_.pose.orientation =
            (Eigen::Quaterniond{ Eigen::AngleAxisd{ heading_ - heading_before, Eigen::Vector3d::UnitZ() } } *
             state_.pose.orientation)
                .normalized();
        const double yaw_rate = speed * std::tan(steering) / parameters_.wheelbase;
        state_.speed = speed;
        state_.steering_angle = steering;
        state_.linear_velocity = { speed, 0.0, 0.0 };
        state_.angular_velocity = { 0.0, 0.0, yaw_rate };
        state_.acceleration = { acceleration, speed * yaw_rate, 0.0 };
    }

    kinematic_bicycle::wheel_array kinematic_bicycle::wheel_points() const noexcept
    {
        const double half = 0.5 * parameters_.track;
        wheel_array points{ Eigen::Vector3d{ parameters_.wheelbase, half, 0.0 },
                            Eigen::Vector3d{ parameters_.wheelbase, -half, 0.0 },
                            Eigen::Vector3d{ 0.0, half, 0.0 },
                            Eigen::Vector3d{ 0.0, -half, 0.0 } };
        for (Eigen::Vector3d& point : points)
        {
            point = state_.pose.position + state_.pose.orientation * point;
        }
        return points;
    }

    void kinematic_bicycle::settle(const std::span<const std::optional<model::ground_sample>> ground) noexcept
    {
        wheel_array wheels = wheel_points();
        for (std::size_t i = 0; i < std::min(wheels.size(), ground.size()); ++i)
        {
            if (ground[i])
            {
                wheels[i].z() = ground[i]->height;
            }
        }
        const double front = 0.5 * (wheels[front_left].z() + wheels[front_right].z());
        const double rear = 0.5 * (wheels[rear_left].z() + wheels[rear_right].z());
        const double pitch = std::atan2(
            front - rear,
            (wheels[front_left] + wheels[front_right] - wheels[rear_left] - wheels[rear_right]).head<2>().norm() * 0.5);
        const Eigen::Vector3d forward{ std::cos(pitch) * std::cos(heading_),
                                       std::cos(pitch) * std::sin(heading_),
                                       std::sin(pitch) };
        const Eigen::Vector3d left = wheels[front_left] + wheels[rear_left] - wheels[front_right] - wheels[rear_right];
        Eigen::Vector3d up = forward.cross(left);
        if (!(up.z() > 0.0))
        {
            return; // not a ground a vehicle stands on
        }
        up.normalize();
        Eigen::Matrix3d axes;
        axes.col(0) = forward;
        axes.col(1) = up.cross(forward);
        axes.col(2) = up;
        state_.pose.orientation = Eigen::Quaterniond{ axes }.normalized();
        state_.pose.position.z() = rear;
    }
} // namespace avis::driver_host::model_library
