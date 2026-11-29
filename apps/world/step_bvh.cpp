#include "world/step_bvh.h"

#include <cstddef>
#include <cstdint>
#include <utility>

namespace avis::world
{
    std::shared_ptr<const geometry::mesh_bvh> box_mesh(const Eigen::Vector3f& extent, const Eigen::Vector3f& centre)
    {
        const Eigen::Vector3f half = 0.5F * extent;
        std::vector<Eigen::Vector3f> positions;
        for (int corner = 0; corner < 8; ++corner)
        {
            positions.push_back(
                centre + Eigen::Vector3f{ (corner & 1) != 0 ? half.x() : -half.x(),
                                          (corner & 2) != 0 ? half.y() : -half.y(),
                                          (corner & 4) != 0 ? half.z() : -half.z() });
        }
        // Two triangles per side, wound so (b − a) × (c − a) points out
        const std::vector<std::uint32_t> indices{
            0, 4, 6, 0, 6, 2, // −x
            1, 3, 7, 1, 7, 5, // +x
            0, 1, 5, 0, 5, 4, // −y
            2, 6, 7, 2, 7, 3, // +y
            0, 2, 3, 0, 3, 1, // −z
            4, 5, 7, 4, 7, 6, // +z
        };
        return std::make_shared<const geometry::mesh_bvh>(geometry::mesh_bvh::build(positions, indices));
    }

    std::vector<std::shared_ptr<const geometry::mesh_bvh>> actor_boxes(const actor_track_player& actors)
    {
        std::vector<std::shared_ptr<const geometry::mesh_bvh>> boxes;
        boxes.reserve(actors.actors().size());
        for (const world_actor& actor : actors.actors())
        {
            boxes.push_back(box_mesh(actor.extent));
        }
        return boxes;
    }

    geometry::two_level_bvh build_step_bvh(const composed_state& state, const step_shapes& shapes)
    {
        std::vector<geometry::bvh_instance> instances;
        if (state.active_tiles)
        {
            for (const tile_handle& tile : state.active_tiles->tiles)
            {
                instances.push_back(
                    { .kind = geometry::instance_kind::tile,
                      .tile = tile->mesh.tile,
                      .mesh = std::shared_ptr<const geometry::mesh_bvh>{ tile, &tile->bvh } });
            }
        }
        for (const actor_state& actor : state.actors)
        {
            if (actor.actor < shapes.actors.size())
            {
                instances.push_back(
                    { .kind = geometry::instance_kind::entity,
                      .entity = actor.entity,
                      .visibility_group = visibility_group::every_index,
                      .mesh = shapes.actors[actor.actor],
                      .to_run = actor.pose });
            }
        }
        for (std::size_t i = 0; i < state.vehicles.size() && i < shapes.vehicles.size(); ++i)
        {
            const composed_vehicle& vehicle = state.vehicles[i];
            const network::protocol::pose& pose = vehicle.state.pose;
            instances.push_back(
                { .kind = geometry::instance_kind::entity,
                  .entity = vehicle.entity,
                  .visibility_group = vehicle.group.index,
                  .mesh = shapes.vehicles[i],
                  .to_run = { .translation = pose.position,
                              .rotation = pose.orientation.cast<double>().normalized() } });
        }
        return geometry::two_level_bvh::build(std::move(instances));
    }
} // namespace avis::world
