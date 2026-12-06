#ifndef AVIS_DRIVER_HOST_MODEL_LIBRARY_KINEMATIC_BICYCLE_H
#define AVIS_DRIVER_HOST_MODEL_LIBRARY_KINEMATIC_BICYCLE_H

// A kinematic bicycle (docs/design/05a-driver-host.md §5.4, D-211): it moves a vehicle whose rear axle doesn't slip,
// and puts it on the ground. No forces, suspension or friction. A model's advance k ≥ 1:
//
//     bicycle.move(command, input.delta_time_ns);
//     auto ground = context.world().ground(bicycle.wheel_points());
//     bicycle.settle(*ground);
//     return bicycle.state();
//
// and its advance 0 returns state() as reset() got it.

#include "driver_host/model/types.h"
#include "driver_host/model/world_services.h"

#include <Eigen/Core>

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace avis::driver_host::model_library
{
    struct bicycle_parameters
    {
        double wheelbase = 2.7; // m, positive
        double track = 1.6; // m, between a left and a right wheel, positive
        double maximum_steering_angle = 0.6; // rad, below π/2
        double maximum_steering_rate = 0.8; // rad/s
        double maximum_acceleration = 3.0; // m/s²
        double maximum_deceleration = 8.0; // m/s², positive
        bool reverse = false; // whether an acceleration may take it below standstill
    };

    // Held over the step; limited by the parameters
    struct bicycle_command
    {
        double steering_angle = 0.0; // rad, the road-wheel angle to steer to, left positive
        double acceleration = 0.0; // m/s², along the vehicle's x axis
        // The reverse gear: without `reverse`, the speed stays at or below standstill, and a positive acceleration
        // brakes it to standstill; in the forward gear it stays at or above
        bool reverse_gear = false;
    };

    class kinematic_bicycle
    {
    public:
        enum wheel : std::uint8_t
        {
            front_left,
            front_right,
            rear_left,
            rear_right
        };

        using wheel_array = std::array<Eigen::Vector3d, 4>; // by `wheel`

        explicit kinematic_bicycle(const bicycle_parameters& parameters) noexcept : parameters_{ parameters } {}

        // To a state, as it is; its speed and steering angle go on from there
        void reset(const model::vehicle_state& state) noexcept;

        // Moves over the interval: the steering goes to the command's angle at its rate, the speed changes by the
        // acceleration and stops at standstill (without `reverse`, from either side as the gear has it), and the
        // vehicle keeps its tilt
        void move(const bicycle_command& command, std::int64_t delta_time_ns) noexcept;

        // Where the wheels touch the ground: to ask `ground` about
        wheel_array wheel_points() const noexcept;

        // Puts the vehicle on the ground under wheel_points(): its height is the rear wheels', its pitch and roll
        // follow the axles' and the sides' mean heights, and its heading stays. A wheel without ground keeps its
        // height. Extra samples are ignored, missing ones are no ground.
        void settle(std::span<const std::optional<model::ground_sample>> ground) noexcept;

        // At the end of the last move. The velocities are the rear axle's, and the rotation is the yaw rate's: pitch
        // and roll rates, and what the ground's profile adds, aren't reported.
        const model::vehicle_state& state() const noexcept
        {
            return state_;
        }

        const bicycle_parameters& parameters() const noexcept
        {
            return parameters_;
        }

    private:
        bicycle_parameters parameters_;
        model::vehicle_state state_;
        double heading_ = 0.0; // rad, of the x axis in the run frame's xy plane
    };
} // namespace avis::driver_host::model_library

#endif
