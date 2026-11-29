#include "world/scene_publisher.h"

#include "world/contact_report.h"

#include "avis/network/framing.h"
#include "avis/network/protocol/scene_stream.h"

#include <utility>

namespace avis::world
{
    namespace
    {
        // The vehicle in `previous` with the same entity, or nullptr
        const composed_vehicle* previous_of(const composed_state* previous, const composed_vehicle& vehicle)
        {
            if (previous == nullptr)
            {
                return nullptr;
            }
            for (const composed_vehicle& candidate : previous->vehicles)
            {
                if (candidate.entity == vehicle.entity)
                {
                    return &candidate;
                }
            }
            return nullptr;
        }
    } // namespace

    result<std::vector<scene_frame>> scene_publisher::step_messages(
        std::shared_ptr<const composed_state> state,
        const std::span<const network::protocol::timeline_event_entry> other_events,
        const std::span<const network::protocol::world_host::ideal_objects_record> objects)
    {
        std::vector<scene_frame> frames;
        std::uint64_t sequence = next_sequence_;
        const auto add = [&](const network::keys::world_scene_channel channel, const auto& message) -> result<void>
        {
            auto frame = network::encode_message(sequence, message);
            if (!frame)
            {
                return std::unexpected{ std::move(frame).error() };
            }
            frames.push_back({ .channel = channel, .frame = std::move(*frame) });
            ++sequence;
            return {};
        };

        // 02 §6's order: vehicle_state, entity_properties, timeline_event
        for (const composed_vehicle& vehicle : state->vehicles)
        {
            const network::protocol::vehicle_state_update update{ .step_index = state->step_index,
                                                                  .entity = vehicle.entity,
                                                                  .state = vehicle.state };
            if (auto added = add(network::keys::world_scene_channel::vehicle, update); !added)
            {
                return std::unexpected{ std::move(added).error() };
            }
        }

        network::protocol::entity_properties properties{ .step_index = state->step_index, .updates = {} };
        network::protocol::timeline_event events{ .step_index = state->step_index, .events = {} };
        for (const composed_vehicle& vehicle : state->vehicles)
        {
            const composed_vehicle* previous = previous_of(published_.get(), vehicle);
            if (auto update = collision_properties(previous, vehicle))
            {
                properties.updates.push_back(std::move(*update));
            }
            for (auto& entry : contact_events(previous, vehicle))
            {
                events.events.push_back(std::move(entry));
            }
        }
        events.events.insert(events.events.end(), other_events.begin(), other_events.end());
        if (!properties.updates.empty())
        {
            if (auto added = add(network::keys::world_scene_channel::properties, properties); !added)
            {
                return std::unexpected{ std::move(added).error() };
            }
        }
        if (!events.events.empty())
        {
            if (auto added = add(network::keys::world_scene_channel::event, events); !added)
            {
                return std::unexpected{ std::move(added).error() };
            }
        }

        for (const network::protocol::world_host::ideal_objects_record& record : objects)
        {
            auto frame = network::encode_message(sequence, record);
            if (!frame)
            {
                return std::unexpected{ std::move(frame).error() };
            }
            frames.push_back({ .objects_of = record.request.prefix.host_id, .frame = std::move(*frame) });
            ++sequence;
        }

        next_sequence_ = sequence;
        published_ = std::move(state);
        return frames;
    }
} // namespace avis::world
