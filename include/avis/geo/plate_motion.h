#ifndef AVIS_GEO_PLATE_MOTION_H
#define AVIS_GEO_PLATE_MOTION_H

// Epoch shifts with the ITRF2020 plate-motion model (docs/design/04a-mesh-world.md §2.1): a point fixed to a plate
// moves by ω × X per year, with the plate's Euler pole (Altamimi et al., 2023, "ITRF2020 plate motion model"). The
// model's origin rate bias is left out: it moves every point by the same sub-millimetre-per-year offset, which cancels
// within a world. Used when recordings years apart are merged (milestone 5); tested now.

#include "avis/geo/geodetic.h"

#include <Eigen/Dense>

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace avis::geo
{
    // The plates Avis's data can lie on; adding one is an entry here and a row in plate_rotation_rates
    enum class plate : std::uint8_t
    {
        eurasia
    };

    struct plate_rotation_rate
    {
        geo::plate plate = geo::plate::eurasia;
        std::string_view name; // as in the golden vectors and the Python twin
        std::array<double, 3> omega_mas_per_year{}; // (ωx, ωy, ωz), milliarcseconds per year
    };

    // The model's table, one row per plate, in enumeration order
    std::span<const plate_rotation_rate> plate_rotation_rates() noexcept;

    // The plate's velocity at an ECEF point, metres per year: ω × X
    Eigen::Vector3d
        plate_velocity_ecef(const Eigen::Vector3d& point_ecef, geo::plate plate = geo::plate::eurasia) noexcept;

    // Moves a point fixed to a plate from one epoch (decimal year) to another, linearly
    geodetic shift_epoch(
        const geodetic& point, double from_epoch, double to_epoch, geo::plate plate = geo::plate::eurasia) noexcept;
} // namespace avis::geo

#endif
