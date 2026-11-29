#include "world/sensors/built_in_models.h"

#include "world/sensors/ideal_gnss_imu.h"

namespace avis::world::sensors
{
    result<void> add_built_in_models(sensor_model_registry& registry)
    {
        return registry.add(ideal_gnss_imu_descriptor());
    }
} // namespace avis::world::sensors
