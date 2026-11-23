#include "avis/geo/plate_motion.h"

#include <numbers>

namespace avis::geo
{
    namespace
    {
        constexpr double milliarcsecond_rad = std::numbers::pi / (180.0 * 3600.0 * 1000.0);

        // ITRF2020-PMM (Altamimi et al., 2023), in enumeration order
        constexpr std::array<plate_rotation_rate, 1> rates{ {
            { plate::eurasia, "eurasia", { -0.085, -0.519, 0.753 } },
        } };
    } // namespace

    std::span<const plate_rotation_rate> plate_rotation_rates() noexcept
    {
        return rates;
    }

    Eigen::Vector3d plate_velocity_ecef(const Eigen::Vector3d& point_ecef, const geo::plate plate) noexcept
    {
        const std::array<double, 3>& omega = rates[static_cast<std::size_t>(plate)].omega_mas_per_year;
        const Eigen::Vector3d omega_rad{ omega[0] * milliarcsecond_rad,
                                         omega[1] * milliarcsecond_rad,
                                         omega[2] * milliarcsecond_rad };
        return omega_rad.cross(point_ecef);
    }

    geodetic shift_epoch(
        const geodetic& point, const double from_epoch, const double to_epoch, const geo::plate plate) noexcept
    {
        const Eigen::Vector3d ecef = to_ecef(point);
        return to_geodetic(ecef + plate_velocity_ecef(ecef, plate) * (to_epoch - from_epoch));
    }
} // namespace avis::geo
