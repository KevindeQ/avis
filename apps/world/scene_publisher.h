#ifndef AVIS_WORLD_SCENE_PUBLISHER_H
#define AVIS_WORLD_SCENE_PUBLISHER_H

// The World's scene stream (docs/design/05-world.md §9, 02 §6, §7.3): each step's messages from its composed state,
// in 02 §6's fixed order, numbered with the World's stream sequence (0 after each load, one more per message across
// the World's scene channels). The step executor publishes them through its scene_sink and keeps them for the retry
// cache.
//
// For now it publishes what the lockstep and the contacts need: a vehicle_state for every hosted vehicle every step,
// in host-index order; then the vehicles' collision.* properties that changed (one entity_properties, when any did);
// then one timeline_event when there are any events: the contact and drivable-area ones, then the other markers; last
// the ideal_objects records, each on its host's objects key.
// The properties and the contact events come from the state it published last and this one (contact_report.h). The rest
// of the world state and its diff (entities, tiles, transforms, geometry) come with task 19.15.
//
// Thread: the step executor's.

#include "world/composed_state.h"

#include "avis/error.h"
#include "avis/network/key_expressions.h"
#include "avis/network/message_buffer.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world_host/privileged.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace avis::world
{
    struct scene_frame
    {
        network::keys::world_scene_channel channel = network::keys::world_scene_channel::entity;
        std::optional<std::string> objects_of; // a host's ideal_objects record, on its objects key, not the channel
        network::message_buffer frame; // framed, its stream sequence in the header
    };

    class scene_publisher
    {
    public:
        // Step k's messages, with the step's other markers (the sensors', then privileged use) and the hosts'
        // ideal_objects records; the sequence moves past them, and `state` becomes
        // the one the next step is compared with. payload_too_large and the framing's errors otherwise, which leave
        // both as they were.
        result<std::vector<scene_frame>> step_messages(
            std::shared_ptr<const composed_state> state,
            std::span<const network::protocol::timeline_event_entry> other_events = {},
            std::span<const network::protocol::world_host::ideal_objects_record> objects = {});

        // The sequence of the next message: the end of the last step's range
        std::uint64_t next_sequence() const noexcept
        {
            return next_sequence_;
        }

    private:
        std::uint64_t next_sequence_ = 0;
        std::shared_ptr<const composed_state> published_; // the last step's state; null before the first
    };
} // namespace avis::world

#endif
