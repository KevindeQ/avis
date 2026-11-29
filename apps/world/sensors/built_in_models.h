#ifndef AVIS_WORLD_SENSORS_BUILT_IN_MODELS_H
#define AVIS_WORLD_SENSORS_BUILT_IN_MODELS_H

// The sensor models this World is built with (docs/design/05-world.md §8): world_root registers them, describe
// advertises them, and the conformance suite (tests/world/test_sensor_conformance.cpp) tests every one of them. A new
// model is one more entry in the .cpp file (05 §2.2, open/closed).

#include "world/sensors/raycast_mesh.h"
#include "world/sensors/sensor_model_registry.h"

#include "avis/error.h"

#include <filesystem>
#include <optional>
#include <vector>

namespace avis::world::sensors
{
    // Without `raycast_mesh` (no DXR 1.1) the lidar is advertised but can't be created; such a World refuses every load
    // recorded_frames finds its recordings under `dataset_roots`.
    result<void> add_built_in_models(
        sensor_model_registry& registry,
        std::optional<raycast_mesh_gpu> raycast_mesh = {},
        std::vector<std::filesystem::path> dataset_roots = {});
} // namespace avis::world::sensors

#endif
