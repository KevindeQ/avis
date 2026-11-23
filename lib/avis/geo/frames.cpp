#include "avis/geo/frames.h"

#include "avis/detail/check.h"

#include <cmath>
#include <format>
#include <numbers>

namespace avis::geo
{
    namespace
    {
        // Python's float %, as the twin's
        double floored_remainder(const double value, const double divisor) noexcept
        {
            double remainder = std::fmod(value, divisor);
            if (remainder != 0.0 && ((remainder < 0.0) != (divisor < 0.0)))
            {
                remainder += divisor;
            }
            return remainder;
        }

        Eigen::Vector3d
            grid_corner_ecef(const std::uint8_t level, const std::uint64_t x, const std::uint64_t y) noexcept
        {
            const std::uint64_t side = std::uint64_t{ 1 } << level;
            return to_ecef(grid_corner_geodetic(level, static_cast<double>(x % side), static_cast<double>(y)));
        }

        border_plane make_border_plane(const Eigen::Vector3d& first, const Eigen::Vector3d& second) noexcept
        {
            const Eigen::Vector3d midpoint_up = up_direction(to_geodetic((first + second) * 0.5));
            const Eigen::Vector3d normal = (second - first).cross(midpoint_up);
            return { first, normal / normal.norm() };
        }

        // The anchor's ENU → ECEF rotation as a matrix, and its origin
        struct anchor_basis
        {
            Eigen::Matrix3d rotation;
            Eigen::Vector3d translation;
        };

        anchor_basis basis_of(const cell_id anchor) noexcept
        {
            AVIS_CHECK("geo", anchor.level() == anchor_level, "anchor_frame: not an anchor cell (level 16)");
            const geodetic centre = cell_centre_geodetic(anchor);
            return { enu_basis(centre), to_ecef(centre) };
        }
    } // namespace

    // --- rigid_transform ---

    rigid_transform
        rigid_transform::from_matrix(const Eigen::Matrix3d& rotation, const Eigen::Vector3d& translation) noexcept
    {
        return { translation, matrix_to_quaternion(rotation) };
    }

    Eigen::Matrix3d rigid_transform::rotation_matrix() const noexcept
    {
        return rotation.toRotationMatrix();
    }

    Eigen::Vector3d rigid_transform::apply(const Eigen::Vector3d& point) const noexcept
    {
        return rotation * point + translation;
    }

    Eigen::Vector3d rigid_transform::apply_direction(const Eigen::Vector3d& direction) const noexcept
    {
        return rotation * direction;
    }

    rigid_transform rigid_transform::inverse() const noexcept
    {
        const Eigen::Quaterniond conjugate = rotation.conjugate();
        return { -(conjugate * translation), conjugate };
    }

    rigid_transform operator*(const rigid_transform& first, const rigid_transform& second) noexcept
    {
        return { first.rotation * second.translation + first.translation,
                 (first.rotation * second.rotation).normalized() };
    }

    Eigen::Quaterniond matrix_to_quaternion(const Eigen::Matrix3d& m) noexcept
    {
        const double trace = m(0, 0) + m(1, 1) + m(2, 2);
        Eigen::Vector4d wxyz;
        if (trace > 0.0)
        {
            const double s = 2.0 * std::sqrt(1.0 + trace);
            wxyz = { 0.25 * s, (m(2, 1) - m(1, 2)) / s, (m(0, 2) - m(2, 0)) / s, (m(1, 0) - m(0, 1)) / s };
        }
        else if (m(0, 0) > m(1, 1) && m(0, 0) > m(2, 2))
        {
            const double s = 2.0 * std::sqrt(1.0 + m(0, 0) - m(1, 1) - m(2, 2));
            wxyz = { (m(2, 1) - m(1, 2)) / s, 0.25 * s, (m(0, 1) + m(1, 0)) / s, (m(0, 2) + m(2, 0)) / s };
        }
        else if (m(1, 1) > m(2, 2))
        {
            const double s = 2.0 * std::sqrt(1.0 + m(1, 1) - m(0, 0) - m(2, 2));
            wxyz = { (m(0, 2) - m(2, 0)) / s, (m(0, 1) + m(1, 0)) / s, 0.25 * s, (m(1, 2) + m(2, 1)) / s };
        }
        else
        {
            const double s = 2.0 * std::sqrt(1.0 + m(2, 2) - m(0, 0) - m(1, 1));
            wxyz = { (m(1, 0) - m(0, 1)) / s, (m(0, 2) + m(2, 0)) / s, (m(1, 2) + m(2, 1)) / s, 0.25 * s };
        }
        wxyz /= wxyz.norm();
        if (wxyz[0] < 0.0)
        {
            wxyz = -wxyz;
        }
        return Eigen::Quaterniond{ wxyz[0], wxyz[1], wxyz[2], wxyz[3] };
    }

    double rotation_angle_between(const Eigen::Matrix3d& first, const Eigen::Matrix3d& second) noexcept
    {
        const Eigen::Matrix3d relative = first.transpose() * second;
        const double cosine = (relative.trace() - 1.0) / 2.0;
        const double sine = Eigen::Vector3d{ relative(2, 1) - relative(1, 2),
                                             relative(0, 2) - relative(2, 0),
                                             relative(1, 0) - relative(0, 1) }
                                .norm() /
                            2.0;
        return std::atan2(sine, cosine);
    }

    // --- Anchor frames and the run frame ---

    rigid_transform anchor_frame(const cell_id anchor) noexcept
    {
        const anchor_basis basis = basis_of(anchor);
        return rigid_transform::from_matrix(basis.rotation, basis.translation);
    }

    rigid_transform anchor_to_run(const cell_id anchor, const cell_id run_anchor) noexcept
    {
        const anchor_basis to_run = basis_of(run_anchor);
        const anchor_basis from_anchor = basis_of(anchor);
        const Eigen::Matrix3d rotation_transposed = to_run.rotation.transpose();
        return rigid_transform::from_matrix(
            rotation_transposed * from_anchor.rotation,
            rotation_transposed * (from_anchor.translation - to_run.translation));
    }

    Eigen::Vector3d geodetic_to_anchor(const geodetic& point, const cell_id anchor) noexcept
    {
        const anchor_basis basis = basis_of(anchor);
        return basis.rotation.transpose() * (to_ecef(point) - basis.translation);
    }

    geodetic anchor_to_geodetic(const Eigen::Vector3d& point_in_anchor, const cell_id anchor) noexcept
    {
        const anchor_basis basis = basis_of(anchor);
        return to_geodetic(basis.rotation * point_in_anchor + basis.translation);
    }

    result<run_frame> make_run_frame(const cell_id cell, const datum datum)
    {
        if (cell.level() < anchor_level)
        {
            return std::unexpected(make_error(
                generic_error_kind::invalid_configuration,
                std::format("{} is coarser than an anchor cell (level {})", cell.to_string(), anchor_level)));
        }
        const cell_id anchor = cell.ancestor(anchor_level);
        return run_frame{ anchor, cell_centre_geodetic(anchor), datum };
    }

    double distance_from_run_anchor(const Eigen::Vector3d& point_in_run) noexcept
    {
        return std::hypot(point_in_run.x(), point_in_run.y());
    }

    // --- Tiles and borders ---

    std::array<Eigen::Vector3d, 4> tile_corners_ecef(const cell_id tile) noexcept
    {
        const std::uint8_t level = tile.level();
        const std::uint64_t x = tile.x();
        const std::uint64_t y = tile.y();
        return { grid_corner_ecef(level, x, y + 1),
                 grid_corner_ecef(level, x + 1, y + 1),
                 grid_corner_ecef(level, x + 1, y),
                 grid_corner_ecef(level, x, y) };
    }

    double border_plane::signed_distance(const Eigen::Vector3d& point_ecef) const noexcept
    {
        return normal.dot(point_ecef - point);
    }

    border_plane meridian_border(const std::uint8_t level, const std::uint64_t x, const std::uint64_t y) noexcept
    {
        return make_border_plane(grid_corner_ecef(level, x, y), grid_corner_ecef(level, x, y + 1));
    }

    border_plane parallel_border(const std::uint8_t level, const std::uint64_t x, const std::uint64_t y) noexcept
    {
        return make_border_plane(grid_corner_ecef(level, x, y), grid_corner_ecef(level, x + 1, y));
    }

    std::array<border_plane, 4> tile_border_planes(const cell_id tile) noexcept
    {
        const std::uint8_t level = tile.level();
        const std::uint64_t x = tile.x();
        const std::uint64_t y = tile.y();
        return { meridian_border(level, x, y),
                 meridian_border(level, x + 1, y),
                 parallel_border(level, x, y),
                 parallel_border(level, x, y + 1) };
    }

    cell_id owning_tile_ecef(const Eigen::Vector3d& point_ecef, const std::uint8_t level) noexcept
    {
        const cell_id guess = cell_id::containing(to_geodetic(point_ecef), level);
        const std::uint8_t used_level = guess.level();
        const std::uint64_t side = std::uint64_t{ 1 } << used_level;
        std::uint64_t x = guess.x();
        std::uint64_t y = guess.y();

        // The column: on the west border or east of it (distance ≤ 0, the normal points west), strictly west of
        // the east border
        for (std::uint64_t step = 0; step < side; ++step)
        {
            if (meridian_border(used_level, x, y).signed_distance(point_ecef) > 0.0)
            {
                x = (x + side - 1) % side;
            }
            else if (meridian_border(used_level, x + 1, y).signed_distance(point_ecef) <= 0.0)
            {
                x = (x + 1) % side;
            }
            else
            {
                break;
            }
        }

        // The row, in that column: on the north border or south of it (the normal points south), strictly north of
        // the south border
        for (std::uint64_t step = 0; step < side; ++step)
        {
            if (y > 0 && parallel_border(used_level, x, y).signed_distance(point_ecef) < 0.0)
            {
                --y;
            }
            else if (y < side - 1 && parallel_border(used_level, x, y + 1).signed_distance(point_ecef) >= 0.0)
            {
                ++y;
            }
            else
            {
                break;
            }
        }

        return *cell_id::from_xyz(used_level, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));
    }

    cell_id owning_tile(const Eigen::Vector3d& point_in_anchor, const cell_id anchor, const std::uint8_t level) noexcept
    {
        const anchor_basis basis = basis_of(anchor);
        return owning_tile_ecef(basis.rotation * point_in_anchor + basis.translation, level);
    }

    // --- Yaw and heading ---

    double yaw_to_heading_deg(const double yaw_rad) noexcept
    {
        const double heading = floored_remainder(90.0 - degrees(yaw_rad), 360.0);
        return heading == 360.0 ? 0.0 : heading;
    }

    double heading_deg_to_yaw(const double heading_deg) noexcept
    {
        const double yaw = std::remainder(radians(90.0 - heading_deg), 2.0 * std::numbers::pi);
        return yaw == -std::numbers::pi ? std::numbers::pi : yaw;
    }
} // namespace avis::geo
