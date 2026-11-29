#include "world/contact_report.h"

#include <algorithm>
#include <cstdint>
#include <format>
#include <iterator>
#include <string>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        using pair_key = std::pair<protocol::entity_id, wh::contact_type>;

        std::vector<pair_key> pairs_of(const composed_vehicle* vehicle)
        {
            std::vector<pair_key> pairs;
            if (vehicle != nullptr)
            {
                for (const wh::contact& contact : vehicle->contacts)
                {
                    pairs.emplace_back(contact.other, contact.type);
                }
            }
            std::ranges::sort(pairs);
            const auto [first, last] = std::ranges::unique(pairs);
            pairs.erase(first, last);
            return pairs;
        }

        std::string touched(const pair_key& pair)
        {
            return pair.first == protocol::no_entity ?
                       std::format("the world mesh ({})", to_string(pair.second)) :
                       std::format("entity {} ({})", pair.first, to_string(pair.second));
        }

        protocol::timeline_event_entry
            event(const protocol::timeline_event_kind kind, const composed_vehicle& vehicle, std::string message)
        {
            return { .kind = kind,
                     .host_id = vehicle.host_id,
                     .entity = vehicle.entity,
                     .other = protocol::no_entity,
                     .name = {},
                     .message = std::move(message) };
        }

        protocol::property_entry text(std::string key, std::string value)
        {
            return { .key = std::move(key), .value = { .value = std::move(value) }, .unit = {} };
        }

        struct collision_view
        {
            std::string state = "none";
            std::int64_t other = 0;
            std::string type = "none";
        };

        collision_view collision_of(const composed_vehicle& vehicle)
        {
            collision_view view;
            if (const wh::contact* contact = deepest_contact(vehicle.contacts))
            {
                view.state = "contact";
                view.other = static_cast<std::int64_t>(contact->other);
                view.type = std::string{ to_string(contact->type) };
            }
            return view;
        }
    } // namespace

    std::string_view to_string(const wh::contact_type type) noexcept
    {
        switch (type)
        {
        case wh::contact_type::obstacle:
            return "obstacle";
        case wh::contact_type::kerb:
            return "kerb";
        case wh::contact_type::actor:
            return "actor";
        case wh::contact_type::vehicle:
            return "vehicle";
        }
        return "unknown";
    }

    const wh::contact* deepest_contact(const std::vector<wh::contact>& contacts) noexcept
    {
        const wh::contact* best = nullptr;
        for (const wh::contact& contact : contacts)
        {
            if (best == nullptr || contact.depth > best->depth ||
                (contact.depth == best->depth &&
                 std::pair{ contact.type, contact.other } < std::pair{ best->type, best->other }))
            {
                best = &contact;
            }
        }
        return best;
    }

    std::vector<protocol::timeline_event_entry>
        contact_events(const composed_vehicle* previous, const composed_vehicle& current)
    {
        std::vector<protocol::timeline_event_entry> events;
        const std::vector<pair_key> before = pairs_of(previous);
        const std::vector<pair_key> now = pairs_of(&current);

        const auto add_pairs = [&](const std::vector<pair_key>& from,
                                   const std::vector<pair_key>& without,
                                   const protocol::timeline_event_kind kind,
                                   const std::string_view verb)
        {
            std::vector<pair_key> changed;
            std::ranges::set_difference(from, without, std::back_inserter(changed));
            for (const pair_key& pair : changed)
            {
                protocol::timeline_event_entry entry =
                    event(kind, current, std::format("{} {} {}", current.host_id, verb, touched(pair)));
                entry.other = pair.first;
                entry.name = std::string{ to_string(pair.second) };
                events.push_back(std::move(entry));
            }
        };
        add_pairs(before, now, protocol::timeline_event_kind::contact_end, "no longer touches");
        add_pairs(now, before, protocol::timeline_event_kind::contact_start, "touches");

        const bool was_on_drivable = previous == nullptr || previous->on_drivable;
        if (was_on_drivable && !current.on_drivable)
        {
            events.push_back(event(
                protocol::timeline_event_kind::left_drivable,
                current,
                std::format("{} left the drivable area", current.host_id)));
        }
        else if (!was_on_drivable && current.on_drivable)
        {
            events.push_back(event(
                protocol::timeline_event_kind::entered_drivable,
                current,
                std::format("{} entered the drivable area", current.host_id)));
        }

        const bool had_no_ground = previous != nullptr && previous->no_ground;
        if (!had_no_ground && current.no_ground)
        {
            events.push_back(event(
                protocol::timeline_event_kind::no_ground,
                current,
                std::format("{} has no ground under a corner of its footprint", current.host_id)));
        }
        return events;
    }

    std::optional<protocol::property_update>
        collision_properties(const composed_vehicle* previous, const composed_vehicle& current)
    {
        const collision_view now = collision_of(current);
        const std::optional<collision_view> before =
            previous == nullptr ? std::nullopt : std::optional{ collision_of(*previous) };

        protocol::property_update update{ .entity = current.entity, .set = {}, .removed = {} };
        if (!before || before->state != now.state)
        {
            update.set.push_back(text("collision.state", now.state));
        }
        if (!before || before->other != now.other)
        {
            update.set.push_back({ .key = "collision.other", .value = { .value = now.other }, .unit = {} });
        }
        if (!before || before->type != now.type)
        {
            update.set.push_back(text("collision.type", now.type));
        }
        if (update.set.empty())
        {
            return std::nullopt;
        }
        return update;
    }
} // namespace avis::world
