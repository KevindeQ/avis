#include "avis/network/protocol/world_host/vehicle_report.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <format>

namespace avis::network::protocol::world_host
{
    namespace
    {
        bool finite(const Eigen::Vector3d& v) noexcept
        {
            return v.allFinite();
        }

        // The first field that isn't finite, or nullptr
        const char* not_finite(const protocol::vehicle_state& s) noexcept
        {
            if (!finite(s.pose.position))
            {
                return "pose.position";
            }
            if (!s.pose.orientation.coeffs().allFinite())
            {
                return "pose.orientation";
            }
            if (!finite(s.linear_velocity))
            {
                return "linear_velocity";
            }
            if (!finite(s.angular_velocity))
            {
                return "angular_velocity";
            }
            if (!finite(s.acceleration))
            {
                return "acceleration";
            }
            if (!std::isfinite(s.speed))
            {
                return "speed";
            }
            if (!std::isfinite(s.steering_angle))
            {
                return "steering_angle";
            }
            return nullptr;
        }

        double speed_of(const protocol::vehicle_state& s) noexcept
        {
            return std::max(s.linear_velocity.norm(), std::abs(s.speed));
        }
    } // namespace

    std::optional<std::string>
        check_vehicle_report(const protocol::vehicle_state& report, const report_expectation& expected)
    {
        if (const char* field = not_finite(report))
        {
            return std::format("the vehicle state's {} isn't finite", field);
        }
        const double norm = report.pose.orientation.cast<double>().norm();
        if (std::abs(norm - 1.0) > unit_quaternion_tolerance)
        {
            return std::format("the orientation isn't a unit quaternion: its norm is {:.9f}", norm);
        }
        if (report.simulation_time_ns != expected.simulation_time_ns)
        {
            return std::format(
                "the vehicle state is at {} ns, not at t_{} = {} ns",
                report.simulation_time_ns,
                expected.step_index,
                expected.simulation_time_ns);
        }

        const double moved = (report.pose.position - expected.previous.pose.position).norm();
        if (expected.step_index == 0)
        {
            const double turned = report.pose.orientation.cast<double>().angularDistance(
                expected.previous.pose.orientation.cast<double>());
            if (moved > initial_position_tolerance_m || turned > initial_orientation_tolerance_rad)
            {
                return std::format(
                    "step 0's pose isn't the initial state given at load: {:.3f} m and {:.4f} rad from it",
                    moved,
                    turned);
            }
            return std::nullopt;
        }
        if (report.discontinuity)
        {
            return std::nullopt;
        }
        const double dt = static_cast<double>(expected.delta_time_ns) * 1e-9;
        const double travel = std::max(speed_of(report), speed_of(expected.previous)) * dt;
        const double allowed = travel + std::max(minimum_jump_tolerance_m, 3.0 * travel);
        if (moved > allowed)
        {
            return std::format(
                "the vehicle jumped {:.3f} m in one step, more than the {:.3f} m its speed allows, without "
                "discontinuity",
                moved,
                allowed);
        }
        return std::nullopt;
    }
} // namespace avis::network::protocol::world_host
