#include "world/scene_publisher.h"

#include "world/contact_report.h"

#include "avis/network/framing.h"
#include "avis/network/protocol/scene_stream.h"

#include <algorithm>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        using network::keys::world_scene_channel;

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

        bool same_pose(const protocol::pose& a, const protocol::pose& b) noexcept
        {
            return a.position == b.position && a.orientation.coeffs() == b.orientation.coeffs();
        }

        bool is_vehicle(const entity_at& entity) noexcept
        {
            return entity.description->create.category == protocol::entity_category::vehicle;
        }

        // What changed from one step's entities to the next's, both in entity-id order
        struct entity_changes
        {
            std::vector<protocol::entity_operation> operations;
            std::vector<const entity_at*> created;
            std::vector<const entity_at*> moved;
        };

        entity_changes changes_between(const std::vector<entity_at>& before, const std::vector<entity_at>& now)
        {
            entity_changes changes;
            auto old = before.begin();
            auto current = now.begin();
            while (old != before.end() || current != now.end())
            {
                if (current == now.end() || (old != before.end() && old->id() < current->id()))
                {
                    changes.operations.push_back(
                        { .kind = protocol::entity_operation_kind::remove, .entity = old->id() });
                    ++old;
                }
                else if (old == before.end() || current->id() < old->id())
                {
                    protocol::entity_operation operation = current->description->create;
                    operation.local_pose = current->local_pose;
                    changes.operations.push_back(std::move(operation));
                    changes.created.push_back(&*current);
                    ++current;
                }
                else
                {
                    if (!same_pose(old->local_pose, current->local_pose))
                    {
                        changes.moved.push_back(&*current);
                    }
                    ++old;
                    ++current;
                }
            }
            return changes;
        }

        // What moved and, after the first step, what appeared; not the hosted vehicles
        protocol::transform_update
            transforms_of(const entity_changes& changes, const std::uint64_t step_index, const bool first_step)
        {
            protocol::transform_update update{ .step_index = step_index };
            const auto add = [&update](const entity_at& entity, const bool discontinuous)
            {
                if (is_vehicle(entity))
                {
                    return;
                }
                update.transforms.push_back({ .entity = entity.id(), .local_pose = entity.local_pose });
                if (discontinuous)
                {
                    update.discontinuous.push_back(entity.id());
                }
            };
            for (const entity_at* entity : changes.moved)
            {
                add(*entity, false);
            }
            if (!first_step)
            {
                for (const entity_at* entity : changes.created)
                {
                    add(*entity, true);
                }
            }
            std::ranges::sort(update.transforms, {}, &protocol::transform_entry::entity);
            return update;
        }

        std::size_t bytes_of(const protocol::geometry_chunk& chunk) noexcept
        {
            return chunk.positions.size() * sizeof(Eigen::Vector3f) +
                   (chunk.indices ? chunk.indices->size() * sizeof(std::uint32_t) : 0);
        }
    } // namespace

    scene_publisher::scene_publisher(world_state world, const std::size_t geometry_bytes) :
        world_{ std::move(world) },
        geometry_bytes_{ geometry_bytes }
    {}

    result<std::vector<scene_frame>> scene_publisher::step_messages(
        std::shared_ptr<const composed_state> state,
        const std::span<const protocol::timeline_event_entry> other_events,
        const std::span<const protocol::world_host::ideal_objects_record> objects)
    {
        std::vector<scene_frame> frames;
        std::uint64_t sequence = next_sequence_;
        result<void> outcome; // the first failure
        const auto frame_up = [&](scene_frame frame, const auto& message)
        {
            if (!outcome)
            {
                return;
            }
            auto encoded = network::encode_message(sequence, message);
            if (!encoded)
            {
                outcome = std::unexpected{ std::move(encoded).error() };
                return;
            }
            frame.frame = std::move(*encoded);
            frames.push_back(std::move(frame));
            ++sequence;
        };
        const auto add = [&](const world_scene_channel channel, const auto& message)
        { frame_up({ .channel = channel }, message); };

        // 02 §6's order
        const std::uint64_t k = state->step_index;
        const bool first_step = published_ == nullptr;
        std::vector<entity_at> entities = world_.entities(*state);
        entity_changes changes = changes_between(entities_, entities);
        if (!changes.operations.empty())
        {
            add(world_scene_channel::entity,
                protocol::entity_update{ .step_index = k, .operations = std::move(changes.operations) });
        }
        if (first_step && world_.tiles() != nullptr)
        {
            protocol::world_tiles tiles = *world_.tiles();
            tiles.step_index = k;
            add(world_scene_channel::tiles, tiles);
        }
        if (const protocol::transform_update transforms = transforms_of(changes, k, first_step);
            !transforms.transforms.empty())
        {
            add(world_scene_channel::transform, transforms);
        }
        for (const composed_vehicle& vehicle : state->vehicles)
        {
            add(world_scene_channel::vehicle,
                protocol::vehicle_state_update{ .step_index = k, .entity = vehicle.entity, .state = vehicle.state });
        }

        protocol::entity_properties properties{ .step_index = k, .updates = {} };
        protocol::timeline_event events{ .step_index = k, .events = {} };
        for (const entity_at* entity : changes.created)
        {
            if (!entity->description->properties.empty())
            {
                properties.updates.push_back(
                    { .entity = entity->id(), .set = entity->description->properties, .removed = {} });
            }
        }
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
        std::ranges::stable_sort(properties.updates, {}, &protocol::property_update::entity);
        if (!properties.updates.empty())
        {
            add(world_scene_channel::properties, properties);
        }

        for (const entity_at* entity : changes.created)
        {
            protocol::geometry_update update{ .step_index = k, .entity = entity->id() };
            std::size_t bytes = 0;
            for (const protocol::geometry_chunk& chunk : entity->description->geometry)
            {
                if (!update.chunks.empty() && bytes + bytes_of(chunk) > geometry_bytes_)
                {
                    add(world_scene_channel::geometry, update);
                    update.chunks.clear();
                    bytes = 0;
                }
                update.chunks.push_back(chunk);
                bytes += bytes_of(chunk);
            }
            if (!update.chunks.empty())
            {
                add(world_scene_channel::geometry, update);
            }
        }

        events.events.insert(events.events.end(), other_events.begin(), other_events.end());
        if (!events.events.empty())
        {
            add(world_scene_channel::event, events);
        }

        for (const protocol::world_host::ideal_objects_record& record : objects)
        {
            frame_up({ .objects_of = record.request.prefix.host_id }, record);
        }
        if (!outcome)
        {
            return std::unexpected{ std::move(outcome).error() };
        }

        next_sequence_ = sequence;
        entities_ = std::move(entities);
        published_ = std::move(state);
        return frames;
    }
} // namespace avis::world
