#ifndef AVIS_WORLD_SCENE_PUBLISHER_H
#define AVIS_WORLD_SCENE_PUBLISHER_H

// The World's scene stream (docs/design/05-world.md §9, 02 §6, §7.3): each step's messages from its composed state,
// in 02 §6's fixed order, numbered with the World's stream sequence (0 after each load, one more per message across
// the World's scene channels). The step executor publishes them through its scene_sink and keeps them for the retry
// cache.
//
// Task 19.9 publishes what the lockstep needs: a vehicle_state for every hosted vehicle every step, in host-index
// order. The world state and its diff (entities, tiles, transforms, properties, geometry, events) come with task
// 19.15.
//
// Thread: the step executor's.

#include "world/composed_state.h"

#include "avis/error.h"
#include "avis/network/key_expressions.h"
#include "avis/network/message_buffer.h"

#include <cstdint>
#include <vector>

namespace avis::world
{
    struct scene_frame
    {
        network::keys::world_scene_channel channel = network::keys::world_scene_channel::entity;
        network::message_buffer frame; // framed, its stream sequence in the header
    };

    class scene_publisher
    {
    public:
        // Step k's messages; the sequence moves past them. payload_too_large and the framing's errors otherwise.
        result<std::vector<scene_frame>> step_messages(const composed_state& state);

        // The sequence of the next message: the end of the last step's range
        std::uint64_t next_sequence() const noexcept
        {
            return next_sequence_;
        }

    private:
        std::uint64_t next_sequence_ = 0;
    };
} // namespace avis::world

#endif
