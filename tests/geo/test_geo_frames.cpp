// Anchor frames, tile borders and ownership, transforms and geodetic round trips
// (docs/tasks/16-geo-and-world-assets.md §16.1)

#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/geo/geodetic.h"
#include "avis/geo/plate_motion.h"

#include <Eigen/Dense>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <random>

using namespace avis;
using namespace avis::geo;

namespace
{
    const geodetic karlsruhe{ 49.0069, 8.4037, 115.0 };

    cell_id make(const std::uint8_t level, const std::uint32_t x, const std::uint32_t y)
    {
        const result<cell_id> cell = cell_id::from_xyz(level, x, y);
        REQUIRE(cell.has_value());
        return *cell;
    }

    cell_id karlsruhe_anchor()
    {
        return cell_id::containing(karlsruhe, anchor_level);
    }
} // namespace

TEST_CASE("geo frames: geodetic ↔ ECEF round trips within 0.1 mm", "[geo][unit]")
{
    std::mt19937_64 random{ 2020 };
    std::uniform_real_distribution<double> latitude{ -90.0, 90.0 };
    std::uniform_real_distribution<double> longitude{ -180.0, 180.0 };
    std::uniform_real_distribution<double> height{ -500.0, 10'000.0 };
    for (int sample = 0; sample < 2000; ++sample)
    {
        const geodetic point{ latitude(random), longitude(random), height(random) };
        const Eigen::Vector3d ecef = to_ecef(point);
        const geodetic back = to_geodetic(ecef);
        INFO(point.latitude_deg << ", " << point.longitude_deg << ", " << point.height_m);
        CHECK((to_ecef(back) - ecef).norm() < 1e-4);
        CHECK(std::abs(back.height_m - point.height_m) < 1e-4);
    }

    // The ENU basis is orthonormal and right-handed, up along the normal
    const Eigen::Matrix3d basis = enu_basis(karlsruhe);
    CHECK((basis.transpose() * basis - Eigen::Matrix3d::Identity()).norm() < 1e-15);
    CHECK(std::abs(basis.determinant() - 1.0) < 1e-15);
    const Eigen::Vector3d raised =
        to_ecef({ karlsruhe.latitude_deg, karlsruhe.longitude_deg, karlsruhe.height_m + 1.0 });
    CHECK((raised - to_ecef(karlsruhe) - up_direction(karlsruhe)).norm() < 1e-8);
}

TEST_CASE("geo frames: neighbouring anchors differ by about 0.005° at Karlsruhe", "[geo][unit]")
{
    const cell_id anchor = karlsruhe_anchor();
    CHECK(anchor.to_string() == "16/34297/22504");
    for (const cell_id neighbour :
         { make(anchor_level, anchor.x() + 1, anchor.y()), make(anchor_level, anchor.x(), anchor.y() + 1) })
    {
        INFO(neighbour.to_string());
        const double angle =
            rotation_angle_between(anchor_frame(anchor).rotation_matrix(), anchor_frame(neighbour).rotation_matrix());
        CHECK(degrees(angle) > 0.003);
        CHECK(degrees(angle) < 0.007);
        // The neighbour's origin is about one cell edge (401 m at 49°) away, nearly level
        const Eigen::Vector3d offset = anchor_to_run(neighbour, anchor).translation;
        CHECK(std::abs(offset.head<2>().norm() - 401.0) < 2.0);
        CHECK(std::abs(offset.z()) < 0.05);
    }
}

TEST_CASE("geo frames: anchor to anchor and back is the identity within 1e-12", "[geo][unit]")
{
    const cell_id anchor = karlsruhe_anchor();
    const std::array<cell_id, 3> others{ make(anchor_level, anchor.x() + 1, anchor.y()),
                                         make(anchor_level, anchor.x() - 3, anchor.y() + 5),
                                         make(anchor_level, anchor.x() + 20, anchor.y() - 20) };
    for (const cell_id other : others)
    {
        INFO(other.to_string());
        const rigid_transform there_and_back = anchor_to_run(other, anchor) * anchor_to_run(anchor, other);
        CHECK(there_and_back.translation.norm() < 1e-12 * 1e4); // 1e-12 relative to the ~10 km between them
        CHECK(there_and_back.rotation.angularDistance(Eigen::Quaterniond::Identity()) < 1e-12);

        const rigid_transform inverse = anchor_to_run(anchor, other).inverse();
        const rigid_transform reverse = anchor_to_run(other, anchor);
        CHECK((inverse.translation - reverse.translation).norm() < 1e-8);
        CHECK(inverse.rotation.angularDistance(reverse.rotation) < 1e-12);

        // A point through the anchor frames and through ECEF agree
        const Eigen::Vector3d point{ 12.5, -7.25, 3.0 };
        const Eigen::Vector3d via_ecef = anchor_frame(other).inverse().apply(anchor_frame(anchor).apply(point));
        CHECK((anchor_to_run(anchor, other).apply(point) - via_ecef).norm() < 1e-6);
    }
    CHECK(anchor_to_run(anchor, anchor).translation.norm() == 0.0);
}

TEST_CASE("geo frames: a point on a shared edge or corner is owned by exactly one tile", "[geo][unit]")
{
    const cell_id anchor = karlsruhe_anchor();
    const cell_id tile = make(leaf_level, anchor.x() * 16 + 5, anchor.y() * 16 + 7);
    const std::array<Eigen::Vector3d, 4> corners = tile_corners_ecef(tile);

    // Neighbours share bit-identical corners: the east neighbour's south-west is this tile's south-east
    const std::array<Eigen::Vector3d, 4> east = tile_corners_ecef(make(leaf_level, tile.x() + 1, tile.y()));
    CHECK(east[0] == corners[1]);
    CHECK(east[3] == corners[2]);
    const std::array<border_plane, 4> planes = tile_border_planes(tile);
    const std::array<border_plane, 4> east_planes = tile_border_planes(make(leaf_level, tile.x() + 1, tile.y()));
    CHECK(planes[1].point == east_planes[0].point);
    CHECK(planes[1].normal == east_planes[0].normal);

    // Points exactly on the edges, at the corners, and raised above them: each has one owner, one of the tiles
    // around it, whose own borders accept it. Moving a point exactly on a border into the anchor frame can move it
    // across by rounding, so the anchor frame is compared 1 mm inside the tile.
    const rigid_transform to_anchor = anchor_frame(anchor).inverse();
    const Eigen::Vector3d centre = to_ecef(cell_centre_geodetic(tile));
    std::mt19937_64 random{ 3 };
    std::uniform_real_distribution<double> along{ 0.0, 1.0 };
    for (int sample = 0; sample < 400; ++sample)
    {
        const std::size_t edge = sample % 4;
        const Eigen::Vector3d point_on_edge =
            corners[edge] + (corners[(edge + 1) % 4] - corners[edge]) * (sample < 40 ? 0.0 : along(random));
        const Eigen::Vector3d point =
            point_on_edge + up_direction(to_geodetic(point_on_edge)) * (sample % 3 == 0 ? 30.0 : 0.0);
        const cell_id owner = owning_tile_ecef(point);
        const Eigen::Vector3d inside = point + (centre - point_on_edge).normalized() * 0.001;
        CHECK(owning_tile_ecef(inside) == tile);
        CHECK(owning_tile(to_anchor.apply(inside), anchor) == tile);
        CHECK(std::abs(static_cast<std::int64_t>(owner.x()) - static_cast<std::int64_t>(tile.x())) <= 1);
        CHECK(std::abs(static_cast<std::int64_t>(owner.y()) - static_cast<std::int64_t>(tile.y())) <= 1);

        // Along an edge, the owner's own borders accept the point: on or east of its west border, strictly west of
        // its east one, on or south of its north border, strictly north of its south one. A corner lies on two
        // meridian edges (one per row) and the column is decided with the first row's, so in the owner's row it can
        // be exactly on the east plane; the golden vectors cover the quadrants around a corner.
        if (sample >= 40)
        {
            const std::array<border_plane, 4> owner_planes = tile_border_planes(owner);
            CHECK(owner_planes[0].signed_distance(point) <= 0.0);
            CHECK(owner_planes[1].signed_distance(point) > 0.0);
            CHECK(owner_planes[2].signed_distance(point) >= 0.0);
            CHECK(owner_planes[3].signed_distance(point) < 0.0);
        }
    }
    // Which tile owns a point 1 mm either side of a border and around a corner is in the golden vectors
}

TEST_CASE("geo frames: the run frame, its distance warning and headings", "[geo][unit]")
{
    const cell_id leaf = cell_id::containing(karlsruhe, leaf_level);
    const result<run_frame> frame = make_run_frame(leaf);
    REQUIRE(frame.has_value());
    CHECK(frame->anchor == karlsruhe_anchor());
    CHECK(frame->origin_wgs84 == cell_centre_geodetic(karlsruhe_anchor()));
    CHECK(frame->datum == default_datum);
    CHECK(frame->datum.realisation == realisation::itrf2020);
    CHECK(frame->datum.epoch == 2020.0);
    CHECK(make_run_frame(karlsruhe_anchor()).has_value());
    CHECK_FALSE(make_run_frame(leaf.ancestor(catalogue_level)).has_value());

    CHECK(distance_from_run_anchor({ 3.0, 4.0, 100.0 }) == 5.0);
    CHECK(run_frame_warning_distance_m == 10'000.0);

    // The origin of the anchor frame is the cell's centre on the ellipsoid
    const geodetic origin = anchor_to_geodetic(Eigen::Vector3d::Zero(), karlsruhe_anchor());
    CHECK(std::abs(origin.latitude_deg - frame->origin_wgs84.latitude_deg) < 1e-12);
    CHECK(std::abs(origin.height_m) < 1e-6);
    CHECK(geodetic_to_anchor(origin, karlsruhe_anchor()).norm() < 1e-6);

    CHECK(yaw_to_heading_deg(0.0) == 90.0);
    CHECK(yaw_to_heading_deg(std::numbers::pi / 2.0) == 0.0);
    CHECK(heading_deg_to_yaw(270.0) == std::numbers::pi);
    std::mt19937_64 random{ 7 };
    std::uniform_real_distribution<double> yaws{ -10.0, 10.0 };
    for (int sample = 0; sample < 200; ++sample)
    {
        const double yaw = yaws(random);
        const double back = heading_deg_to_yaw(yaw_to_heading_deg(yaw));
        CHECK(std::abs(std::remainder(back - yaw, 2.0 * std::numbers::pi)) < 1e-12);
    }
}

TEST_CASE("geo plate motion: Karlsruhe moves about 19 mm/yr east and 15.5 mm/yr north", "[geo][unit]")
{
    const Eigen::Vector3d ecef = to_ecef(karlsruhe);
    const Eigen::Vector3d velocity = enu_basis(karlsruhe).transpose() * plate_velocity_ecef(ecef);
    CHECK(std::abs(velocity.x() - 0.0190) < 0.0005);
    CHECK(std::abs(velocity.y() - 0.0155) < 0.0005);
    CHECK(std::abs(velocity.z()) < 1e-4);

    const geodetic shifted = shift_epoch(karlsruhe, 2013.4, 2020.0);
    CHECK(std::abs((to_ecef(shifted) - ecef).norm() - velocity.norm() * 6.6) < 1e-6);
    CHECK(shift_epoch(karlsruhe, 2020.0, 2020.0) == to_geodetic(ecef));
    REQUIRE(plate_rotation_rates().size() == 1);
    CHECK(plate_rotation_rates()[0].plate == plate::eurasia);
    CHECK(plate_rotation_rates()[0].name == "eurasia");
}
