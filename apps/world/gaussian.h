#ifndef AVIS_WORLD_GAUSSIAN_H
#define AVIS_WORLD_GAUSSIAN_H

// Seeded noise for sensors and ideal_objects (docs/design/03-simulation-core.md §6): standard normal values by
// Box–Muller, since std::normal_distribution's are the library's choice (avis/simulation/random.h).

#include "avis/simulation/random.h"

#include <Eigen/Core>

#include <cmath>
#include <cstdint>
#include <numbers>

namespace avis::world
{
    class gaussian
    {
    public:
        explicit gaussian(const std::uint64_t seed) noexcept : engine_{ seed } {}

        double value() noexcept
        {
            const double u = (static_cast<double>(engine_()) + 1.0) * 0x1p-32; // (0, 1]
            const double v = static_cast<double>(engine_()) * 0x1p-32; // [0, 1)
            return std::sqrt(-2.0 * std::log(u)) * std::cos(2.0 * std::numbers::pi * v);
        }

        Eigen::Vector3d vector() noexcept
        {
            const double x = value();
            const double y = value();
            const double z = value();
            return { x, y, z };
        }

        // In [0, 1)
        double uniform() noexcept
        {
            return static_cast<double>(engine_()) * 0x1p-32;
        }

    private:
        simulation::pcg32 engine_;
    };
} // namespace avis::world

#endif
