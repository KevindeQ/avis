#include "world/sensors/built_in_models.h"

#include "world/sensors/ideal_gnss_imu.h"

namespace avis::world::sensors
{
    result<void>
        add_built_in_models(sensor_model_registry& registry, const std::optional<raycast_mesh_gpu> raycast_mesh)
    {
        if (auto added = registry.add(ideal_gnss_imu_descriptor()); !added)
        {
            return added;
        }
        return registry.add(raycast_mesh_descriptor(raycast_mesh));
    }
} // namespace avis::world::sensors
