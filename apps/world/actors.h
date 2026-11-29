#ifndef AVIS_WORLD_ACTORS_H
#define AVIS_WORLD_ACTORS_H

// The run's actors (docs/design/05-world.md §6.1, 04a §7, 04 §2.3): the world's recorded actors on their tracks, its
// stationary actors as the setup keeps or removes them, and the setup's added ones, in the run frame and on the run's
// clock (t = 0 at the window's start). actor_track_player gives the actors present at a time: a recorded actor from
// its first to its last sample, at pose_at's pose (position lerp, orientation slerp), never snapped to the mesh
// (D-225); stationary and added actors always.
//
// Each actor is an entity of category actor under the World's actors group (02 §6.2), with a box display, its class and
// its measured height offset (actor.height_offset). Pure: no thread; the loader places the added actors on the ground.

#include "avis/geo/frames.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/world_asset/actors.h"
#include "avis/world_asset/class_table.h"

#include <Eigen/Core>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace avis::world
{
    enum class actor_origin : std::uint8_t
    {
        recorded, // a recorded actor of the world, on its track
        stationary, // a stationary actor of the world, kept by the setup
        added // one of the setup's added actors
    };

    // An actor of the run, fixed for the run
    struct world_actor
    {
        network::protocol::entity_id entity = network::protocol::no_entity;
        std::string name; // "car 17", for the scene tree
        actor_origin origin = actor_origin::recorded;
        world_asset::class_id actor_class = 0;
        std::string_view class_name; // the class table's
        Eigen::Vector3f extent = Eigen::Vector3f::Zero(); // the box's full length, width and height
        float height_offset_m = 0.0F; // the box's bottom above the ground (actor.height_offset)
        bool height_offset_large = false; // above 10 cm (D-225)
        std::uint32_t track_id = 0; // the world's; 0 for an added actor
        std::uint16_t source_drive = 0; // a stationary actor's drive

        // recorded: the track in the run frame, times on the run's clock (t = 0 at the window's start)
        std::vector<world_asset::track_sample> track;
        // stationary and added: the box's centre and orientation in the run frame
        geo::rigid_transform pose;
    };

    // An actor present at a time
    struct actor_state
    {
        std::size_t actor = 0; // its index in actor_track_player::actors()
        network::protocol::entity_id entity = network::protocol::no_entity;
        geo::rigid_transform pose; // the box's centre and orientation, box frame → run frame
    };

    // A setup's added actor, placed by the loader: the box's centre in the run frame
    struct placed_actor
    {
        world_asset::class_id actor_class = 0;
        Eigen::Vector3f extent = Eigen::Vector3f::Zero();
        geo::rigid_transform pose;
        float height_offset_m = 0.0F;
    };

    struct actor_settings
    {
        bool recorded = true; // the world setup's actors.recorded
        bool stationary = true; // actors.stationary: keep
        std::int64_t window_start_ns = 0; // on the recording's clock: the run's t = 0
        std::uint64_t first_entity_local = 0; // the actors group's local id; the actors follow it
    };

    class actor_track_player
    {
    public:
        actor_track_player() = default;

        // The run's actors from the world's (nullptr: a world without actors) and the setup's added ones, carried into
        // `frame`. The group is entity first_entity_local; the actors follow it, recorded ones in track-id order, then
        // stationary ones in (track id, drive) order, then added ones in the setup's order.
        actor_track_player(
            const world_asset::actor_set* world_actors,
            std::span<const placed_actor> added,
            const geo::run_frame& frame,
            const actor_settings& settings,
            const world_asset::class_table& classes = world_asset::avis_class_table());

        network::protocol::entity_id group_entity() const noexcept
        {
            return group_;
        }

        // In entity order
        std::span<const world_actor> actors() const noexcept
        {
            return actors_;
        }

        // The first world-local entity id after the actors
        std::uint64_t next_entity_local() const noexcept
        {
            return next_local_;
        }

        // The actors present at run time t_ns, in entity order
        std::vector<actor_state> at(std::int64_t t_ns) const;

        // Whether actor i is present at t_ns
        bool present(std::size_t actor, std::int64_t t_ns) const noexcept;

        // The run's recorded time: the first and last recorded sample on the run's clock, or nullopt without any
        std::optional<std::pair<std::int64_t, std::int64_t>> recorded_span() const noexcept;

    private:
        network::protocol::entity_id group_ = network::protocol::no_entity;
        std::vector<world_actor> actors_;
        std::uint64_t next_local_ = 0;
    };

    // How an actor moves, in the run frame
    struct actor_motion
    {
        Eigen::Vector3d velocity = Eigen::Vector3d::Zero();
        Eigen::Vector3d acceleration = Eigen::Vector3d::Zero();
    };

    // From the track's positions up to 100 ms before and after run time t_ns: central differences, or one-sided
    // without acceleration at the track's ends. Zero for an actor without a track.
    actor_motion motion_of(const world_actor& actor, std::int64_t t_ns);

    // The scene-tree entries (02 §6.2): the actors group at the world root with an identity pose, and an actor under
    // it, a pickable box of its extent at its pose
    network::protocol::entity_operation actors_group_operation(const actor_track_player& player);
    network::protocol::entity_operation
        actor_operation(const actor_track_player& player, const world_actor& actor, const geo::rigid_transform& pose);

    // The pose as the protocol carries it (f64 position, f32 orientation)
    network::protocol::pose to_protocol(const geo::rigid_transform& pose);
} // namespace avis::world

#endif
