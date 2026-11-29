#ifndef AVIS_WORLD_SCENE_PUBLISHER_H
#define AVIS_WORLD_SCENE_PUBLISHER_H

// The World's scene stream (docs/design/05-world.md §9, 02 §6, §7.3): each step's messages, from the world state's
// entities of its composed state (world_state.h) and the step before's. In 02 §6's order, each only when it has
// something to say:
// 1. entity_update: entities that appeared and disappeared, in entity-id order;
// 2. world_tiles, in the first step;
// 3. transform_update: entities that moved, and those that appeared after the first step, which are discontinuous; not
//    the hosted vehicles, whose pose is in vehicle_state;
// 4. vehicle_state for every hosted vehicle, every step, in host-index order;
// 5. entity_properties: the new entities' and the vehicles' collision.* that changed, in entity-id order;
// 6. geometry_update: the new entities' chunks, in entity-id order, an entity's in as many messages as keep each within
//    geometry_bytes;
// 7. timeline_event: the contact and drivable-area events, then the step's other markers;
// and then the ideal_objects records, each on its host's objects key.
// The messages are numbered with the World's stream sequence: 0 after each load, one more per message. The step
// executor publishes them through its scene_sink and keeps them for the retry cache.
//
// Thread: the step executor's.

#include "world/composed_state.h"
#include "world/world_state.h"

#include "avis/error.h"
#include "avis/network/key_expressions.h"
#include "avis/network/message_buffer.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world_host/privileged.h"

#include <cstddef>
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

    // A geometry_update's vertices and indices stay within this (a single larger chunk goes alone), well under the
    // stream class's limit (02 §4)
    inline constexpr std::size_t default_geometry_bytes = std::size_t{ 8 } << 20;

    class scene_publisher
    {
    public:
        // Without a world state it publishes the vehicle states, collision.* and events only
        explicit scene_publisher(world_state world = {}, std::size_t geometry_bytes = default_geometry_bytes);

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
        world_state world_;
        std::size_t geometry_bytes_;
        std::uint64_t next_sequence_ = 0;
        std::vector<entity_at> entities_; // the last step's
        std::shared_ptr<const composed_state> published_; // the last step's state; null before the first
    };
} // namespace avis::world

#endif
