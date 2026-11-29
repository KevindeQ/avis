#include "world/sensors/built_in_models.h"

#include "world/sensors/ideal_gnss_imu.h"
#include "world/sensors/recorded_frames.h"

#include <utility>

namespace avis::world::sensors
{
    result<void> add_built_in_models(
        sensor_model_registry& registry,
        const std::optional<raycast_mesh_gpu> raycast_mesh,
        std::vector<std::filesystem::path> dataset_roots)
    {
        if (auto added = registry.add(ideal_gnss_imu_descriptor()); !added)
        {
            return added;
        }
        if (auto added = registry.add(raycast_mesh_descriptor(raycast_mesh)); !added)
        {
            return added;
        }
        return registry.add(recorded_frames_descriptor(std::move(dataset_roots)));
    }
} // namespace avis::world::sensors
