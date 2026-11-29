#ifndef AVIS_WORLD_CONTACT_REPORT_H
#define AVIS_WORLD_CONTACT_REPORT_H

// How a vehicle's contacts and drivable area are reported on the scene stream (docs/design/05-world.md §7.3): from a
// vehicle's state k−1 and k, its timeline events and its collision.* properties. Contacts are reported, never
// resolved.
//
// - A contact pair is a vehicle and what it touches, (other, type): the world mesh (other = no_entity) as obstacle or
//   kerb, an actor, or another vehicle. A pair present in k and not in k−1 starts (contact_start), one present in
//   k−1 and not in k ends (contact_end), so a two-second scrape is one start and one end.
// - left_drivable / entered_drivable when on_drivable changes; no_ground when a footprint corner has no ground in k
//   and none had in k−1.
// - collision.state ("contact" or "none"), collision.other (the entity id of the deepest contact; 0 for the world
//   mesh or for none) and collision.type (its type, or "none"), only when they change; all three in the first state.
//
// Before step 0 a vehicle has no contacts, is on drivable ground and has ground under every corner. Pure: no thread.

#include "world/composed_state.h"

#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world_host/lockstep.h"

#include <optional>
#include <string_view>
#include <vector>

namespace avis::world
{
    std::string_view to_string(network::protocol::world_host::contact_type type) noexcept;

    // The vehicle's events from `previous` (nullptr: the first state) to `current`, in this order: the pairs that
    // ended, the pairs that started (each in (other, type) order), the drivable change, no_ground
    std::vector<network::protocol::timeline_event_entry>
        contact_events(const composed_vehicle* previous, const composed_vehicle& current);

    // The collision.* properties that changed from `previous` (nullptr: all of them), or nullopt when none did
    std::optional<network::protocol::property_update>
        collision_properties(const composed_vehicle* previous, const composed_vehicle& current);

    // The contact collision.* names: the deepest, then the lowest (type, other); nullptr without contacts
    const network::protocol::world_host::contact*
        deepest_contact(const std::vector<network::protocol::world_host::contact>& contacts) noexcept;
} // namespace avis::world

#endif
