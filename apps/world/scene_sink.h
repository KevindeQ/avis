#ifndef AVIS_WORLD_SCENE_SINK_H
#define AVIS_WORLD_SCENE_SINK_H

// Where the World's step output goes (docs/design/05-world.md §2.2, §9, 02 §6, 02a §5): its scene stream messages on
// the World's scene channels, and the lockstep sensor samples on their sensor keys. The publisher and the step
// executor don't know the transport: zenoh_scene_sink and sample_publisher publish, recording_scene_sink (tests) keeps
// what it's given. A frame is a whole framed message, its sequence already in its header (02 §4), so a re-publication
// on a retry is the same bytes.
//
// Threads: the step executor's.

#include "avis/network/key_expressions.h"

#include <cstddef>
#include <span>
#include <string_view>

namespace avis::world
{
    class scene_sink
    {
    public:
        virtual ~scene_sink() = default;

        virtual void publish(network::keys::world_scene_channel channel, std::span<const std::byte> frame) = 0;

        // An ideal_objects record of host `host_id`, on its objects key (02a §6.3)
        virtual void publish_objects(std::string_view host_id, std::span<const std::byte> frame) = 0;
    };

    class sample_sink
    {
    public:
        virtual ~sample_sink() = default;

        // `key` is the sensor's (run_sensor::key)
        virtual void publish(std::string_view key, std::span<const std::byte> frame) = 0;
    };
} // namespace avis::world

#endif
