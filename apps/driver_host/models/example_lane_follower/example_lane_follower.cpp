// example_lane_follower (docs/design/05a-driver-host.md §7): the reference model. It follows the assigned route with
// pure pursuit and a speed PID, slows down for objects in its path corridor, stops at the route's end, and shows what
// it does with the debug API: layers, signals and events.
//
// The speed is planned: the candidates are constant speeds up to the target, each with the distance it needs to be held
// for the reaction time and then braked to standstill. The cost is how much slower than the target it is, plus a high
// price for every metre that isn't there. Braking for an obstacle then takes the deceleration it needs, since the PID
// alone, which only sees the speed's error, would come too late.

#include "driver_host/model/registry.h"
#include "driver_host/model_library/delayed.h"
#include "driver_host/model_library/kinematic_bicycle.h"
#include "driver_host/model_library/pid.h"
#include "driver_host/model_library/pure_pursuit.h"
#include "driver_host/model_library/route_follower.h"

#include <Eigen/Core>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace avis::driver_host::models::example_lane_follower
{
    namespace
    {
        constexpr std::string_view schema = R"(avis_parameters: 1
fields:
  target_speed: { type: number, default: 8.0, minimum: 0.0, maximum: 40.0, unit: m/s, description: "Cruise speed" }
  lookahead:    { type: number, default: 6.0, minimum: 1.0, unit: m, description: "Pure-pursuit look-ahead distance, at most: 0.75 s of driving, and at least 2.5 m" }
  corridor_margin: { type: number, default: 0.2, minimum: 0.0, unit: m, description: "Room it likes on each side: an object that reaches only this near the vehicle's sides slows it to 2 m/s to pass, one that reaches nearer stops it" }
  objects:      { type: enum, values: [ideal_objects, none], default: ideal_objects }
  pid:
    type: map
    fields:
      kp: { type: number, default: 0.5 }
      ki: { type: number, default: 0.05 }
  ignored_classes: { type: list, items: text, default: [] }
  object_noise:
    type: map
    description: "The noise ideal_objects adds to the objects; all 0 for none"
    fields:
      position: { type: number, default: 0.0, minimum: 0.0, unit: m, description: "1 sigma" }
      yaw: { type: number, default: 0.0, minimum: 0.0, unit: rad, description: "1 sigma" }
      size_bias: { type: number, default: 0.0, minimum: 0.0, unit: m, description: "1 sigma, constant per track" }
      dropout: { type: number, default: 0.0, minimum: 0.0, maximum: 1.0, description: "Probability" }
)";

        // The vehicle: data/vehicles/compact_car_contact.glb
        constexpr model_library::bicycle_parameters car{ .wheelbase = 2.6, .track = 1.5 };
        constexpr double front = 3.5; // m from the rear axle to the bumper
        constexpr double rear = 0.7; // m from the rear axle to the back
        constexpr double half_width = 0.88; // m

        constexpr double least_gap = 3.0; // m to an object when it stands
        constexpr double reaction_time = 1.0; // s
        constexpr double comfortable_deceleration = 2.0; // m/s²
        constexpr double clearance = 3.0; // m: what's that much above or below the route isn't in the way
        constexpr std::size_t candidate_count = 17;
        constexpr double price_per_metre = 100.0; // of distance that's needed and not there, against m/s too slow
        constexpr double reverse_speed = 2.0; // m/s at most, backwards
        constexpr double squeeze_speed = 2.0; // m/s at most, past an object in the corridor's margin
        constexpr double cusp_reach = 1.0; // m: standing this near a cusp, it drives the next leg
        constexpr double standstill = 0.05; // m/s
        constexpr double before_cusp = 1e-6; // m: an arc length just before a cusp, on its leg's last segment
        constexpr double steered = 0.05; // rad: at a cusp, it waits until its steering is this near the command
        constexpr double lookahead_time = 0.75; // s: slower, it looks less far ahead than `lookahead`
        constexpr double least_lookahead = 2.5; // m

        constexpr std::string_view corridor_layer = "planner/corridor";
        constexpr std::string_view lookahead_layer = "planner/lookahead";
        constexpr std::string_view candidates_layer = "planner/candidates";
        constexpr double drawn_above = 0.1; // m over the route

        // To hold a speed for the reaction time and then brake to standstill
        double distance_needed(const double speed) noexcept
        {
            return speed * reaction_time + speed * speed / (2.0 * comfortable_deceleration);
        }

        // A stretch of the route between two cusps (route_follower::cusps), or a cusp and an end: the legs are driven
        // forwards and backwards in turn
        struct leg
        {
            double from = 0.0; // m, arc length
            double to = 0.0;
            bool reverse = false;
            bool cusp = false; // it ends at a cusp, not at the route's end
        };

        // Something on the route to stop behind
        struct obstacle
        {
            double gap = 0.0; // m that the vehicle may still drive if it stands
            double speed = 0.0; // m/s along the route
            std::optional<std::uint64_t> track_id; // an object's

            // What a candidate may need: it brakes too
            double available() const noexcept
            {
                return gap + speed * speed / (2.0 * comfortable_deceleration);
            }

            // To be as slow as it is when the gap is used up, if it keeps its speed
            double deceleration_needed(const double vehicle_speed) const noexcept
            {
                const double closing = vehicle_speed - speed;
                if (closing <= 0.0)
                {
                    return 0.0;
                }
                return gap > 0.0 ? closing * closing / (2.0 * gap) : car.maximum_deceleration;
            }
        };

        // Where an object's box is along the route
        struct place_on_route
        {
            double from = std::numeric_limits<double>::infinity(); // arc length of its nearest corner
            double right = std::numeric_limits<double>::infinity(); // lateral, left positive
            double left = -std::numeric_limits<double>::infinity();
            Eigen::Vector3d direction = Eigen::Vector3d::Zero(); // of the route at `from`
            double height = 0.0; // of the route there
        };

        // Of the corners between `start` and `end`; the last segment goes on beyond the route's end. With `closed`,
        // `end` is just before a cusp, and a corner beyond the leg's last segment isn't on it. nullopt when the whole box
        // is behind `start` or beyond the cusp.
        std::optional<place_on_route> locate(
            const model_library::route_follower& route,
            const double start,
            const double end,
            const bool closed,
            const model::ideal_object& object)
        {
            const std::span<const Eigen::Vector3d> points = route.points();
            const std::span<const double> arc_lengths = route.arc_lengths();
            const std::size_t first = route.segment_at(start);
            const std::size_t last = route.segment_at(end);
            const Eigen::Vector2d along{ std::cos(object.yaw), std::sin(object.yaw) };
            const Eigen::Vector2d across{ -along.y(), along.x() };
            const Eigen::Vector2d half = 0.5 * object.extent.head<2>().cast<double>();

            std::optional<place_on_route> place;
            for (int corner = 0; corner < 4; ++corner)
            {
                const Eigen::Vector2d point = object.centre.head<2>() +
                                              ((corner & 1) != 0 ? half.x() : -half.x()) * along +
                                              ((corner & 2) != 0 ? half.y() : -half.y()) * across;
                double nearest = std::numeric_limits<double>::infinity();
                double arc_length = 0.0;
                double lateral = 0.0;
                std::size_t on = first;
                for (std::size_t segment = first; segment <= last; ++segment)
                {
                    const Eigen::Vector2d begin = points[segment].head<2>();
                    const Eigen::Vector2d line = points[segment + 1].head<2>() - begin;
                    const Eigen::Vector2d offset = point - begin;
                    const double length = arc_lengths[segment + 1] - arc_lengths[segment];
                    const double least =
                        segment == first ? std::max((start - arc_lengths[segment]) / length, 0.0) : 0.0;
                    const double along = offset.dot(line) / line.squaredNorm();
                    if (closed && segment == last && along > 1.0)
                    {
                        continue; // beyond the cusp
                    }
                    double t = std::max(along, least);
                    if (segment + 2 < points.size())
                    {
                        t = std::min(t, 1.0);
                    }
                    const double squared = (offset - t * line).squaredNorm();
                    if (squared < nearest)
                    {
                        nearest = squared;
                        arc_length = arc_lengths[segment] + t * length;
                        lateral = (line.x() * offset.y() - line.y() * offset.x()) / line.norm();
                        on = segment;
                    }
                }
                if (arc_length <= start)
                {
                    continue;
                }
                if (!place)
                {
                    place.emplace();
                }
                place->right = std::min(place->right, lateral);
                place->left = std::max(place->left, lateral);
                if (arc_length < place->from)
                {
                    place->from = arc_length;
                    place->direction = (points[on + 1] - points[on]).normalized();
                    place->height = route.point_at(arc_length).z();
                }
            }
            return place;
        }

        struct speed_candidate
        {
            double speed = 0.0;
            double needed = 0.0; // m
            double cost = 0.0;
        };

        struct speed_plan
        {
            std::array<speed_candidate, candidate_count> candidates; // the fastest first
            std::size_t chosen = 0;

            const speed_candidate& best() const noexcept
            {
                return candidates[chosen];
            }
        };

        // `available`: m until the vehicle has to stand
        speed_plan plan_speed(const double target_speed, const double available) noexcept
        {
            speed_plan plan;
            for (std::size_t i = 0; i < candidate_count; ++i)
            {
                speed_candidate& candidate = plan.candidates[i];
                candidate.speed = target_speed * static_cast<double>(candidate_count - 1 - i) / (candidate_count - 1);
                candidate.needed = distance_needed(candidate.speed);
                candidate.cost =
                    target_speed - candidate.speed + price_per_metre * std::max(candidate.needed - available, 0.0);
                if (candidate.cost < plan.best().cost)
                {
                    plan.chosen = i;
                }
            }
            return plan;
        }

        // object_noise, or none when every value is 0
        std::optional<model::object_noise> noise_of(const model::parameter_node& parameters)
        {
            const model::object_noise noise{
                .position_stddev = static_cast<float>(parameters.number("object_noise.position")),
                .yaw_stddev = static_cast<float>(parameters.number("object_noise.yaw")),
                .dropout_probability = static_cast<float>(parameters.number("object_noise.dropout")),
                .size_bias_stddev = static_cast<float>(parameters.number("object_noise.size_bias")),
            };
            if (noise.position_stddev == 0.0f && noise.yaw_stddev == 0.0f && noise.dropout_probability == 0.0f &&
                noise.size_bias_stddev == 0.0f)
            {
                return std::nullopt;
            }
            return noise;
        }

        class lane_follower final : public model::driving_model
        {
        public:
            lane_follower(model::context& context, const model::parameter_node& parameters) :
                context_{ context },
                target_speed_{ parameters.number("target_speed") },
                lookahead_{ parameters.number("lookahead") },
                corridor_half_width_{ half_width + parameters.number("corridor_margin") },
                sees_objects_{ parameters.text("objects") == "ideal_objects" },
                ignored_names_{ parameters.texts("ignored_classes") },
                object_noise_{ noise_of(parameters) },
                bicycle_{ car },
                speed_control_{ { .kp = parameters.number("pid.kp"),
                                  .ki = parameters.number("pid.ki"),
                                  .minimum = -car.maximum_deceleration,
                                  .maximum = car.maximum_acceleration } },
                command_{ context.actuation_delay_steps(), {} }
            {}

            result<void> reset(const model::vehicle_state& initial) override
            {
                if (auto resolved = resolve_ignored_classes(); !resolved)
                {
                    return resolved;
                }
                const auto assigned = context_.world().route(std::nullopt, false);
                if (!assigned)
                {
                    return std::unexpected{ assigned.error() };
                }
                auto route = model_library::route_follower::create(assigned->points);
                if (!route)
                {
                    return std::unexpected{ route.error() };
                }
                route_ = std::move(*route);
                legs_.clear();
                double from = 0.0;
                bool reverse = false;
                for (const double cusp : route_->cusps())
                {
                    legs_.push_back({ .from = from, .to = cusp, .reverse = reverse, .cusp = true });
                    from = cusp;
                    reverse = !reverse;
                }
                legs_.push_back({ .from = from, .to = route_->length(), .reverse = reverse });
                leg_ = 0;
                steering_ = false;
                bicycle_.reset(initial);
                speed_control_.reset();
                command_.reset({ .steering_angle = initial.steering_angle });
                braking_for_.reset();
                return {};
            }

            result<model::vehicle_state> advance(const model::advance_input& input) override
            {
                if (input.step_index > 0)
                {
                    bicycle_.move(command_.current(), input.delta_time_ns);
                    const auto ground = context_.world().ground(bicycle_.wheel_points());
                    if (!ground)
                    {
                        return std::unexpected{ ground.error() };
                    }
                    bicycle_.settle(*ground);
                }
                return bicycle_.state();
            }

            result<void> observe(const model::observation&) override
            {
                const model::vehicle_state& vehicle = bicycle_.state();
                model_library::route_projection here = project(vehicle);

                // Standing at a cusp: the next leg, the other way
                if (leg_ + 1 < legs_.size() && legs_[leg_].to - here.arc_length < cusp_reach &&
                    std::abs(vehicle.speed) < standstill)
                {
                    ++leg_;
                    speed_control_.reset();
                    steering_ = true;
                    here = project(vehicle);
                }
                const leg& on = legs_[leg_];
                const double sign = on.reverse ? -1.0 : 1.0;
                const double speed = sign * vehicle.speed; // along the leg
                double target_speed = on.reverse ? std::min(target_speed_, reverse_speed) : target_speed_;

                // How far it looks: as far as the target speed needs
                const double look = (on.reverse ? rear : front) + least_gap + distance_needed(target_speed) + 5.0;
                const auto found = find_obstacles(here.arc_length, look, on);
                if (!found)
                {
                    return std::unexpected{ found.error() };
                }
                const std::vector<obstacle>& obstacles = found->obstacles;
                if (found->squeeze)
                {
                    target_speed = std::min(target_speed, squeeze_speed);
                }

                const obstacle& nearest = *std::ranges::min_element(obstacles, {}, &obstacle::available);
                const speed_plan plan = plan_speed(target_speed, nearest.available());

                const double lookahead = std::clamp(lookahead_time * std::abs(speed), least_lookahead, lookahead_);
                const Eigen::Vector3d target = point_on(on, here.arc_length + lookahead);
                const double steering = model_library::pure_pursuit(vehicle.pose, target, car.wheelbase);

                // At a cusp it steers standing, before it drives off
                const double reachable = std::clamp(steering, -car.maximum_steering_angle, car.maximum_steering_angle);
                steering_ = steering_ && std::abs(reachable - vehicle.steering_angle) > steered;
                const double error = plan.best().speed - speed;
                double acceleration = 0.0;
                if (steering_)
                {
                    speed_control_.reset();
                }
                else
                {
                    acceleration = speed_control_.update(error, static_cast<double>(context_.timestep_ns()) * 1e-9);
                }
                if (plan.chosen > 0 && speed > plan.best().speed) // braking: slower, it may drive off towards the gap
                {
                    for (const obstacle& each : obstacles)
                    {
                        acceleration = std::min(acceleration, -each.deceleration_needed(speed));
                    }
                }
                const model_library::bicycle_command command{
                    .steering_angle = steering,
                    .acceleration = sign * acceleration,
                    .reverse_gear = on.reverse,
                };
                command_.push(command);

                tell_braking(nearest, plan, acceleration, speed);
                context_.signals().signal("control.steering", command.steering_angle, "rad");
                context_.signals().signal("control.speed_error", error, "m/s");
                context_.signals().signal("planner.cost", plan.best().cost);
                draw(vehicle, here.arc_length, look, target, plan, nearest.available(), on);
                return {};
            }

        private:
            result<void> resolve_ignored_classes()
            {
                ignored_.fill(false);
                if (ignored_names_.empty())
                {
                    return {};
                }
                const auto world = context_.world().world_info();
                if (!world)
                {
                    return std::unexpected{ world.error() };
                }
                for (const std::string& name : ignored_names_)
                {
                    const auto found = std::ranges::find(world->classes, name, &model::world_class::name);
                    if (found == world->classes.end())
                    {
                        return std::unexpected{ make_error(
                            generic_error_kind::invalid_configuration,
                            std::format("ignored_classes: the world has no class '{}'", name)) };
                    }
                    ignored_[found->id] = true;
                }
                return {};
            }

            // The vehicle's projection, on the leg it drives
            model_library::route_projection project(const model::vehicle_state& vehicle)
            {
                const leg& on = legs_[leg_];
                return route_->project(vehicle.pose, { .from = on.from, .to = on.to, .backwards = on.reverse });
            }

            // The route's point at an arc length; beyond a cusp, on the line of the leg's last segment
            Eigen::Vector3d point_on(const leg& on, const double arc_length) const
            {
                if (!on.cusp || arc_length <= on.to)
                {
                    return route_->point_at(arc_length);
                }
                const std::size_t last = route_->segment_at(on.to - before_cusp);
                const Eigen::Vector3d along = (route_->points()[last + 1] - route_->points()[last]).normalized();
                return route_->point_at(on.to) + (arc_length - on.to) * along;
            }

            struct in_the_way
            {
                std::vector<obstacle> obstacles; // the leg's end, and the objects to stop behind
                bool squeeze = false; // an object reaches into the corridor's margin only
            };

            // The leg's end, and the objects in the corridor up to it
            result<in_the_way> find_obstacles(const double arc_length, const double look, const leg& on)
            {
                in_the_way found{ .obstacles = { { .gap = on.to - arc_length } } };
                if (!sees_objects_)
                {
                    return found;
                }
                const bool closed = on.cusp && arc_length + look >= on.to - before_cusp;
                const double end = closed ? on.to - before_cusp : arc_length + look;
                const double ahead = on.reverse ? rear : front;
                const auto objects = context_.privileged().ideal_objects(
                    { .range = static_cast<float>(look), .frame = model::object_frame::run, .noise = object_noise_ });
                if (!objects)
                {
                    return std::unexpected{ objects.error() };
                }
                for (const model::ideal_object& object : objects->objects)
                {
                    if (ignored_[object.class_id])
                    {
                        continue;
                    }
                    const auto place = locate(*route_, arc_length, end, closed, object);
                    if (!place || place->right > corridor_half_width_ || place->left < -corridor_half_width_ ||
                        std::abs(object.centre.z() - place->height) > 0.5 * object.extent.z() + clearance)
                    {
                        continue;
                    }
                    if (place->right > half_width || place->left < -half_width)
                    {
                        found.squeeze = true; // it passes, slowly
                        continue;
                    }
                    found.obstacles.push_back(
                        { .gap = place->from - arc_length - ahead - least_gap,
                          .speed = std::max(object.velocity.cast<double>().dot(place->direction), 0.0),
                          .track_id = object.track_id });
                }
                return found;
            }

            // Once per object; the acceleration and the speed along the leg
            void tell_braking(
                const obstacle& nearest, const speed_plan& plan, const double acceleration, const double speed)
            {
                if (plan.chosen == 0 || !nearest.track_id)
                {
                    braking_for_.reset();
                    return;
                }
                if (braking_for_ != nearest.track_id && acceleration < 0.0 && speed > 0.0)
                {
                    braking_for_ = nearest.track_id;
                    context_.events().event(
                        "brakes_for_object",
                        std::format(
                            "object {}, {:.1f} m ahead, at {:.1f} m/s",
                            *nearest.track_id,
                            nearest.gap + least_gap,
                            nearest.speed));
                }
            }

            // The leg from one arc length to another, `lateral` to its left
            std::vector<Eigen::Vector3d>
                line_along(const leg& on, const double from, const double to, const double lateral) const
            {
                std::vector<Eigen::Vector3d> line;
                const auto count = std::max(static_cast<int>(std::ceil(to - from)), 1); // a metre each, or less
                for (int i = 0; i <= count; ++i)
                {
                    const double at = from + (to - from) * i / count;
                    const std::size_t segment = route_->segment_at(on.cusp ? std::min(at, on.to - before_cusp) : at);
                    const Eigen::Vector3d along = route_->points()[segment + 1] - route_->points()[segment];
                    const Eigen::Vector2d left = Eigen::Vector2d{ -along.y(), along.x() }.normalized();
                    line.push_back(
                        point_on(on, at) + Eigen::Vector3d{ lateral * left.x(), lateral * left.y(), drawn_above });
                }
                return line;
            }

            void draw(
                const model::vehicle_state& vehicle,
                const double arc_length,
                const double look,
                const Eigen::Vector3d& target,
                const speed_plan& plan,
                const double available,
                const leg& on)
            {
                model::debug_draw& debug = context_.debug();
                const double ahead = on.reverse ? rear : front;
                const double end = std::min(arc_length + look, std::max(on.to, arc_length + ahead));
                if (debug.enabled(corridor_layer))
                {
                    const model::draw_style style{ .color = { 90, 170, 255, 255 } };
                    debug.polyline(corridor_layer, line_along(on, arc_length, end, corridor_half_width_), style);
                    debug.polyline(corridor_layer, line_along(on, arc_length, end, -corridor_half_width_), style);
                }
                if (debug.enabled(lookahead_layer))
                {
                    const Eigen::Vector3d above{ 0.0, 0.0, drawn_above };
                    const model::color color{ 255, 200, 0, 255 };
                    debug.line(lookahead_layer, vehicle.pose.position + above, target + above, { .color = color });
                    debug.points(
                        lookahead_layer,
                        std::array{ Eigen::Vector3d{ target + above } },
                        { .color = color, .size = 0.3f });
                }
                if (debug.enabled(candidates_layer))
                {
                    // Side by side, each as far as it needs: the slowest on the right
                    for (std::size_t i = 0; i < candidate_count; ++i)
                    {
                        const speed_candidate& candidate = plan.candidates[i];
                        const double lateral =
                            half_width * (1.0 - 2.0 * static_cast<double>(i) / (candidate_count - 1));
                        const model::color color = i == plan.chosen              ? model::color{ 255, 255, 255, 255 } :
                                                   candidate.needed <= available ? model::color{ 60, 200, 80, 255 } :
                                                                                   model::color{ 230, 60, 50, 255 };
                        debug.polyline(
                            candidates_layer,
                            line_along(on, arc_length + ahead, arc_length + ahead + candidate.needed, lateral),
                            { .color = color, .size = i == plan.chosen ? 4.0f : 2.0f });
                    }
                }
            }

            model::context& context_;
            double target_speed_;
            double lookahead_;
            double corridor_half_width_; // m
            bool sees_objects_;
            std::vector<std::string> ignored_names_;
            std::optional<model::object_noise> object_noise_; // absent: none
            std::array<bool, 256> ignored_{}; // by class

            std::optional<model_library::route_follower> route_;
            std::vector<leg> legs_; // at least one
            std::size_t leg_ = 0; // the one it drives
            bool steering_ = false; // standing at a cusp until its steering is the next leg's
            model_library::kinematic_bicycle bicycle_;
            model_library::pid speed_control_;
            model_library::delayed<model_library::bicycle_command> command_;
            std::optional<std::uint64_t> braking_for_; // the object it last told about
        };

        std::unique_ptr<model::driving_model> create(model::context& context, const model::parameter_node& parameters)
        {
            return std::make_unique<lane_follower>(context, parameters);
        }

        constexpr model::model_info info{
            .name = "example_lane_follower",
            .version = "1.0.0",
            .description = "Follows the assigned route and brakes for objects in its way: the reference model",
            .parameters_schema = schema,
            .create = create,
        };
        AVIS_REGISTER_MODEL(info);
    } // namespace
} // namespace avis::driver_host::models::example_lane_follower
