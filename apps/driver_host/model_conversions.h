#ifndef AVIS_DRIVER_HOST_MODEL_CONVERSIONS_H
#define AVIS_DRIVER_HOST_MODEL_CONVERSIONS_H

// The model interface's value types from the protocol's (docs/design/05a-driver-host.md §2): models know nothing of the
// protocol. The conversions to it come with their users (20.6, 20.7).

#include "driver_host/model/types.h"

#include "avis/error.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/world_host/registration.h"

namespace avis::driver_host
{
    // Fails with generic_error_kind::invalid_configuration when the anchor isn't a level-16 cell, the origin isn't
    // finite, or the datum's realisation is unknown
    result<model::run_frame> from_protocol(const network::protocol::run_frame& frame);

    // The orientation is normalised in double precision
    model::pose from_protocol(const network::protocol::pose& pose);
    model::vehicle_state from_protocol(const network::protocol::vehicle_state& state);

    // A sensor as subscribed and as the World answered
    model::sensor_info to_sensor_info(
        const network::protocol::world_host::sensor_subscription& subscription,
        const network::protocol::world_host::subscribed_sensor& effective);
} // namespace avis::driver_host

#endif
