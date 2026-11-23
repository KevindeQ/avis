#ifndef AVIS_GEO_GEODETIC_H
#define AVIS_GEO_GEODETIC_H

// Geodetic coordinates on the WGS84 ellipsoid and the datum they're given in (docs/design/04a-mesh-world.md §2.1, §4).
// Heights are ellipsoidal, angles in degrees. Every Cartesian frame is right-handed, z up, in metres (04a §2.2).
//
// The Python twin is tools/world-builder/src/avis_world/geo.py; both are checked against
// tests/data/geo/golden_vectors.json.

#include <Eigen/Dense>

#include <cstdint>

namespace avis::geo
{
    // --- WGS84 ---

    inline constexpr double wgs84_semi_major_axis_m = 6'378'137.0;
    inline constexpr double wgs84_flattening = 1.0 / 298.257223563;
    inline constexpr double wgs84_semi_minor_axis_m = wgs84_semi_major_axis_m * (1.0 - wgs84_flattening);
    inline constexpr double wgs84_eccentricity_squared = wgs84_flattening * (2.0 - wgs84_flattening);

    // A point on or above the WGS84 ellipsoid
    struct geodetic
    {
        double latitude_deg = 0.0;
        double longitude_deg = 0.0;
        double height_m = 0.0; // ellipsoidal

        bool operator==(const geodetic&) const = default;
    };

    // The terrestrial reference frame a datum is realised in
    enum class realisation : std::uint8_t
    {
        itrf2020 = 1
    };

    // The realisation and the epoch (decimal year) coordinates are given in (04a §2.1)
    struct datum
    {
        geo::realisation realisation = geo::realisation::itrf2020;
        double epoch = 2020.0;

        bool operator==(const datum&) const = default;
    };

    inline constexpr datum default_datum{};

    // Geodetic → ECEF, metres
    Eigen::Vector3d to_ecef(const geodetic& point) noexcept;

    // ECEF → geodetic by fixed-point iteration on the latitude, latitude = atan2(z + e²N sin φ, p), with the height
    // along the normal (stable at the poles). Accurate to well below 0.1 mm; the centre of the Earth gives latitude 0.
    geodetic to_geodetic(const Eigen::Vector3d& ecef) noexcept;

    // The ENU axes at a point as the columns of a matrix in ECEF (the ENU → ECEF rotation)
    Eigen::Matrix3d enu_basis(const geodetic& point) noexcept;

    // The ellipsoid normal at a point, in ECEF
    Eigen::Vector3d up_direction(const geodetic& point) noexcept;

    double degrees(double radians) noexcept;
    double radians(double degrees) noexcept;
} // namespace avis::geo

#endif
