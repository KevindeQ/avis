#include "avis/geo/geodetic.h"

#include <cmath>
#include <numbers>

namespace avis::geo
{
    namespace
    {
        double prime_vertical_radius(const double sin_latitude) noexcept
        {
            return wgs84_semi_major_axis_m / std::sqrt(1.0 - wgs84_eccentricity_squared * sin_latitude * sin_latitude);
        }
    } // namespace

    double degrees(const double radians) noexcept
    {
        return radians * (180.0 / std::numbers::pi);
    }

    double radians(const double degrees) noexcept
    {
        return degrees * (std::numbers::pi / 180.0);
    }

    Eigen::Vector3d to_ecef(const geodetic& point) noexcept
    {
        const double latitude = radians(point.latitude_deg);
        const double longitude = radians(point.longitude_deg);
        const double sin_latitude = std::sin(latitude);
        const double cos_latitude = std::cos(latitude);
        const double radius = prime_vertical_radius(sin_latitude);
        const double horizontal = (radius + point.height_m) * cos_latitude;
        return { horizontal * std::cos(longitude),
                 horizontal * std::sin(longitude),
                 (radius * (1.0 - wgs84_eccentricity_squared) + point.height_m) * sin_latitude };
    }

    geodetic to_geodetic(const Eigen::Vector3d& ecef) noexcept
    {
        const double x = ecef.x();
        const double y = ecef.y();
        const double z = ecef.z();
        const double longitude = std::atan2(y, x);
        const double horizontal = std::hypot(x, y);

        double latitude = std::atan2(z, horizontal * (1.0 - wgs84_eccentricity_squared));
        for (int iteration = 0; iteration < 32; ++iteration)
        {
            const double sin_latitude = std::sin(latitude);
            const double next = std::atan2(
                z + wgs84_eccentricity_squared * prime_vertical_radius(sin_latitude) * sin_latitude, horizontal);
            if (next == latitude)
            {
                break;
            }
            latitude = next;
        }

        const double sin_latitude = std::sin(latitude);
        const double cos_latitude = std::cos(latitude);
        // Projecting onto the normal is stable at every latitude, unlike p / cos φ − N
        const double height =
            horizontal * cos_latitude + z * sin_latitude -
            prime_vertical_radius(sin_latitude) * (1.0 - wgs84_eccentricity_squared * sin_latitude * sin_latitude);
        return { degrees(latitude), degrees(longitude), height };
    }

    Eigen::Matrix3d enu_basis(const geodetic& point) noexcept
    {
        const double latitude = radians(point.latitude_deg);
        const double longitude = radians(point.longitude_deg);
        const double sin_latitude = std::sin(latitude);
        const double cos_latitude = std::cos(latitude);
        const double sin_longitude = std::sin(longitude);
        const double cos_longitude = std::cos(longitude);
        Eigen::Matrix3d basis;
        basis.col(0) = Eigen::Vector3d{ -sin_longitude, cos_longitude, 0.0 };
        basis.col(1) = Eigen::Vector3d{ -sin_latitude * cos_longitude, -sin_latitude * sin_longitude, cos_latitude };
        basis.col(2) = Eigen::Vector3d{ cos_latitude * cos_longitude, cos_latitude * sin_longitude, sin_latitude };
        return basis;
    }

    Eigen::Vector3d up_direction(const geodetic& point) noexcept
    {
        return enu_basis(point).col(2);
    }
} // namespace avis::geo
