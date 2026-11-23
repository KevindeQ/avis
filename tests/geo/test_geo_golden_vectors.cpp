// avis::geo against the golden vectors shared with the Python twin (docs/tasks/16-geo-and-world-assets.md §16.1).
// tests/data/geo/golden_vectors.json is written by tools/world-builder/scripts/make_golden_vectors.py (task 18.1),
// from PROJ and the slippy-map formulas where an independent reference exists, and from avis_world.geo otherwise. Its
// tolerances are the file's own.

#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/geo/geodetic.h"
#include "avis/geo/plate_motion.h"

#include <Eigen/Dense>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <numbers>
#include <optional>
#include <simdjson.h>
#include <string>
#include <string_view>

using namespace avis;
using namespace avis::geo;

namespace
{
    const std::filesystem::path golden_path = std::filesystem::path{ AVIS_TEST_GEO_DIRECTORY } / "golden_vectors.json";

    struct tolerances
    {
        double ecef_m = 0.0;
        double latitude_longitude_deg = 0.0;
        double height_m = 0.0;
        double tile_corner_m = 0.0;
        double rotation_rad = 0.0;
        double translation_m = 0.0;
        double heading_deg = 0.0;
        double yaw_rad = 0.0;
        double epoch_shift_m = 0.0;
    };

    class golden_fixture
    {
    protected:
        golden_fixture() : root_{ parser_.load(golden_path.string()) }
        {
            REQUIRE(std::int64_t{ root_["format_version"] } == 1);
            const simdjson::dom::element limits = root_["tolerances"];
            limits_ = tolerances{
                .ecef_m = limits["ecef_m"],
                .latitude_longitude_deg = limits["latitude_longitude_deg"],
                .height_m = limits["height_m"],
                .tile_corner_m = limits["tile_corner_m"],
                .rotation_rad = limits["rotation_rad"],
                .translation_m = limits["translation_m"],
                .heading_deg = limits["heading_deg"],
                .yaw_rad = limits["yaw_rad"],
                .epoch_shift_m = limits["epoch_shift_m"],
            };
        }

        simdjson::dom::array vectors(const std::string_view section)
        {
            return root_[section]["vectors"];
        }

        simdjson::dom::parser parser_;
        simdjson::dom::element root_;
        tolerances limits_;
    };

    double number(const simdjson::dom::element element)
    {
        // Integers in the file (0, 115) are numbers too
        if (element.is_double())
        {
            return double{ element };
        }
        if (element.is_uint64())
        {
            return static_cast<double>(std::uint64_t{ element });
        }
        return static_cast<double>(std::int64_t{ element });
    }

    Eigen::Vector3d vector3(const simdjson::dom::array array)
    {
        REQUIRE(array.size() == 3);
        return { number(array.at(0)), number(array.at(1)), number(array.at(2)) };
    }

    Eigen::Matrix3d matrix3(const simdjson::dom::array rows)
    {
        REQUIRE(rows.size() == 3);
        Eigen::Matrix3d matrix;
        for (std::size_t row = 0; row < 3; ++row)
        {
            matrix.row(static_cast<Eigen::Index>(row)) = vector3(rows.at(row)).transpose();
        }
        return matrix;
    }

    geodetic geodetic_of(const simdjson::dom::element element)
    {
        return { number(element["latitude_deg"]), number(element["longitude_deg"]), number(element["height_m"]) };
    }

    cell_id cell_of(const simdjson::dom::element element)
    {
        const std::string_view text = element;
        const result<cell_id> cell = cell_id::from_string(text);
        INFO(text);
        REQUIRE(cell.has_value());
        return *cell;
    }

    std::string describe(const geodetic& point)
    {
        return std::format("({:.12f}, {:.12f}, {:.6f})", point.latitude_deg, point.longitude_deg, point.height_m);
    }

    // A difference in longitude, across the antimeridian
    double longitude_difference(const double first, const double second)
    {
        return std::abs(std::remainder(first - second, 360.0));
    }

    void check_geodetic(
        const geodetic& actual, const geodetic& expected, const tolerances& limits, const double height_tolerance)
    {
        INFO("actual " << describe(actual) << ", expected " << describe(expected));
        CHECK(std::abs(actual.latitude_deg - expected.latitude_deg) <= limits.latitude_longitude_deg);
        // At the poles the longitude is any; the twin and PROJ agree on atan2(0, 0)'s, but don't depend on it
        if (std::abs(expected.latitude_deg) < 90.0 - 1e-9)
        {
            CHECK(longitude_difference(actual.longitude_deg, expected.longitude_deg) <= limits.latitude_longitude_deg);
        }
        CHECK(std::abs(actual.height_m - expected.height_m) <= height_tolerance);
    }
} // namespace

TEST_CASE_METHOD(golden_fixture, "geo golden vectors: geodetic and ECEF both ways", "[geo][unit]")
{
    std::size_t count = 0;
    for (const simdjson::dom::element entry : vectors("geodetic_ecef"))
    {
        const std::string_view name = entry["name"];
        INFO(name);
        const geodetic point = geodetic_of(entry["geodetic"]);
        const Eigen::Vector3d ecef = vector3(entry["ecef"]);

        CHECK((to_ecef(point) - ecef).norm() <= limits_.ecef_m);
        const geodetic back = to_geodetic(ecef);
        check_geodetic(back, point, limits_, limits_.height_m);
        // The round trip lands on the same ECEF point, which also covers the poles' longitude
        CHECK((to_ecef(back) - ecef).norm() <= limits_.ecef_m);
        ++count;
    }
    CHECK(count == 12);
}

TEST_CASE_METHOD(golden_fixture, "geo golden vectors: cell ids, strings, parents and children", "[geo][unit]")
{
    std::size_t count = 0;
    for (const simdjson::dom::element entry : vectors("cells"))
    {
        const std::string_view text = entry["string"];
        INFO(text);
        const auto level = static_cast<std::uint8_t>(std::uint64_t{ entry["level"] });
        const auto x = static_cast<std::uint32_t>(std::uint64_t{ entry["x"] });
        const auto y = static_cast<std::uint32_t>(std::uint64_t{ entry["y"] });
        const std::uint64_t value = entry["value"];

        const cell_id cell = cell_id::containing(geodetic_of(entry["geodetic"]), level);
        CHECK(cell.level() == level);
        CHECK(cell.x() == x);
        CHECK(cell.y() == y);
        CHECK(cell.value() == value);
        CHECK(cell.to_string() == text);
        CHECK(std::format("{:016x}", cell.value()) == std::string_view{ entry["value_hex"] });

        const result<cell_id> from_xyz = cell_id::from_xyz(level, x, y);
        REQUIRE(from_xyz.has_value());
        CHECK(*from_xyz == cell);
        CHECK(cell_of(entry["string"]) == cell);
        const result<cell_id> from_value = cell_id::from_value(value);
        REQUIRE(from_value.has_value());
        CHECK(*from_value == cell);

        if (entry["parent"].is_null())
        {
            CHECK(level == 0);
        }
        else
        {
            CHECK(cell.parent() == cell_of(entry["parent"]));
        }
        if (entry["children"].is_null())
        {
            CHECK(level == maximum_level);
        }
        else
        {
            const simdjson::dom::array expected = entry["children"];
            REQUIRE(expected.size() == 4);
            const std::array<cell_id, 4> children = cell.children();
            for (std::size_t child = 0; child < 4; ++child)
            {
                CHECK(children[child] == cell_of(expected.at(child)));
            }
        }
        ++count;
    }
    CHECK(count == 51);
}

TEST_CASE_METHOD(golden_fixture, "geo golden vectors: tile corners", "[geo][unit]")
{
    std::size_t count = 0;
    for (const simdjson::dom::element entry : vectors("tile_corners"))
    {
        const cell_id tile = cell_of(entry["tile"]);
        INFO(tile.to_string());
        const simdjson::dom::array expected = entry["corners_ecef"];
        REQUIRE(expected.size() == 4);
        const std::array<Eigen::Vector3d, 4> corners = tile_corners_ecef(tile);
        for (std::size_t corner = 0; corner < 4; ++corner)
        {
            INFO("corner " << corner);
            CHECK((corners[corner] - vector3(expected.at(corner))).norm() <= limits_.tile_corner_m);
        }
        ++count;
    }
    CHECK(count == 14);
}

TEST_CASE_METHOD(golden_fixture, "geo golden vectors: anchor frames and anchor_to_run", "[geo][unit]")
{
    std::size_t frames = 0;
    for (const simdjson::dom::element entry : vectors("anchor_frames"))
    {
        const cell_id anchor = cell_of(entry["anchor"]);
        INFO(anchor.to_string());
        check_geodetic(cell_centre_geodetic(anchor), geodetic_of(entry["centre_geodetic"]), limits_, limits_.height_m);

        const rigid_transform frame = anchor_frame(anchor);
        CHECK((frame.translation - vector3(entry["translation"])).norm() <= limits_.translation_m);
        CHECK(
            rotation_angle_between(frame.rotation_matrix(), matrix3(entry["rotation_matrix"])) <= limits_.rotation_rad);
        const simdjson::dom::array wxyz = entry["rotation_wxyz"];
        const Eigen::Vector4d expected{
            number(wxyz.at(0)), number(wxyz.at(1)), number(wxyz.at(2)), number(wxyz.at(3))
        };
        const Eigen::Vector4d actual{ frame.rotation.w(), frame.rotation.x(), frame.rotation.y(), frame.rotation.z() };
        CHECK((actual - expected).norm() <= limits_.rotation_rad);
        ++frames;
    }
    CHECK(frames == 7);

    std::size_t transforms = 0;
    for (const simdjson::dom::element entry : vectors("anchor_to_run"))
    {
        const cell_id anchor = cell_of(entry["anchor"]);
        const cell_id run_anchor = cell_of(entry["run_anchor"]);
        INFO(anchor.to_string() << " -> " << run_anchor.to_string());

        const rigid_transform transform = anchor_to_run(anchor, run_anchor);
        CHECK((transform.translation - vector3(entry["translation"])).norm() <= limits_.translation_m);
        CHECK(
            rotation_angle_between(transform.rotation_matrix(), matrix3(entry["rotation_matrix"])) <=
            limits_.rotation_rad);
        CHECK(
            (transform.apply(vector3(entry["probe_in_anchor"])) - vector3(entry["probe_in_run"])).norm() <=
            limits_.translation_m);
        ++transforms;
    }
    CHECK(transforms == 6);
}

TEST_CASE_METHOD(golden_fixture, "geo golden vectors: owning tiles", "[geo][unit]")
{
    std::size_t count = 0;
    for (const simdjson::dom::element entry : vectors("owning_tiles"))
    {
        const std::string_view kind = entry["kind"];
        const cell_id anchor = cell_of(entry["anchor"]);
        const cell_id expected = cell_of(entry["tile"]);
        INFO(kind << " in " << anchor.to_string() << ", expected " << expected.to_string());
        const cell_id tile = owning_tile(vector3(entry["point_in_anchor"]), anchor, expected.level());
        CHECK(tile.to_string() == expected.to_string());
        ++count;
    }
    CHECK(count == 36);
}

TEST_CASE_METHOD(golden_fixture, "geo golden vectors: headings and yaws", "[geo][unit]")
{
    const simdjson::dom::element headings = root_["headings"];
    std::size_t count = 0;
    for (const simdjson::dom::element entry : simdjson::dom::array{ headings["yaw_to_heading"] })
    {
        const double yaw = number(entry["yaw_rad"]);
        INFO("yaw " << yaw);
        const double heading = yaw_to_heading_deg(yaw);
        CHECK(std::abs(heading - number(entry["heading_deg"])) <= limits_.heading_deg);
        CHECK(heading >= 0.0);
        CHECK(heading < 360.0);
        ++count;
    }
    for (const simdjson::dom::element entry : simdjson::dom::array{ headings["heading_to_yaw"] })
    {
        const double heading = number(entry["heading_deg"]);
        INFO("heading " << heading);
        const double yaw = heading_deg_to_yaw(heading);
        CHECK(std::abs(yaw - number(entry["yaw_rad"])) <= limits_.yaw_rad);
        CHECK(yaw > -std::numbers::pi);
        CHECK(yaw <= std::numbers::pi);
        ++count;
    }
    CHECK(count == 14);
}

TEST_CASE_METHOD(golden_fixture, "geo golden vectors: epoch shifts with ITRF2020-PMM", "[geo][unit]")
{
    // The file's plate table is the library's
    const simdjson::dom::object plates = root_["epoch_shifts"]["plates"];
    CHECK(plates.size() == plate_rotation_rates().size());
    for (const plate_rotation_rate& rate : plate_rotation_rates())
    {
        INFO(rate.name);
        const simdjson::dom::array omega = plates[rate.name];
        REQUIRE(omega.size() == 3);
        for (std::size_t axis = 0; axis < 3; ++axis)
        {
            CHECK(number(omega.at(axis)) == rate.omega_mas_per_year[axis]);
        }
    }

    std::size_t count = 0;
    for (const simdjson::dom::element entry : vectors("epoch_shifts"))
    {
        const std::string_view name = entry["plate"];
        std::optional<plate> found;
        for (const plate_rotation_rate& rate : plate_rotation_rates())
        {
            if (rate.name == name)
            {
                found = rate.plate;
            }
        }
        INFO(std::string_view{ entry["point"] } << " on " << name);
        REQUIRE(found.has_value());

        const geodetic shifted =
            shift_epoch(geodetic_of(entry["geodetic"]), number(entry["from_epoch"]), number(entry["to_epoch"]), *found);
        CHECK((to_ecef(shifted) - vector3(entry["shifted_ecef"])).norm() <= limits_.epoch_shift_m);
        check_geodetic(shifted, geodetic_of(entry["shifted_geodetic"]), limits_, limits_.epoch_shift_m);
        ++count;
    }
    CHECK(count == 3);
}
