#ifndef AVIS_WORLD_SENSORS_SAMPLE_FRAMING_H
#define AVIS_WORLD_SENSORS_SAMPLE_FRAMING_H

// A sensor output as the sample that goes out (docs/design/02a-world-host-protocol.md §5.1): its header and its frame,
// for lockstep samples and captures alike. Pure: no thread.

#include "world/composed_state.h"
#include "world/sensors/sensor_model.h"
#include "world/step_wiring.h"
#include "world/subscriptions.h"

#include "avis/error.h"
#include "avis/geo/frames.h"

#include <cstdint>

namespace avis::world::sensors
{
    // Fills the header, at the output's pose or else the capture's, and frames the payload, which it takes out of
    // `output`. Without a payload the output becomes no_data and the frame an empty payload of the sensor's kind. Fails
    // for a payload of another kind than the sensor's.
    result<captured_frame> frame_sample(
        sensor_output& output,
        const run_sensor& sensor,
        const composed_state& state,
        const geo::rigid_transform& capture_pose,
        std::uint64_t sequence);
} // namespace avis::world::sensors

#endif
