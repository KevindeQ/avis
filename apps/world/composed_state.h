#ifndef AVIS_WORLD_COMPOSED_STATE_H
#define AVIS_WORLD_COMPOSED_STATE_H

// The World's composed states (docs/design/05-world.md §3, §3.1): what the simulation is at the end of a step, as an
// immutable snapshot. The step executor composes state k after the vehicles are validated and placed and their
// contacts checked (step 3); request threads answer from the latest one without locks: k−1 until state k is
// composed, k after it. Static requests don't read it (02a §7.3).
//
// Threads: composed_states::compose is the step executor's; latest() and committed() may be called from any thread.
// A snapshot never changes once composed: readers keep theirs alive for as long as they hold it.

#include "world/actors.h"
#include "world/tile_source.h"
#include "world/visibility.h"

#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/world_host/lockstep.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace avis::world
{
    // A hosted vehicle in a composed state
    struct composed_vehicle
    {
        std::string host_id;
        network::protocol::entity_id entity = network::protocol::no_entity;
        visibility_group group;
        network::protocol::vehicle_state state; // as the host reported it at t_k, validated
        std::vector<network::protocol::world_host::contact> contacts; // its contacts in this state (05 §7)
        bool on_drivable = true; // all four footprint corners on drivable ground (05 §7.2)
        bool no_ground = false; // a footprint corner has no ground under it
    };

    struct composed_state
    {
        std::uint64_t step_index = 0;
        std::int64_t simulation_time_ns = 0; // t_k
        std::vector<actor_state> actors; // the actors present at t_k, in id order
        std::vector<composed_vehicle> vehicles; // in host-index order
        std::shared_ptr<const active_set> active_tiles; // the step's active set; null before the first
    };

    // The two snapshots of 05 §3.1
    class composed_states
    {
    public:
        // The latest state: k once composed, k−1 before; null before step 0's state
        std::shared_ptr<const composed_state> latest() const noexcept
        {
            return latest_.load();
        }

        // The state before the latest: k−1 once state k is composed; null before step 1's
        std::shared_ptr<const composed_state> committed() const noexcept
        {
            return committed_.load();
        }

        // State k: the latest becomes the committed one
        void compose(std::shared_ptr<const composed_state> state) noexcept
        {
            committed_.store(latest_.load());
            latest_.store(std::move(state));
        }

        // No state: a new run
        void clear() noexcept
        {
            committed_.store(nullptr);
            latest_.store(nullptr);
        }

    private:
        std::atomic<std::shared_ptr<const composed_state>> latest_;
        std::atomic<std::shared_ptr<const composed_state>> committed_;
    };
} // namespace avis::world

#endif
