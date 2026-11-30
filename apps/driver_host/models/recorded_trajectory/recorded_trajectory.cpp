// recorded_trajectory (docs/design/05a-driver-host.md §7): reports the recording's poses, exactly, so the World may
// serve recorded frames (05 §8.4) and the recording's lidar can be compared with the mesh's. It decides nothing.
//
// Step 0 is the spawn, as for every model; from step 1 on the poses are the recording's. Before its first pose and
// after its last one the vehicle stands there.

#include "driver_host/model/registry.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <cstdint>
#include <format>
#include <iterator>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::driver_host::models::recorded_trajectory
{
    namespace
    {
        constexpr std::string_view route_name = "recorded_drive";

        // A spawn farther from the recorded pose is a jump. What a step 0 may differ from the spawn (02a §3.2).
        constexpr double same_position_m = 1e-3;
        constexpr double same_orientation_rad = 1e-3;

        // Interpolated as the World does it (04 §4.5)
        model::pose pose_at(const std::vector<model::timed_pose>& poses, const std::int64_t time_ns)
        {
            const auto after = std::ranges::upper_bound(poses, time_ns, {}, &model::timed_pose::time_ns);
            if (after == poses.begin())
            {
                return poses.front().pose;
            }
            const auto before = std::prev(after);
            if (after == poses.end() || before->time_ns == time_ns)
            {
                return before->pose;
            }
            const double share =
                static_cast<double>(time_ns - before->time_ns) / static_cast<double>(after->time_ns - before->time_ns);
            return { .position = before->pose.position + share * (after->pose.position - before->pose.position),
                     .orientation = before->pose.orientation.slerp(share, after->pose.orientation).normalized() };
        }

        struct velocities
        {
            Eigen::Vector3d linear = Eigen::Vector3d::Zero(); // run frame
            Eigen::Vector3d angular = Eigen::Vector3d::Zero(); // vehicle frame
            bool known = false; // false outside the recording
        };

        // Over the interval before time_ns, as far as it's recorded
        velocities velocities_at(
            const std::vector<model::timed_pose>& poses, const std::int64_t time_ns, const std::int64_t interval_ns)
        {
            const std::int64_t from_ns = std::max(time_ns - interval_ns, poses.front().time_ns);
            if (time_ns <= from_ns || time_ns > poses.back().time_ns)
            {
                return {};
            }
            const double seconds = static_cast<double>(time_ns - from_ns) * 1e-9;
            const model::pose from = pose_at(poses, from_ns);
            const model::pose to = pose_at(poses, time_ns);
            const Eigen::AngleAxisd turn{ from.orientation.conjugate() * to.orientation };
            return { .linear = (to.position - from.position) / seconds,
                     .angular = turn.angle() / seconds * turn.axis(),
                     .known = true };
        }

        class trajectory final : public model::driving_model
        {
        public:
            explicit trajectory(model::context& context) : world_{ context.world() } {}

            result<void> reset(const model::vehicle_state& initial) override
            {
                auto route = world_.route(route_name, true);
                if (!route)
                {
                    return std::unexpected{ route.error() };
                }
                if (route->poses.empty())
                {
                    return std::unexpected{ make_error(
                        generic_error_kind::invalid_configuration,
                        std::format("the route '{}' has no recorded poses", route_name)) };
                }
                poses_ = std::move(route->poses);
                state_ = initial;
                return {};
            }

            result<model::vehicle_state> advance(const model::advance_input& input) override
            {
                if (input.step_index == 0)
                {
                    return state_;
                }
                const std::int64_t before_ns = input.time_ns - input.delta_time_ns;
                const velocities now = velocities_at(poses_, input.time_ns, input.delta_time_ns);
                const velocities before = velocities_at(poses_, before_ns, input.delta_time_ns);

                model::vehicle_state state{ .time_ns = input.time_ns, .pose = pose_at(poses_, input.time_ns) };
                const Eigen::Quaterniond to_vehicle = state.pose.orientation.conjugate();
                state.linear_velocity = to_vehicle * now.linear;
                state.angular_velocity = now.angular;
                if (now.known && before.known)
                {
                    const double seconds = static_cast<double>(input.delta_time_ns) * 1e-9;
                    state.acceleration = to_vehicle * ((now.linear - before.linear) / seconds);
                }
                state.speed = state.linear_velocity.x();
                if (input.step_index == 1)
                {
                    // From a spawn that isn't on the recording, to it
                    const model::pose recorded = pose_at(poses_, before_ns);
                    state.discontinuity =
                        (recorded.position - state_.pose.position).norm() > same_position_m ||
                        recorded.orientation.angularDistance(state_.pose.orientation) > same_orientation_rad;
                }
                state_ = state;
                return state_;
            }

            result<void> observe(const model::observation&) override
            {
                return {};
            }

        private:
            model::world_services& world_;
            std::vector<model::timed_pose> poses_; // by time
            model::vehicle_state state_;
        };

        std::unique_ptr<model::driving_model> create(model::context& context, const model::parameter_node&)
        {
            return std::make_unique<trajectory>(context);
        }

        constexpr model::model_info info{
            .name = "recorded_trajectory",
            .version = "1.0.0",
            .description = "Reports the recorded drive's poses, for checks against the recording",
            .parameters_schema = {},
            .create = create,
        };
        AVIS_REGISTER_MODEL(info);
    } // namespace
} // namespace avis::driver_host::models::recorded_trajectory
