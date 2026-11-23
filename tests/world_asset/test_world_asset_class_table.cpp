// Avis's class table (docs/tasks/16-geo-and-world-assets.md §16.3): 04a §5's classes with their flags, the slope limit,
// and the generated table against data/world/class_table.yaml

#include "avis/world_asset/class_table.h"

#include <yaml-cpp/yaml.h>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace avis::world_asset;

namespace
{
    struct expected_group
    {
        class_group group;
        std::vector<std::string_view> names;
        bool ground;
        bool drivable;
        bool movable;
        std::vector<std::optional<double>> friction; // one per name; empty where 04a §5 gives none
    };

    const class_info& get(const std::string_view name)
    {
        const class_info* info = avis_class_table().find(name);
        INFO(name);
        REQUIRE(info != nullptr);
        return *info;
    }
} // namespace

TEST_CASE("world_asset class table: every class of 04a §5 is there with its flags", "[world_asset][unit]")
{
    // 04a §5's table, row by row
    const std::vector<expected_group> groups{
        { class_group::driving_surface, { "road", "parking" }, true, true, false, { 0.8, 0.8 } },
        { class_group::other_ground,
          { "sidewalk", "kerb", "terrain", "rail_track" },
          true,
          false,
          false,
          { 0.7, 0.7, 0.5, 0.4 } },
        { class_group::structure,
          { "building", "wall", "fence", "guard_rail", "bridge", "tunnel" },
          false,
          false,
          false,
          {} },
        { class_group::street_furniture,
          { "pole", "traffic_sign", "traffic_light", "other_static_object" },
          false,
          false,
          false,
          {} },
        { class_group::vegetation, { "vegetation" }, false, false, false, {} },
        { class_group::movable,
          { "car", "truck", "bus", "van", "caravan", "trailer", "motorcycle", "bicycle", "person", "rider" },
          false,
          false,
          true,
          {} },
        { class_group::fallback, { "unknown" }, false, false, false, { 0.7 } },
    };

    std::size_t count = 0;
    for (const expected_group& group : groups)
    {
        for (std::size_t index = 0; index < group.names.size(); ++index)
        {
            const class_info& info = get(group.names[index]);
            INFO(info.name);
            CHECK(info.group == group.group);
            CHECK(info.ground == group.ground);
            CHECK(info.drivable == group.drivable);
            CHECK(info.movable == group.movable);
            CHECK(info.default_friction == (group.friction.empty() ? std::nullopt : group.friction[index]));
            CHECK(info.default_rolling_resistance.has_value() == info.default_friction.has_value());
            CHECK(info.default_reflectivity >= 0.0);
            CHECK(info.default_reflectivity <= 1.0);
            CHECK(avis_class_table().find(info.id) == &info);
            CHECK(avis_class_table().is_ground(info.id) == group.ground);
            CHECK(avis_class_table().is_drivable(info.id) == group.drivable);
            ++count;
        }
    }
    CHECK(avis_class_table().classes().size() == count);
    CHECK(get("unknown").id == 0);

    // By id, unique; ids and names that aren't there
    CHECK(std::ranges::is_sorted(avis_class_table().classes(), std::ranges::less{}, &class_info::id));
    CHECK(
        std::ranges::adjacent_find(avis_class_table().classes(), {}, &class_info::id) ==
        avis_class_table().classes().end());
    CHECK(avis_class_table().find(class_id{ 255 }) == nullptr);
    CHECK(avis_class_table().find(class_id{ 7 }) == nullptr);
    CHECK(avis_class_table().find("Road") == nullptr);
    CHECK_FALSE(avis_class_table().is_ground(255));
    CHECK_FALSE(avis_class_table().is_drivable(255));
    CHECK(avis_class_table().is_obstacle(255, 0.0));

    CHECK(to_string(class_group::driving_surface) == "driving_surface");
    CHECK(to_string(class_group::street_furniture) == "street_furniture");
    CHECK(to_string(class_group::fallback) == "fallback");
}

TEST_CASE("world_asset class table: ground steeper than the slope limit is an obstacle", "[world_asset][unit]")
{
    const class_table& table = avis_class_table();
    CHECK(table.slope_limit_deg() == 30.0);
    const class_id kerb = get("kerb").id;
    CHECK(table.is_obstacle(kerb, 45.0)); // a kerb's side
    CHECK_FALSE(table.is_obstacle(kerb, 5.0)); // its top
    CHECK_FALSE(table.is_obstacle(kerb, 30.0)); // the limit itself is still ground, as in the world builder
    CHECK(table.is_obstacle(kerb, 30.000001));
    CHECK_FALSE(table.is_obstacle(get("road").id, 0.0));
    CHECK(table.is_obstacle(get("road").id, 89.0));
    // Classes that aren't ground are obstacles at any slope
    CHECK(table.is_obstacle(get("building").id, 0.0));
    CHECK(table.is_obstacle(get("vegetation").id, 0.0));
    CHECK(table.is_obstacle(get("car").id, 0.0));

    // A table made by hand follows the same rule with its own limit
    const std::array<class_info, 2> classes{ {
        { 1, "road", class_group::driving_surface, true, true, false, 0.8, 0.012, 0.1 },
        { 10, "building", class_group::structure, false, false, false, std::nullopt, std::nullopt, 0.35 },
    } };
    const class_table steep{ 7, 60.0, classes };
    CHECK(steep.version() == 7);
    CHECK_FALSE(steep.is_obstacle(1, 45.0));
    CHECK(steep.is_obstacle(10, 0.0));
    CHECK(steep.find("building")->id == 10);
    CHECK(steep.find(class_id{ 2 }) == nullptr);
}

TEST_CASE("world_asset class table: the generated table equals data/world/class_table.yaml", "[world_asset][unit]")
{
    const YAML::Node document = YAML::LoadFile(std::string{ AVIS_TEST_DATA_DIRECTORY } + "/world/class_table.yaml");
    const class_table& table = avis_class_table();
    CHECK(table.version() == document["version"].as<std::uint32_t>());
    CHECK(table.slope_limit_deg() == document["slope_limit_deg"].as<double>());

    const YAML::Node classes = document["classes"];
    REQUIRE(table.classes().size() == classes.size());
    const auto optional_number = [](const YAML::Node& node) -> std::optional<double>
    { return node.IsNull() ? std::nullopt : std::optional<double>{ node.as<double>() }; };
    for (const YAML::Node& node : classes)
    {
        const std::string name = node["name"].as<std::string>();
        INFO(name);
        const class_info* info = table.find(static_cast<class_id>(node["id"].as<int>()));
        REQUIRE(info != nullptr);
        CHECK(info->name == name);
        CHECK(to_string(info->group) == node["group"].as<std::string>());
        CHECK(info->ground == node["ground"].as<bool>());
        CHECK(info->drivable == node["drivable"].as<bool>());
        CHECK(info->movable == node["movable"].as<bool>());
        CHECK(info->default_friction == optional_number(node["default_friction"]));
        CHECK(info->default_rolling_resistance == optional_number(node["default_rolling_resistance"]));
        CHECK(info->default_reflectivity == node["default_reflectivity"].as<double>());
    }
}
