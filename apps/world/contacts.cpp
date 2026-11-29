#include "world/contacts.h"

#include "world/geometry/two_level_bvh.h"
#include "world/visibility.h"

#include "avis/world_asset/class_table.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <set>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        geo::rigid_transform to_transform(const protocol::pose& pose)
        {
            return { .translation = pose.position, .rotation = pose.orientation.cast<double>().normalized() };
        }

        Eigen::Vector3d to_double(const Eigen::Vector3f& point)
        {
            return point.cast<double>();
        }

        // The depth estimate (contacts.h): how far the instance's obstacle faces of the class reach into the
        // vehicle's box, the deepest corner's distance to the box's nearest side; 0 when no corner is inside
        double reach_into(
            const geometry::bvh_instance& instance,
            const world_asset::class_id class_id,
            const scene::aabb& vehicle_box,
            const geo::rigid_transform& vehicle_to_run)
        {
            const geo::rigid_transform vehicle_to_instance = instance.to_run.inverse() * vehicle_to_run;
            const geo::rigid_transform instance_to_vehicle = vehicle_to_instance.inverse();
            const Eigen::Vector3d minimum = vehicle_box.minimum.cast<double>();
            const Eigen::Vector3d maximum = vehicle_box.maximum.cast<double>();
            double depth = 0.0;
            instance.mesh->overlapping(
                geometry::transformed_bounds(vehicle_box, vehicle_to_instance),
                [&](const std::uint32_t face)
                {
                    if ((instance.mesh->flags(face) & geometry::face_obstacle) == 0 ||
                        instance.mesh->class_of(face) != class_id)
                    {
                        return;
                    }
                    for (const Eigen::Vector3f& corner : instance.mesh->triangle(face))
                    {
                        const Eigen::Vector3d p = instance_to_vehicle.apply(to_double(corner));
                        const double inside = std::min((p - minimum).minCoeff(), (maximum - p).minCoeff());
                        depth = std::max(depth, inside);
                    }
                });
            return depth;
        }

        // The depth estimate for an entity: the overlap of its box and the vehicle's, in the vehicle frame, along
        // its thinnest axis
        double box_overlap(
            const geometry::bvh_instance& instance,
            const scene::aabb& vehicle_box,
            const geo::rigid_transform& vehicle_to_run)
        {
            const scene::aabb other =
                geometry::transformed_bounds(instance.mesh->bounds(), vehicle_to_run.inverse() * instance.to_run);
            const Eigen::Vector3f overlap =
                other.maximum.cwiseMin(vehicle_box.maximum) - other.minimum.cwiseMax(vehicle_box.minimum);
            return std::max(0.0, static_cast<double>(overlap.minCoeff()));
        }

        struct pair_contact
        {
            wh::contact contact;
            double distance = 0.0;
        };
    } // namespace

    std::array<Eigen::Vector3d, 4> footprint_of(const scene::aabb& bounds) noexcept
    {
        const double x0 = bounds.minimum.x();
        const double x1 = bounds.maximum.x();
        const double y0 = bounds.minimum.y();
        const double y1 = bounds.maximum.y();
        return { Eigen::Vector3d{ x0, y0, 0.0 },
                 Eigen::Vector3d{ x1, y0, 0.0 },
                 Eigen::Vector3d{ x1, y1, 0.0 },
                 Eigen::Vector3d{ x0, y1, 0.0 } };
    }

    contact_checker::contact_checker(
        tile_source& tiles,
        std::vector<contact_vehicle> vehicles,
        std::vector<contact_actor> actors,
        const contact_settings settings) :
        tiles_{ &tiles },
        vehicles_{ std::move(vehicles) },
        settings_{ settings }
    {
        for (const contact_vehicle& vehicle : vehicles_)
        {
            shapes_.vehicles.push_back(vehicle.contact_mesh);
        }
        for (contact_actor& actor : actors)
        {
            shapes_.actors.push_back(std::move(actor.box));
        }
    }

    std::unique_ptr<contact_checker>
        contact_checker::for_run(tile_source& tiles, const wired_run& run, const contact_settings settings)
    {
        std::vector<contact_vehicle> vehicles;
        for (const wired_host& host : run.hosts)
        {
            vehicles.push_back(
                { .entity = host.host->vehicle,
                  .contact_mesh = host.vehicle->contact_bvh,
                  .footprint = footprint_of(host.vehicle->contact_mesh.bounds) });
        }
        std::vector<contact_actor> actors;
        for (const world_actor& actor : run.run->actors.actors())
        {
            actors.push_back({ .entity = actor.entity, .box = box_mesh(actor.extent) });
        }
        return std::make_unique<contact_checker>(tiles, std::move(vehicles), std::move(actors), settings);
    }

    result<std::vector<vehicle_contacts>> contact_checker::check(const composed_state& state)
    {
        const geometry::two_level_bvh bvh = build_step_bvh(state, shapes_);
        std::set<protocol::entity_id> vehicle_entities;
        std::vector<geo::rigid_transform> poses;
        for (const composed_vehicle& vehicle : state.vehicles)
        {
            poses.push_back(to_transform(vehicle.state.pose));
            vehicle_entities.insert(vehicle.entity);
        }

        const world_asset::class_info* kerb = world_asset::avis_class_table().find("kerb");
        const geometry::ground_rule ground{ *tiles_, settings_.ground };

        std::vector<vehicle_contacts> checked;
        for (std::size_t i = 0; i < state.vehicles.size(); ++i)
        {
            vehicle_contacts& out = checked.emplace_back();
            if (i >= vehicles_.size() || !vehicles_[i].contact_mesh)
            {
                continue;
            }
            const composed_vehicle& vehicle = state.vehicles[i];
            const contact_vehicle& shape = vehicles_[i];
            const geo::rigid_transform& pose = poses[i];
            const geo::rigid_transform to_vehicle = pose.inverse();

            // Contacts, one per pair
            const geometry::ray_filter filter{
                .face_mask = geometry::face_obstacle,
                .tiles = true,
                .entities = true,
                .exclude_entity = vehicle.entity,
                .sees = [group = vehicle.group](const std::uint32_t other)
                { return sees(group, visibility_group{ static_cast<std::uint16_t>(other) }); },
            };
            std::map<std::pair<protocol::entity_id, wh::contact_type>, pair_contact> pairs;
            for (const geometry::instance_contact& found :
                 bvh.overlap(*shape.contact_mesh, pose, filter, settings_.tolerance_m))
            {
                const geometry::bvh_instance& instance = bvh.instances()[found.instance];
                wh::contact contact;
                if (instance.kind == geometry::instance_kind::tile)
                {
                    contact.other = protocol::no_entity;
                    contact.type = kerb != nullptr && found.class_id == kerb->id ? wh::contact_type::kerb :
                                                                                   wh::contact_type::obstacle;
                }
                else
                {
                    contact.other = instance.entity;
                    contact.type = vehicle_entities.contains(instance.entity) ? wh::contact_type::vehicle :
                                                                                wh::contact_type::actor;
                }
                const scene::aabb& box = shape.contact_mesh->bounds();
                const double depth = found.distance > 0.0 ? 0.0 :
                                     instance.kind == geometry::instance_kind::tile ?
                                                            reach_into(instance, found.class_id, box, pose) :
                                                            box_overlap(instance, box, pose);
                contact.depth = static_cast<float>(depth);
                contact.point = to_vehicle.apply(found.point).cast<float>();

                auto [at, created] = pairs.try_emplace({ contact.other, contact.type });
                pair_contact& kept = at->second;
                if (created || contact.depth > kept.contact.depth ||
                    (contact.depth == kept.contact.depth && found.distance < kept.distance))
                {
                    kept = { .contact = contact, .distance = found.distance };
                }
            }
            for (const auto& [key, pair] : pairs)
            {
                out.contacts.push_back(pair.contact);
            }

            // The drivable area: the ground rule at the footprint's corners
            std::vector<Eigen::Vector3d> corners;
            for (const Eigen::Vector3d& corner : shape.footprint)
            {
                corners.push_back(pose.apply(corner));
            }
            auto samples = ground.answer(corners);
            if (!samples)
            {
                return std::unexpected{ std::move(samples).error() };
            }
            for (const wh::ground_sample& sample : *samples)
            {
                out.no_ground = out.no_ground || sample.no_ground;
                out.on_drivable = out.on_drivable && !sample.no_ground && sample.drivable;
            }
        }
        return checked;
    }
} // namespace avis::world
