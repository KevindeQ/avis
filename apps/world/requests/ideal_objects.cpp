#include "world/requests/ideal_objects.h"

#include "world/actors.h"
#include "world/gaussian.h"
#include "world/geometry/two_level_bvh.h"
#include "world/visibility.h"

#include "avis/simulation/random.h"
#include "avis/world_asset/class_table.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <format>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        constexpr double sample_extent = 0.9; // of the box
        constexpr double arrival_tolerance_m = 1e-3;

        geo::rigid_transform to_transform(const protocol::pose& pose)
        {
            return { .translation = pose.position, .rotation = pose.orientation.cast<double>().normalized() };
        }

        // An object in the run frame
        struct object
        {
            protocol::entity_id entity = protocol::no_entity;
            world_asset::class_id class_id = 0;
            geo::rigid_transform box; // its centre and axes
            Eigen::Vector3f extent = Eigen::Vector3f::Zero();
            Eigen::Vector3d velocity = Eigen::Vector3d::Zero();
            Eigen::Vector3d acceleration = Eigen::Vector3d::Zero();
            wh::object_origin origin = wh::object_origin::recorded_actor;
        };

        // The actors in entity order, then the vehicles the host's group sees in host-index order
        std::vector<object> objects_for(const run_view& view, const std::size_t host_index, const composed_state& state)
        {
            std::vector<object> objects;
            const std::span<const world_actor> actors = view.run->actors.actors();
            for (const actor_state& present : state.actors)
            {
                const world_actor& actor = actors[present.actor];
                const actor_motion motion = motion_of(actor, state.simulation_time_ns);
                objects.push_back(
                    { .entity = actor.entity,
                      .class_id = actor.actor_class,
                      .box = present.pose,
                      .extent = actor.extent,
                      .velocity = motion.velocity,
                      .acceleration = motion.acceleration,
                      .origin = actor.origin == actor_origin::recorded ? wh::object_origin::recorded_actor :
                                                                         wh::object_origin::stationary_actor });
            }
            const world_asset::class_info* car = world_asset::avis_class_table().find("car");
            for (std::size_t i = 0; i < state.vehicles.size(); ++i)
            {
                const composed_vehicle& vehicle = state.vehicles[i];
                if (i == host_index || !sees(state.vehicles[host_index].group, vehicle.group) || !view.vehicles[i])
                {
                    continue;
                }
                const scene::aabb& bounds = view.vehicles[i]->contact_mesh.bounds;
                const Eigen::Vector3d centre = 0.5 * (bounds.minimum + bounds.maximum).cast<double>();
                const geo::rigid_transform pose = to_transform(vehicle.state.pose);
                objects.push_back(
                    { .entity = vehicle.entity,
                      .class_id = car != nullptr ? car->id : world_asset::class_id{ 0 },
                      .box = { .translation = pose.apply(centre), .rotation = pose.rotation },
                      .extent = bounds.maximum - bounds.minimum,
                      // At the box's centre; the acceleration is the vehicle origin's
                      .velocity = pose.rotation *
                                  (vehicle.state.linear_velocity + vehicle.state.angular_velocity.cross(centre)),
                      .acceleration = pose.rotation * vehicle.state.acceleration,
                      .origin = wh::object_origin::hosted_vehicle });
            }
            return objects;
        }

        // The share of the box's sample points that rays from the origin arrive at
        double visible_share(
            const object& target,
            const Eigen::Vector3d& origin,
            const geometry::two_level_bvh& bvh,
            const geometry::ray_filter& filter)
        {
            std::size_t arrived = 0;
            std::size_t count = 0;
            const Eigen::Vector3d half = 0.5 * sample_extent * target.extent.cast<double>();
            for (int x = -1; x <= 1; ++x)
            {
                for (int y = -1; y <= 1; ++y)
                {
                    for (int z = -1; z <= 1; ++z)
                    {
                        if (x == 0 && y == 0 && z == 0)
                        {
                            continue;
                        }
                        ++count;
                        const Eigen::Vector3d point =
                            target.box.apply(half.cwiseProduct(Eigen::Vector3i{ x, y, z }.cast<double>()));
                        const Eigen::Vector3d towards = point - origin;
                        const double distance = towards.norm();
                        if (distance <= arrival_tolerance_m)
                        {
                            ++arrived;
                            continue;
                        }
                        const auto hit = bvh.intersect(
                            { .origin = origin, .direction = towards / distance, .t_min = 0.0, .t_max = distance },
                            filter);
                        if (!hit || hit->hit.distance >= distance - arrival_tolerance_m ||
                            bvh.instances()[hit->instance].entity == target.entity)
                        {
                            ++arrived;
                        }
                    }
                }
            }
            return static_cast<double>(arrived) / static_cast<double>(count);
        }

        bool is_amount(const float value)
        {
            return std::isfinite(value) && value >= 0.0F;
        }

        std::optional<protocol::diagnostic> problem_of(const wh::ideal_objects_request& request)
        {
            if (request.origin &&
                (!request.origin->position.allFinite() || !request.origin->orientation.coeffs().allFinite()))
            {
                return request_diagnostic("origin", "must be a finite pose");
            }
            if (request.range && !is_amount(*request.range))
            {
                return request_diagnostic("range", "must be a distance");
            }
            if (!std::isfinite(request.min_visible) || request.min_visible < 0.0F || request.min_visible > 1.0F)
            {
                return request_diagnostic("min_visible", "must be between 0 and 1");
            }
            if (request.noise &&
                (!is_amount(request.noise->position_stddev) || !is_amount(request.noise->yaw_stddev) ||
                 !is_amount(request.noise->size_bias_stddev) || !is_amount(request.noise->dropout_probability) ||
                 request.noise->dropout_probability > 1.0F))
            {
                return request_diagnostic(
                    "noise", "every deviation must be finite and not negative, the dropout probability at most 1");
            }
            return std::nullopt;
        }

        // Adds the noise to the object; false when it drops out
        bool add_noise(
            wh::ideal_object& object,
            const wh::object_noise& noise,
            const std::uint64_t host_seed,
            const std::uint64_t answer_seed)
        {
            gaussian values{ simulation::mix_seed(answer_seed, object.track_id) };
            const bool dropped = values.uniform() < static_cast<double>(noise.dropout_probability);
            object.centre += static_cast<double>(noise.position_stddev) * values.vector();
            object.yaw = static_cast<float>(std::remainder(
                static_cast<double>(object.yaw) + static_cast<double>(noise.yaw_stddev) * values.value(),
                2.0 * std::numbers::pi));
            gaussian track{ simulation::mix_seed(
                simulation::sensor_seed(host_seed, "ideal_objects.size_bias"), object.track_id) };
            object.extent += noise.size_bias_stddev * track.vector().cast<float>();
            object.extent = object.extent.cwiseMax(0.01F);
            object.confidence = 1.0F - noise.dropout_probability;
            return !dropped;
        }
    } // namespace

    wh::ideal_objects_reply ideal_objects_of(
        const wh::ideal_objects_request& request,
        const run_view& view,
        const std::size_t host_index,
        const composed_state& state,
        const geometry::two_level_bvh& bvh)
    {
        wh::ideal_objects_reply reply{ .step_index = state.step_index, .simulation_time_ns = state.simulation_time_ns };
        reply.effective_range = request.range;
        const bool occlusion = request.occlusion == wh::occlusion_mode::mesh;
        if (occlusion && view.active_radius_m)
        {
            const auto radius = static_cast<float>(*view.active_radius_m);
            if (!request.range || *request.range > radius)
            {
                reply.effective_range = radius;
                reply.diagnostics.push_back(request_diagnostic(
                    "range",
                    std::format("limited to the active radius, {} m: occlusion needs the mesh around", radius),
                    protocol::severity::warning));
            }
        }

        const composed_vehicle& own = state.vehicles[host_index];
        const geo::rigid_transform vehicle = to_transform(own.state.pose);
        const Eigen::Vector3d origin = request.origin ? request.origin->position : vehicle.translation;
        Eigen::Vector3d eye = origin;
        if (!request.origin && view.vehicles[host_index])
        {
            // The vehicle's origin is on the ground, where every ray would graze the road
            const scene::aabb& bounds = view.vehicles[host_index]->contact_mesh.bounds;
            const Eigen::Vector3f centre = 0.5F * (bounds.minimum + bounds.maximum);
            eye = vehicle.apply(Eigen::Vector3f{ centre.x(), centre.y(), bounds.maximum.z() }.cast<double>());
        }
        const geo::rigid_transform to_frame =
            request.frame == wh::object_frame::vehicle ? vehicle.inverse() : geo::rigid_transform{};
        const geometry::ray_filter filter{
            .exclude_entity = own.entity,
            .sees = [group = own.group](const std::uint32_t other)
            { return sees(group, visibility_group{ static_cast<std::uint16_t>(other) }); },
        };
        const std::uint64_t host_seed = view.run->hosts[host_index].seed;
        const std::uint64_t answer_seed =
            simulation::ideal_objects_seed(host_seed, request.prefix.step_index, request.prefix.request_index);

        for (const object& found : objects_for(view, host_index, state))
        {
            if (!request.classes.empty() && std::ranges::find(request.classes, found.class_id) == request.classes.end())
            {
                continue;
            }
            if (reply.effective_range &&
                (found.box.translation - origin).norm() > static_cast<double>(*reply.effective_range))
            {
                continue;
            }
            if (occlusion && visible_share(found, eye, bvh, filter) < static_cast<double>(request.min_visible))
            {
                continue;
            }
            const geo::rigid_transform box = to_frame * found.box;
            const Eigen::Vector3d heading = box.rotation * Eigen::Vector3d::UnitX();
            wh::ideal_object object{
                .track_id = found.entity,
                .class_id = found.class_id,
                .centre = box.translation,
                .extent = found.extent,
                .yaw = static_cast<float>(std::atan2(heading.y(), heading.x())),
                .velocity = (to_frame.rotation * found.velocity).cast<float>(),
                .acceleration = (to_frame.rotation * found.acceleration).cast<float>(),
                .origin_type = found.origin,
            };
            if (request.noise && !add_noise(object, *request.noise, host_seed, answer_seed))
            {
                continue;
            }
            reply.objects.push_back(std::move(object));
        }
        return reply;
    }

    std::optional<request_lane> ideal_objects_handler::lane_of(const request_type& request) const
    {
        return request_lane{ .name = "ideal_objects/" + request.prefix.host_id,
                             .step = request.prefix.step_index,
                             .index = request.prefix.request_index };
    }

    ideal_objects_handler::reply_type ideal_objects_handler::reply_to(const request_type& request)
    {
        reply_type reply;
        const auto who = requester_of(access_, request.prefix, reply);
        if (!who)
        {
            return reply;
        }
        if (auto problem = problem_of(request))
        {
            return declined<reply_type>(
                wh::request_status::invalid_request, std::move(problem->path), std::move(problem->message));
        }
        const loaded_run* run = who->view->run.get();
        const auto wrong_step = [&]
        {
            return declined<reply_type>(
                wh::request_status::invalid_request,
                "prefix.step_index",
                std::format("step {} isn't in progress", request.prefix.step_index));
        };
        if (journal_.step_in_progress(run) != request.prefix.step_index)
        {
            return wrong_step();
        }
        const std::shared_ptr<const composed_state> state = access_.latest_state();
        if (!state || state->vehicles.size() != who->view->vehicles.size())
        {
            return declined<reply_type>(wh::request_status::failed, {}, "there's no state before step 0's");
        }
        reply = ideal_objects_of(request, *who->view, who->host, *state, *bvh_of(who->view, state));
        if (!journal_.record(run, who->host, { .request = request, .reply = reply }))
        {
            return wrong_step(); // it ended meanwhile: an answer that isn't published isn't given
        }
        return reply;
    }

    std::shared_ptr<const geometry::two_level_bvh> ideal_objects_handler::bvh_of(
        const std::shared_ptr<const run_view>& view, const std::shared_ptr<const composed_state>& state)
    {
        const std::scoped_lock lock{ mutex_ };
        if (shapes_of_ != view)
        {
            shapes_of_ = view;
            shapes_ = { .vehicles = {}, .actors = actor_boxes(view->run->actors) };
            for (const auto& vehicle : view->vehicles)
            {
                shapes_.vehicles.push_back(vehicle ? vehicle->contact_bvh : nullptr);
            }
            bvh_state_.reset();
        }
        if (bvh_state_ != state)
        {
            bvh_ = std::make_shared<const geometry::two_level_bvh>(build_step_bvh(*state, shapes_));
            bvh_state_ = state;
        }
        return bvh_;
    }
} // namespace avis::world
