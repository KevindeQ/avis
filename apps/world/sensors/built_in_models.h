#ifndef AVIS_WORLD_SENSORS_BUILT_IN_MODELS_H
#define AVIS_WORLD_SENSORS_BUILT_IN_MODELS_H

// The sensor models this World is built with (docs/design/05-world.md §8): world_root registers them, describe
// advertises them, and the conformance suite (tests/world/test_sensor_conformance.cpp) tests every one of them. A new
// model is one more entry in the .cpp file (05 §2.2, open/closed).

#include "world/sensors/sensor_model_registry.h"

#include "avis/error.h"

namespace avis::world::sensors
{
    result<void> add_built_in_models(sensor_model_registry& registry);
} // namespace avis::world::sensors

#endif
