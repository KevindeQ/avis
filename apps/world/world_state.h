#ifndef AVIS_WORLD_WORLD_STATE_H
#define AVIS_WORLD_WORLD_STATE_H

// What the World publishes (docs/design/05-world.md §9, 02 §6): the run's entities, fixed once its hosts and
// subscriptions are, and which of them a composed state has, and where. The scene publisher diffs it from step to step.
//
// The entities, all the World's (source 0), in entity-id order, so a parent always comes before its children:
// - the hosted vehicles (roots), drawn as the display model or, without one, the contact mesh;
// - the routes (roots, run_loader.h's ids), a line each;
// - the actors group and the actors present, with their actor.* properties;
// - the world bounds (a root; none for a pack without tiles), the edges of the world's box;
// - a sensor per subscription, under its vehicle, or a root when it's bound to the world. A camera is a frustum, the
//   other kinds (and a camera whose calibration isn't known) axes; sensor.* properties carry what it delivers.
//
// Pure: no thread. A world_state owns everything it gives out.

#include "world/composed_state.h"
#include "world/step_wiring.h"

#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world_host/sensors.h"

#include <Eigen/Core>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace avis::world
{
    // An entity, fixed for the run
    struct entity_description
    {
        network::protocol::entity_operation create; // its local_pose is where it starts; entity_at has the current one
        std::vector<network::protocol::property_entry> properties; // published once, with its creation
        std::vector<network::protocol::geometry_chunk> geometry; // the same
    };

    // An entity of a state
    struct entity_at
    {
        std::shared_ptr<const entity_description> description;
        network::protocol::pose local_pose;

        network::protocol::entity_id id() const noexcept
        {
            return description->create.entity;
        }
    };

    class world_state
    {
    public:
        // Nothing but the composed states' vehicle states, contacts and markers (tests)
        world_state() = default;

        // The run's hosts with their vehicles and sensors. Keeps nothing of `run`.
        explicit world_state(const wired_run& run);

        // The entities of a composed state, in entity-id order
        std::vector<entity_at> entities(const composed_state& state) const;

        // The world's tiles and the run's sun (02 §6.7), its step 0; null for the default one
        const network::protocol::world_tiles* tiles() const noexcept
        {
            return tiles_.get();
        }

    private:
        std::vector<std::shared_ptr<const entity_description>> vehicles_; // by host index
        std::vector<std::shared_ptr<const entity_description>> actors_; // by actor index
        std::vector<std::shared_ptr<const entity_description>> fixed_; // always there, at their create's pose
        std::shared_ptr<const network::protocol::world_tiles> tiles_;
    };

    // A line through the points as line_strip chunks of at most `vertices` vertices (at least 2), each chunk starting
    // at the last one's end, its positions relative to its own first point. Empty for fewer than two points.
    std::vector<network::protocol::geometry_chunk> line_chunks(
        std::span<const Eigen::Vector3d> points,
        const network::protocol::geometry_style& style,
        std::size_t vertices = 4096);

    // A camera's angles of view in radians, across the image through its principal point, without the distortion;
    // above 170° they're 170° (a frustum has to close)
    struct view_angles
    {
        float horizontal = 0.0F;
        float vertical = 0.0F;
    };

    view_angles angles_of(const network::protocol::world_host::camera_calibration& calibration) noexcept;
} // namespace avis::world

#endif
