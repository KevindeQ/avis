#include "world/scene_publisher.h"

#include "avis/network/framing.h"
#include "avis/network/protocol/scene_stream.h"

#include <utility>

namespace avis::world
{
    result<std::vector<scene_frame>> scene_publisher::step_messages(const composed_state& state)
    {
        std::vector<scene_frame> frames;
        std::uint64_t sequence = next_sequence_;
        for (const composed_vehicle& vehicle : state.vehicles)
        {
            const network::protocol::vehicle_state_update update{ .step_index = state.step_index,
                                                                  .entity = vehicle.entity,
                                                                  .state = vehicle.state };
            auto frame = network::encode_message(sequence, update);
            if (!frame)
            {
                return std::unexpected{ std::move(frame).error() };
            }
            frames.push_back({ .channel = network::keys::world_scene_channel::vehicle, .frame = std::move(*frame) });
            ++sequence;
        }
        next_sequence_ = sequence;
        return frames;
    }
} // namespace avis::world
