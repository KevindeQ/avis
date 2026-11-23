// Cell ids of the Web Mercator quadtree (docs/tasks/16-geo-and-world-assets.md §16.1): the Morton layout, strings,
// level bounds and ordering

#include "avis/geo/cell_id.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <vector>

using namespace avis;
using namespace avis::geo;

namespace
{
    cell_id make(const std::uint8_t level, const std::uint32_t x, const std::uint32_t y)
    {
        const result<cell_id> cell = cell_id::from_xyz(level, x, y);
        REQUIRE(cell.has_value());
        return *cell;
    }
} // namespace

TEST_CASE("geo cell_id: the level in the top 5 bits, x and y interleaved below", "[geo][unit]")
{
    CHECK(cell_id{}.value() == 0);
    CHECK(cell_id{}.level() == 0);
    CHECK(make(1, 0, 1).value() == ((std::uint64_t{ 1 } << 59) | 0b01));
    CHECK(make(1, 1, 0).value() == ((std::uint64_t{ 1 } << 59) | 0b10));
    // Bit i of x at bit 2i + 1, bit i of y at bit 2i
    CHECK(make(3, 0b101, 0b011).value() == ((std::uint64_t{ 3 } << 59) | 0b100111));

    const cell_id largest = make(maximum_level, (1u << maximum_level) - 1, (1u << maximum_level) - 1);
    CHECK(largest.value() == ((std::uint64_t{ maximum_level } << 59) | ((std::uint64_t{ 1 } << 58) - 1)));
    CHECK(largest.x() == (1u << maximum_level) - 1);
    CHECK(largest.y() == (1u << maximum_level) - 1);
}

TEST_CASE("geo cell_id: a parent is a shift away, and children are in id order", "[geo][unit]")
{
    std::mt19937_64 random{ 16 };
    for (int sample = 0; sample < 1000; ++sample)
    {
        const auto level = static_cast<std::uint8_t>(1 + random() % maximum_level);
        const std::uint32_t side = 1u << level;
        const cell_id cell =
            make(level, static_cast<std::uint32_t>(random() % side), static_cast<std::uint32_t>(random() % side));
        INFO(cell.to_string());

        const cell_id parent = cell.parent();
        CHECK(parent.level() == level - 1);
        CHECK(parent.x() == cell.x() / 2);
        CHECK(parent.y() == cell.y() / 2);
        CHECK(
            (parent.value() & ((std::uint64_t{ 1 } << 59) - 1)) ==
            ((cell.value() & ((std::uint64_t{ 1 } << 59) - 1)) >> 2));
        CHECK(parent.contains(cell));
        CHECK(cell.ancestor(0) == cell_id{});
        CHECK(cell.ancestor(level) == cell);
        CHECK(cell_id{}.contains(cell));
        CHECK_FALSE(cell.contains(parent));

        const std::array<cell_id, 4> children = parent.children();
        CHECK(std::ranges::is_sorted(children));
        CHECK(std::ranges::count(children, cell) == 1);
        const std::array<std::array<std::uint32_t, 2>, 4> offsets{ { { 0, 0 }, { 0, 1 }, { 1, 0 }, { 1, 1 } } };
        for (std::size_t child = 0; child < 4; ++child)
        {
            CHECK(children[child].parent() == parent);
            CHECK(children[child].x() == parent.x() * 2 + offsets[child][0]);
            CHECK(children[child].y() == parent.y() * 2 + offsets[child][1]);
        }
    }
}

TEST_CASE("geo cell_id: strings round-trip, and malformed ones are refused", "[geo][unit]")
{
    std::mt19937_64 random{ 61 };
    for (int sample = 0; sample < 1000; ++sample)
    {
        const auto level = static_cast<std::uint8_t>(random() % (maximum_level + 1));
        const std::uint32_t side = 1u << level;
        const cell_id cell =
            make(level, static_cast<std::uint32_t>(random() % side), static_cast<std::uint32_t>(random() % side));
        const std::string text = cell.to_string();
        INFO(text);
        const result<cell_id> parsed = cell_id::from_string(text);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == cell);
        const result<cell_id> from_value = cell_id::from_value(cell.value());
        REQUIRE(from_value.has_value());
        CHECK(*from_value == cell);
    }

    CHECK(cell_id::from_string("16/34297/22504")->to_string() == "16/34297/22504");
    CHECK(cell_id::from_string("  16/34297/22504\n")->to_string() == "16/34297/22504");
    for (const std::string_view bad : { "",
                                        "16",
                                        "16/1",
                                        "16/1/2/3",
                                        "16//2",
                                        "/1/2",
                                        "16/1/",
                                        "-1/0/0",
                                        "16/+1/2",
                                        "16/1 /2",
                                        "a/b/c",
                                        "16/65536/0",
                                        "16/0/65536",
                                        "30/0/0",
                                        "1/2/0",
                                        "16/99999999999/0" })
    {
        INFO("'" << bad << "'");
        const result<cell_id> parsed = cell_id::from_string(bad);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().domain == error_domain::parse);
    }
}

TEST_CASE("geo cell_id: level bounds", "[geo][unit]")
{
    CHECK(catalogue_level == 14);
    CHECK(anchor_level == 16);
    CHECK(coarsest_lod_level == 17);
    CHECK(finest_lod_level == 19);
    CHECK(leaf_level == 20);
    CHECK(maximum_level == 29);

    CHECK(cell_id::from_xyz(maximum_level, 0, 0).has_value());
    CHECK_FALSE(cell_id::from_xyz(maximum_level + 1, 0, 0).has_value());
    CHECK_FALSE(cell_id::from_xyz(0, 1, 0).has_value());
    CHECK_FALSE(cell_id::from_xyz(16, 0, 1u << 16).has_value());
    CHECK(cell_id::from_xyz(16, (1u << 16) - 1, (1u << 16) - 1).has_value());

    // Values: a level above 29, or Morton bits above the level's
    CHECK_FALSE(cell_id::from_value(std::uint64_t{ 30 } << 59).has_value());
    CHECK_FALSE(cell_id::from_value((std::uint64_t{ 1 } << 59) | 0b100).has_value());
    CHECK(cell_id::from_value((std::uint64_t{ 1 } << 59) | 0b11).has_value());
    const result<cell_id> refused = cell_id::from_xyz(maximum_level + 1, 0, 0);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == static_cast<std::int32_t>(generic_error_kind::invalid_configuration));
}

TEST_CASE("geo cell_id: containing is half-open, clamps beyond the Mercator square and wraps 180°", "[geo][unit]")
{
    // The equator and the prime meridian are the north-west corner of cell (1, 1) at level 1
    CHECK(cell_id::containing({ 0.0, 0.0, 0.0 }, 1).to_string() == "1/1/1");
    CHECK(cell_id::containing({ 1e-9, -1e-9, 0.0 }, 1).to_string() == "1/0/0");
    CHECK(cell_id::containing({ 89.9, 10.0, 0.0 }, 4).y() == 0);
    CHECK(cell_id::containing({ -89.9, 10.0, 0.0 }, 4).y() == 15);
    CHECK(cell_id::containing({ 0.0, 180.0, 0.0 }, 4).x() == 0);
    CHECK(cell_id::containing({ 0.0, -180.0, 0.0 }, 4).x() == 0);
    CHECK(cell_id::containing({ 0.0, 540.0, 0.0 }, 4).x() == 0);
    CHECK(cell_id::containing({ 0.0, 179.999999, 0.0 }, 4).x() == 15);
    // Karlsruhe's anchor cell
    CHECK(cell_id::containing({ 49.0069, 8.4037, 115.0 }, anchor_level).to_string() == "16/34297/22504");
}

TEST_CASE("geo cell_id: ids order by level, then along the Z curve", "[geo][unit]")
{
    std::vector<cell_id> cells{ make(2, 3, 3), make(1, 0, 0), make(2, 0, 1), make(0, 0, 0), make(2, 1, 0) };
    std::ranges::sort(cells);
    std::vector<std::string> names;
    for (const cell_id cell : cells)
    {
        names.push_back(cell.to_string());
    }
    CHECK(names == std::vector<std::string>{ "0/0/0", "1/0/0", "2/0/1", "2/1/0", "2/3/3" });
    CHECK(make(3, 0, 0) > make(2, 3, 3));
}
