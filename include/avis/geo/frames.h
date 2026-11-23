#ifndef AVIS_GEO_FRAMES_H
#define AVIS_GEO_FRAMES_H

// Rigid transforms, anchor frames, the run frame, tile corners and borders, and yaw ↔ heading
// (docs/design/04a-mesh-world.md §2.1, §2.3, §3.4, §3.5).
//
// - An anchor frame is ENU at the centre of a level-16 cell's Mercator square, on the ellipsoid (height 0).
// - The run frame is the anchor frame of the run's anchor cell, the only origin at run time.
// - A tile's corners are computed once, in f64 ECEF, from the grid positions alone, so neighbours share bit-identical
//   corners. Each border is the vertical plane through an edge's corners that contains the up direction at the
//   chord's midpoint; a tile owns its west and north borders (like cell_id::containing).

#include "avis/error.h"
#include "avis/geo/cell_id.h"
#include "avis/geo/geodetic.h"

#include <Eigen/Dense>
#include <Eigen/Geometry>

#include <array>
#include <cstdint>

namespace avis::geo
{
    // x ↦ rotation · x + translation, in f64. The rotation is a unit quaternion.
    struct rigid_transform
    {
        Eigen::Vector3d translation = Eigen::Vector3d::Zero();
        Eigen::Quaterniond rotation = Eigen::Quaterniond::Identity();

        static rigid_transform identity() noexcept
        {
            return {};
        }

        // From a proper orthonormal matrix, through a quaternion with w ≥ 0 (Shepperd's method, as the Python twin)
        static rigid_transform
            from_matrix(const Eigen::Matrix3d& rotation, const Eigen::Vector3d& translation) noexcept;

        Eigen::Matrix3d rotation_matrix() const noexcept;

        Eigen::Vector3d apply(const Eigen::Vector3d& point) const noexcept;
        Eigen::Vector3d apply_direction(const Eigen::Vector3d& direction) const noexcept;

        rigid_transform inverse() const noexcept;

        // (a * b).apply(x) == a.apply(b.apply(x))
        friend rigid_transform operator*(const rigid_transform& first, const rigid_transform& second) noexcept;
    };

    // Shepperd's method: divides by the largest of w, x, y, z. The result is normalised with w ≥ 0.
    Eigen::Quaterniond matrix_to_quaternion(const Eigen::Matrix3d& rotation) noexcept;

    // The angle in radians of the rotation from first to second
    double rotation_angle_between(const Eigen::Matrix3d& first, const Eigen::Matrix3d& second) noexcept;

    // --- Anchor frames and the run frame (04a §2.3, §3.4) ---

    // The anchor's ENU frame → ECEF. anchor is a level-16 cell (a debug check; any other cell gives the ENU frame at
    // its centre).
    rigid_transform anchor_frame(cell_id anchor) noexcept;

    // Anchor frame → run frame (the run anchor's ENU frame); both are level-16 cells
    rigid_transform anchor_to_run(cell_id anchor, cell_id run_anchor) noexcept;

    Eigen::Vector3d geodetic_to_anchor(const geodetic& point, cell_id anchor) noexcept;
    geodetic anchor_to_geodetic(const Eigen::Vector3d& point_in_anchor, cell_id anchor) noexcept;

    // The one frame a run computes in (04a §2.3), as the World reports it in its load reply (02 §5.5)
    struct run_frame
    {
        cell_id anchor;
        geodetic origin_wgs84;
        geo::datum datum;

        bool operator==(const run_frame&) const = default;
    };

    // The run frame of the anchor cell containing cell, which is at anchor_level or finer. Fails with
    // generic_error_kind::invalid_configuration for a coarser cell.
    result<run_frame> make_run_frame(cell_id cell, datum datum = default_datum);

    // A run stays within this distance of its anchor; the World warns beyond (04a §2.3)
    inline constexpr double run_frame_warning_distance_m = 10'000.0;

    // The horizontal distance of a run-frame point from the run frame's origin
    double distance_from_run_anchor(const Eigen::Vector3d& point_in_run) noexcept;

    // --- Tiles and borders (04a §3.5) ---

    // The cell's corners on the ellipsoid in f64 ECEF: south-west, south-east, north-east, north-west
    // (counter-clockwise seen from above)
    std::array<Eigen::Vector3d, 4> tile_corners_ecef(cell_id tile) noexcept;

    // A vertical border plane. signed_distance is positive on the side the normal points to: west of a meridian
    // edge, south of a parallel edge.
    struct border_plane
    {
        Eigen::Vector3d point = Eigen::Vector3d::Zero(); // the edge's first corner, in ECEF
        Eigen::Vector3d normal = Eigen::Vector3d::UnitX();

        double signed_distance(const Eigen::Vector3d& point_ecef) const noexcept;
    };

    // The edge of column x between rows y and y + 1 (the west edge of cell (x, y)), built north to south. Columns
    // wrap at the antimeridian.
    border_plane meridian_border(std::uint8_t level, std::uint64_t x, std::uint64_t y) noexcept;

    // The edge of row y between columns x and x + 1 (the north edge of cell (x, y)), built west to east
    border_plane parallel_border(std::uint8_t level, std::uint64_t x, std::uint64_t y) noexcept;

    // West, east, north, south
    std::array<border_plane, 4> tile_border_planes(cell_id tile) noexcept;

    // The tile at level that owns an ECEF point: the column is decided by the meridian planes first, then the row by
    // that column's parallel planes, so every point has exactly one owner
    cell_id owning_tile_ecef(const Eigen::Vector3d& point_ecef, std::uint8_t level = leaf_level) noexcept;

    // The tile at level that owns a point given in an anchor frame
    cell_id
        owning_tile(const Eigen::Vector3d& point_in_anchor, cell_id anchor, std::uint8_t level = leaf_level) noexcept;

    // --- Yaw and heading (04a §2.1 rule 4) ---

    // Yaw (counter-clockwise from east, radians) → compass heading (clockwise from north), degrees in [0, 360)
    double yaw_to_heading_deg(double yaw_rad) noexcept;

    // Compass heading → yaw in (−π, π]
    double heading_deg_to_yaw(double heading_deg) noexcept;
} // namespace avis::geo

#endif
