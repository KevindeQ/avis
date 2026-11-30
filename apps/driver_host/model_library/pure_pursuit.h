#ifndef AVIS_DRIVER_HOST_MODEL_LIBRARY_PURE_PURSUIT_H
#define AVIS_DRIVER_HOST_MODEL_LIBRARY_PURE_PURSUIT_H

// Pure pursuit (docs/design/05a-driver-host.md §5.4): the steering that drives the rear axle along a circle to a target
// point, usually the route's a look-ahead distance ahead (route_follower::point_at).

#include "driver_host/model/types.h"

#include <Eigen/Core>

namespace avis::driver_host::model_library
{
    // The road-wheel angle, left positive, for a vehicle at `vehicle` (run frame) and a run-frame target; not limited.
    // 0 for a target at the rear axle.
    double pure_pursuit(const model::pose& vehicle, const Eigen::Vector3d& target, double wheelbase) noexcept;
} // namespace avis::driver_host::model_library

#endif
