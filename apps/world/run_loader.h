#ifndef AVIS_WORLD_RUN_LOADER_H
#define AVIS_WORLD_RUN_LOADER_H

// The World's load (docs/design/05-world.md §4 steps 1–5, 02 §5.5, 04 §2.3): from a load request to a loaded run and
// the reply. It parses and checks the world setup, finds the world and checks its pinned manifest hash, checks the
// GPU, builds the run frame, opens the world in the store, reads the routes and actors the setup keeps, resolves each
// host's spawn into its initial state with the ground rule, gives each vehicle its entity id, and computes the step
// count. Registration and subscriptions (step 6) and the active radius (step 7) are the step executor's.
//
// Thread: the step executor's (it waits for tiles through the ground rule).

#include "world/actors.h"
#include "world/routes.h"
#include "world/tile_source.h"
#include "world/visibility.h"
#include "world/world_catalogue.h"

#include "avis/geo/frames.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world/control.h"
#include "avis/simulation/run_files.h"
#include "avis/world_asset/actors.h"
#include "avis/world_asset/routes.h"
#include "avis/world_asset/world_asset_pack.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace avis::world
{
    // The hosted vehicles' entity ids (02 §6.1): the World's (source 0), local ids 1 + host index. The World's other
    // entities start at first_world_entity_local, past every host index: the routes in the setup's order, then the
    // actors group and the actors (actor_track_player), then loaded_run::next_entity_local onwards.
    network::protocol::entity_id vehicle_entity(std::uint8_t host_index) noexcept;
    inline constexpr std::uint64_t first_world_entity_local = 257;

    // What the load needs of the World besides the request
    struct load_environment
    {
        std::span<const world_location> worlds; // world_catalogue's
        bool gpu_supported = false; // the RHI's features plus DXR 1.1 (A-87)
        std::string gpu_missing; // why not, for the message
    };

    // A host of the run, in host-index order
    struct run_host
    {
        network::protocol::world::load_host request;
        network::protocol::entity_id vehicle = network::protocol::no_entity;
        visibility_group group; // the request's visibility_group ("shared" when empty, 05 §6.3)
        network::protocol::vehicle_state initial_state;
        std::uint64_t seed = 0; // simulation::host_seed(random_seed, host_id) (14.7)
    };

    struct loaded_run
    {
        simulation::world_setup setup; // as the request gave it
        world_asset::manifest manifest; // the world's
        std::shared_ptr<const world_asset::world_asset_pack> pack; // the world's, shared with the store
        geo::run_frame frame;
        network::protocol::run_frame protocol_frame; // as the reply gives it

        std::int64_t timestep_ns = 0;
        std::uint64_t random_seed = 0;
        std::uint64_t step_count = 0;
        // The window on the main drive's clock: t = 0 is window_start_ns (04 §2.3)
        std::int64_t window_start_ns = 0;
        std::int64_t window_end_ns = 0;

        // The main drive's sun, or the scenario's override of it (04a §8)
        network::protocol::sun sun;

        std::vector<run_route> routes; // the setup's, in its order, in the run frame (drawn ones on the ground)
        actor_track_player actors; // on the run's clock, in the run frame
        visibility_groups groups; // the hosts' groups, in the order they first appear
        std::vector<run_host> hosts;
        std::uint64_t next_entity_local = first_world_entity_local; // the World's next free local entity id

        // The route the scenario assigned host `index`, or nullptr
        const run_route* assigned_route(std::size_t index) const noexcept;
    };

    // How a step's completion ends (05 §6.4, 02 §7.2 rule 6): the last step, step_count − 1, is end_of_data once its
    // content is complete; every step before it is ok
    network::protocol::world::step_status completed_step_status(std::uint64_t step, std::uint64_t step_count) noexcept;

    struct load_outcome
    {
        network::protocol::world::load_reply reply;
        std::optional<loaded_run> run; // when the reply is ok
    };

    // The load. The statuses (02 §5.5):
    // - invalid_setup: a non-positive timestep; a setup that doesn't parse or whose names don't resolve within it (a
    //   name used twice, a spawn on a route the setup doesn't list); a window in frames (the World doesn't read the
    //   main drive's reference timeline yet), or outside the recorded time; a spawn, a drawn route point
    //   or an added actor without a height with no ground under it; an added actor of a class the class table doesn't
    //   have, or with an extent that isn't positive; host ids that aren't unique or host indices that aren't their
    //   positions;
    // - world_not_found: no world of the setup's id, or one with another manifest hash than the pinned one;
    // - gpu_unsupported: the GPU lacks ray tracing (every load, A-87);
    // - spawn_not_found, route_not_found: a host's spawn or route that the setup doesn't have, or a pack route the
    //   world doesn't have;
    // - load_failed: the pack, its routes or actors, or a tile don't read.
    // Each problem is a diagnostic with its path ("world.spawns[0].on_route", "hosts[1].spawn"); warnings (a spawn
    // more than 10 km from the run anchor, the setup's own) come with an ok reply too.
    //
    // With the world found, the frame built and the pack's routes and actors read, it opens the world in `residency`
    // (a restart of the same world in the same frame keeps its tiles) and answers the ground rule through `tiles`.
    load_outcome load_run(
        const network::protocol::world::load_request& request,
        const load_environment& environment,
        tile_residency& residency,
        tile_source& tiles);

    // The run frame as the protocol carries it (04a §2.3), with the main drive's epoch as the run's
    network::protocol::run_frame to_protocol(const geo::run_frame& frame, double epoch);

    // The sun at an azimuth clockwise from north and an elevation, in the run frame (ENU), white
    network::protocol::sun sun_at(double azimuth_rad, double elevation_rad) noexcept;

    // A vehicle frame on the ground: z along the ground normal, x along `heading` projected onto the ground plane
    // (heading needn't be horizontal or unit; one along the normal gives the run frame's x projected instead)
    Eigen::Quaterniond orientation_on_ground(const Eigen::Vector3d& heading, const Eigen::Vector3d& normal);
} // namespace avis::world

#endif
