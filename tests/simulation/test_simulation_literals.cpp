// The unit literals and diagnostics of run files (docs/tasks/15-scenario.md §15.1)

#include "avis/simulation/diagnostic.h"
#include "avis/simulation/literals.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <limits>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

using namespace avis;
using namespace avis::simulation;
using namespace std::chrono_literals;

namespace
{
    // The parse error names the offending text
    template<typename T>
    void check_rejected(const result<T>& parsed, const std::string_view text)
    {
        INFO(text);
        REQUIRE_FALSE(parsed.has_value());
        CHECK(parsed.error().domain == error_domain::parse);
        CHECK(parsed.error().message.find(std::string{ "'" } + std::string{ text } + "'") != std::string::npos);
    }
} // namespace

TEST_CASE("literals: durations parse in every unit", "[simulation][unit]")
{
    CHECK(parse_duration("20ms") == 20ms);
    CHECK(parse_duration("0.3s") == 300ms);
    CHECK(parse_duration("120s") == 120s);
    CHECK(parse_duration("1500us") == 1500us);
    CHECK(parse_duration("7ns") == 7ns);
    CHECK(parse_duration("0.5us") == 500ns);
    CHECK(parse_duration("1.000000001s") == 1'000'000'001ns);
    CHECK(parse_duration("0.300s") == 300ms); // trailing zeros don't count against whole nanoseconds
    CHECK(parse_duration("0s") == 0ns);
    CHECK(parse_duration(".5s") == 500ms);
    CHECK(parse_duration("020ms") == 20ms);
}

TEST_CASE("literals: durations format in the largest whole unit and round-trip", "[simulation][unit]")
{
    CHECK(format_duration(20ms) == "20ms");
    CHECK(format_duration(120s) == "120s");
    CHECK(format_duration(300ms) == "300ms");
    CHECK(format_duration(1500ms) == "1500ms");
    CHECK(format_duration(1500us) == "1500us");
    CHECK(format_duration(7ns) == "7ns");
    CHECK(format_duration(0ns) == "0s");

    for (const simulation_duration d : { simulation_duration{ 0ns },
                                         simulation_duration{ 1ns },
                                         simulation_duration{ 20ms },
                                         simulation_duration{ 1'000'000'001ns },
                                         simulation_duration{ 3600s },
                                         simulation_duration{ std::numeric_limits<std::int64_t>::max() } })
    {
        INFO(d.count());
        CHECK(parse_duration(format_duration(d)) == d);
    }
}

TEST_CASE("literals: malformed durations are rejected with the text", "[simulation][unit]")
{
    for (const std::string_view text : { "20 ms",
                                         "20min",
                                         "-5ms",
                                         "1.5ns",
                                         "",
                                         "20",
                                         "ms",
                                         "+5ms",
                                         "1e3ms",
                                         "20ms ",
                                         " 20ms",
                                         "0.0000000001s",
                                         "10000000000s",
                                         "nanms",
                                         "1..2s",
                                         "20MS" })
    {
        check_rejected(parse_duration(text), text);
    }
}

TEST_CASE("literals: distances parse, format and round-trip", "[simulation][unit]")
{
    CHECK(parse_distance("20m") == 20.0);
    CHECK(parse_distance("250m") == 250.0);
    CHECK(parse_distance("0.5m") == 0.5);
    CHECK(parse_distance("0m") == 0.0);

    CHECK(format_distance(250.0) == "250m");
    CHECK(format_distance(0.5) == "0.5m");
    CHECK(format_distance(-0.0) == "0m");

    for (const double metres : { 0.0, 0.1, 20.0, 250.0, 1234.5678, 1e-7, 1e12 })
    {
        INFO(metres);
        CHECK(parse_distance(format_distance(metres)) == metres);
    }

    for (const std::string_view text : { "3km", "-1m", "20", "20 m", "", "m", "1e3m", "infm" })
    {
        check_rejected(parse_distance(text), text);
    }
}

TEST_CASE("literals: angles keep their unit, and a bare number is radians", "[simulation][unit]")
{
    const result<parsed_angle> degrees = parse_angle("90deg");
    REQUIRE(degrees.has_value());
    CHECK(degrees->value == angle::from_degrees(90.0));
    CHECK_FALSE(degrees->bare);
    CHECK(degrees->value.radians() == Catch::Approx(std::numbers::pi / 2));

    const result<parsed_angle> radians = parse_angle("-0.61rad");
    REQUIRE(radians.has_value());
    CHECK(radians->value == angle::from_radians(-0.61));
    CHECK_FALSE(radians->bare);
    CHECK(radians->value.radians() == -0.61);

    const result<parsed_angle> bare = parse_angle("1.5708");
    REQUIRE(bare.has_value());
    CHECK(bare->value == angle::from_radians(1.5708));
    CHECK(bare->bare);

    CHECK(format_angle(angle::from_degrees(90.0)) == "90deg");
    CHECK(format_angle(angle::from_degrees(-180.0)) == "-180deg");
    CHECK(format_angle(angle::from_radians(0.61)) == "0.61rad");

    for (const angle a : { angle::from_degrees(90.0),
                           angle::from_degrees(-12.25),
                           angle::from_radians(0.61),
                           angle::from_radians(0.0),
                           angle::from_radians(-3.141592653589793) })
    {
        INFO(format_angle(a));
        const result<parsed_angle> parsed = parse_angle(format_angle(a));
        REQUIRE(parsed.has_value());
        CHECK(parsed->value == a);
        CHECK_FALSE(parsed->bare);
    }

    for (const std::string_view text : { "90 deg", "90degrees", "90°", "", "deg", "--1rad", "1e2deg", "90grad" })
    {
        check_rejected(parse_angle(text), text);
    }
}

TEST_CASE("literals: hashes are 16 hex digits", "[simulation][unit]")
{
    CHECK(parse_hash("3b5e0a7c91d24f60") == 0x3B5E0A7C91D24F60ULL);
    CHECK(parse_hash("3B5E0A7C91D24F60") == 0x3B5E0A7C91D24F60ULL);
    CHECK(parse_hash("0000000000000000") == 0ULL);
    CHECK(parse_hash("ffffffffffffffff") == std::numeric_limits<std::uint64_t>::max());

    CHECK(format_hash(0x3B5E0A7C91D24F60ULL) == "3b5e0a7c91d24f60");
    CHECK(format_hash(0x2AULL) == "000000000000002a");
    for (const std::uint64_t hash : { 0ULL, 1ULL, 0x3B5E0A7C91D24F60ULL, std::numeric_limits<std::uint64_t>::max() })
    {
        CHECK(parse_hash(format_hash(hash)) == hash);
    }

    for (const std::string_view text :
         { "3b5e0a7c91d24f6", "3b5e0a7c91d24f600", "", "3b5e0a7c91d24f6g", "0x3b5e0a7c91d24f", " 3b5e0a7c91d24f6" })
    {
        check_rejected(parse_hash(text), text);
    }
}

TEST_CASE("literals: cell ids are z/x/y within the level", "[simulation][unit]")
{
    CHECK(parse_cell_id("16/34311/22477") == cell_xyz{ 16, 34311, 22477 });
    CHECK(parse_cell_id("0/0/0") == cell_xyz{ 0, 0, 0 });
    CHECK(parse_cell_id("29/536870911/0") == cell_xyz{ 29, 536'870'911, 0 });

    CHECK(format_cell_id(cell_xyz{ 16, 34311, 22477 }) == "16/34311/22477");
    for (const cell_xyz cell : { cell_xyz{ 16, 34311, 22477 }, cell_xyz{ 0, 0, 0 }, cell_xyz{ 20, 1'048'575, 7 } })
    {
        CHECK(parse_cell_id(format_cell_id(cell)) == cell);
    }

    for (const std::string_view text : { "16/34311",
                                         "16/34311/22477/1",
                                         "16/65536/0",
                                         "0/1/0",
                                         "30/0/0",
                                         "",
                                         "16/-1/0",
                                         "16/ 1/0",
                                         "16//0",
                                         "16/1/0/",
                                         "a/b/c",
                                         "16/34311/22477 " })
    {
        check_rejected(parse_cell_id(text), text);
    }
}

TEST_CASE("diagnostics: format, count and has_errors", "[simulation][unit]")
{
    const diagnostic located{ diagnostic_severity::error,
                              "world.spawns[1].on_route",
                              "no route 'detour'",
                              source_location{ "worlds/kitti360_0000.yaml", 14, 33 } };
    CHECK(format_diagnostic(located) == "worlds/kitti360_0000.yaml:14:33: world.spawns[1].on_route: no route 'detour'");

    const diagnostic unlocated{
        diagnostic_severity::warning, "host-a.sensors[0].mount", "a bare angle is radians", std::nullopt
    };
    CHECK(format_diagnostic(unlocated) == "host-a.sensors[0].mount: a bare angle is radians");

    const diagnostic no_path{ diagnostic_severity::error, "", "the file is empty", source_location{ "a.yaml", 1, 1 } };
    CHECK(format_diagnostic(no_path) == "a.yaml:1:1: the file is empty");

    CHECK(to_string(diagnostic_severity::error) == "error");
    CHECK(to_string(diagnostic_severity::warning) == "warning");

    const std::vector<diagnostic> warnings_only{ unlocated, unlocated };
    CHECK_FALSE(has_errors(warnings_only));
    CHECK(count(warnings_only, diagnostic_severity::warning) == 2);

    const std::vector<diagnostic> mixed{ unlocated, located, no_path };
    CHECK(has_errors(mixed));
    CHECK(count(mixed, diagnostic_severity::error) == 2);
    CHECK(count(mixed, diagnostic_severity::warning) == 1);
    CHECK_FALSE(has_errors({}));
}
