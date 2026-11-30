#include "driver_host/model_library/pure_pursuit.h"

#include <cmath>

namespace avis::driver_host::model_library
{
    double pure_pursuit(const model::pose& vehicle, const Eigen::Vector3d& target, const double wheelbase) noexcept
    {
        const Eigen::Vector2d local = (vehicle.orientation.conjugate() * (target - vehicle.position)).head<2>();
        const double squared = local.squaredNorm();
        if (squared < 1e-12)
        {
            return 0.0;
        }
        return std::atan(wheelbase * 2.0 * local.y() / squared);
    }
} // namespace avis::driver_host::model_library
