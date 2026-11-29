#ifndef AVIS_DRIVER_HOST_MODEL_CONVERSIONS_H
#define AVIS_DRIVER_HOST_MODEL_CONVERSIONS_H

// The model interface's value types from the protocol's (docs/design/05a-driver-host.md §2): models know nothing of the
// protocol. Conversions of a World's reply fail with protocol_error_kind::invalid_value when its parts don't fit.

#include "driver_host/model/privileged_world.h"
#include "driver_host/model/types.h"
#include "driver_host/model/world_services.h"

#include "avis/error.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world_host/lockstep.h"
#include "avis/network/protocol/world_host/privileged.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/network/protocol/world_host/world_services.h"

#include <optional>
#include <span>
#include <vector>

namespace avis::driver_host
{
    // Fails with generic_error_kind::invalid_configuration when the anchor isn't a level-16 cell, the origin isn't
    // finite, or the datum's realisation is unknown
    result<model::run_frame> from_protocol(const network::protocol::run_frame& frame);

    // The orientation is normalised in double precision
    model::pose from_protocol(const network::protocol::pose& pose);
    model::vehicle_state from_protocol(const network::protocol::vehicle_state& state);

    // What the host reports (02a §3.2), not checked: check_vehicle_report does
    network::protocol::vehicle_state to_protocol(const model::vehicle_state& state);

    model::contact from_protocol(const network::protocol::world_host::contact& contact) noexcept;
    model::sensor_kind from_protocol(network::protocol::world_host::sensor_kind kind) noexcept;

    // A sensor as subscribed and as the World answered
    model::sensor_info to_sensor_info(
        const network::protocol::world_host::sensor_subscription& subscription,
        const network::protocol::world_host::subscribed_sensor& effective);

    // ---- World requests (02a §6, §7)

    result<model::world_description> from_protocol(network::protocol::world_host::world_info_reply reply);

    // nullopt for no_ground
    std::optional<model::ground_sample> from_protocol(const network::protocol::world_host::ground_sample& sample);

    result<model::route> from_protocol(network::protocol::world_host::route_reply reply);

    // Each handle with its anchor's transform
    result<std::vector<model::tile_handle>> from_protocol(
        std::span<const network::protocol::world_host::tile_handle> tiles,
        std::span<const network::protocol::tile_anchor> anchors);

    result<model::tile_mesh> from_protocol(network::protocol::world_host::tile_payload payload);

    model::ideal_objects from_protocol(const network::protocol::world_host::ideal_objects_reply& reply);

    network::protocol::pose to_protocol(const model::pose& pose);
    network::keys::tile_filter to_protocol(model::tile_filter filter) noexcept;
    network::protocol::world_host::region to_protocol(const model::region& region);
    // Without the prefix
    network::protocol::world_host::ideal_objects_request to_protocol(const model::ideal_objects_request& request);
} // namespace avis::driver_host

#endif
