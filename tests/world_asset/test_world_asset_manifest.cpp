// The world asset pack's manifest, open and scan (docs/tasks/16-geo-and-world-assets.md §16.5): the two-tile fixture
// parses field by field, an unknown major version is refused, the manifest hash is stable, and a scan lists every
// pack under its roots, unusable ones with the reason.

#include "helpers/temporary_directory.h"
#include "world_asset/world_asset_test_support.h"

#include "avis/world_asset/class_table.h"
#include "avis/world_asset/error.h"
#include "avis/world_asset/manifest.h"
#include "avis/world_asset/world_asset_pack.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <filesystem>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>
#include <xxhash.h>

namespace
{
    namespace fixture = avis::tests::world_asset;
    using avis::world_asset::world_asset_error_kind;

    std::string replaced(std::string text, const std::string_view from, const std::string_view to)
    {
        const std::size_t at = text.find(from);
        REQUIRE(at != std::string::npos);
        text.replace(at, from.size(), to);
        return text;
    }

    void write_text(const std::filesystem::path& path, const std::string_view text)
    {
        std::filesystem::create_directories(path.parent_path());
        avis::tests::write_file(path, std::as_bytes(std::span{ text.data(), text.size() }));
    }

    // A copy of the fixture pack under root, renamed to world_id (with the manifest's world_id changed to match)
    std::filesystem::path copy_fixture(const std::filesystem::path& root, const std::string& world_id)
    {
        const std::filesystem::path directory = root / world_id;
        std::filesystem::create_directories(directory);
        std::filesystem::copy_file(fixture::fixture_directory() / "index.bin", directory / "index.bin");
        std::filesystem::copy_file(fixture::fixture_directory() / "routes.yaml", directory / "routes.yaml");
        const std::vector<std::byte> bytes = avis::tests::read_file(fixture::fixture_directory() / "manifest.yaml");
        const std::string text{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
        write_text(directory / "manifest.yaml", replaced(text, "world_id: two_tiles", "world_id: " + world_id));
        return directory;
    }
} // namespace

TEST_CASE("world_asset manifest: the fixture parses field by field", "[world_asset]")
{
    using namespace avis::world_asset;
    const std::vector<std::byte> bytes = avis::tests::read_file(fixture::fixture_directory() / "manifest.yaml");
    REQUIRE_FALSE(bytes.empty());
    const avis::result<manifest> parsed = parse_manifest(bytes);
    REQUIRE(parsed);
    const manifest& m = *parsed;

    CHECK(m.format_version == format_version{ 1, 0 });
    CHECK(m.world_id == "two_tiles");
    CHECK(m.name == "Two-tile test pack");
    CHECK(m.licence == "CC0-1.0");
    CHECK(m.datum == avis::geo::datum{ avis::geo::realisation::itrf2020, 2020.0 });

    REQUIRE(m.drives.size() == 2);
    CHECK(
        m.drives[0] == drive{ .id = "drive_2023",
                              .recording_id = "test_2023_06_01_drive_0001",
                              .window = { 1'000'000'000, 61'000'000'000 },
                              .epoch = 2023.42,
                              .sun = { 151.5, 58.25 },
                              .main = false });
    CHECK(
        m.drives[1] == drive{ .id = "drive_2024",
                              .recording_id = "test_2024_09_12_drive_0003",
                              .window = { 0, 45'500'000'000 },
                              .epoch = 2024.70,
                              .sun = { 201.0, 37.5 },
                              .main = true });
    CHECK(m.main_drive().id == "drive_2024");

    // Sorted by anchor, whatever the file's order
    REQUIRE(m.cell_versions.size() == 2);
    CHECK(m.cell_versions[0] == cell_version_pin{ fixture::fixture_anchor_p(), 2 });
    CHECK(m.cell_versions[1] == cell_version_pin{ fixture::fixture_anchor_q(), 1 });
    CHECK(m.pinned_version(fixture::fixture_anchor_p()) == 2U);
    CHECK(m.pinned_version(fixture::fixture_anchor_q()) == 1U);
    CHECK_FALSE(m.pinned_version(fixture::fixture_anchor_p().parent()).has_value());

    CHECK(
        m.capabilities ==
        std::vector{ pack_capability::recorded_actors,
                     pack_capability::stationary_actors,
                     pack_capability::semantics,
                     pack_capability::reflectivity });
    CHECK(m.unknown_capabilities == std::vector<std::string>{ "some_future_capability" });
    CHECK(m.has(pack_capability::semantics));
    CHECK_FALSE(m.has(pack_capability::textures));
    CHECK(m.class_table_version == 1);

    CHECK(
        m.reconstruction == std::vector<setting>{ { "carving.min_rays", "3" },
                                                  { "carving.min_sweeps", "2" },
                                                  { "lods.0", "20" },
                                                  { "lods.1", "19" },
                                                  { "small_hole_area_m2", "1.0" },
                                                  { "tsdf.min_sweeps", "2" },
                                                  { "tsdf.truncation_voxels", "3" },
                                                  { "voxel_size_m", "0.05" } });

    REQUIRE(m.tile_quality.size() == 2);
    CHECK(m.tile_quality[0] == tile_quality{ fixture::fixture_tile_a(), 0.95, 0.97, 0.04 });
    CHECK(m.tile_quality[1] == tile_quality{ fixture::fixture_tile_b(), 0.81, 0.9, 0.08 });
    REQUIRE(m.quality_of(fixture::fixture_tile_b()) != nullptr);
    CHECK(m.quality_of(fixture::fixture_tile_b())->coverage == 0.81);
    CHECK(m.quality_of(fixture::fixture_tile_c()) == nullptr);

    CHECK(m.tool == tool_info{ "0.1.0", 0x00112233445566ffULL, 0x8899aabbccddeeffULL });
    CHECK(m.manifest_hash == XXH3_64bits(bytes.data(), bytes.size()));
}

TEST_CASE("world_asset manifest: the manifest hash is xxh3 over the file's bytes", "[world_asset]")
{
    using namespace avis::world_asset;
    const std::vector<std::byte> bytes = avis::tests::read_file(fixture::fixture_directory() / "manifest.yaml");

    // Pinned: the script writes the same bytes on every run, and git keeps them (.gitattributes)
    constexpr std::uint64_t fixture_hash = 0xafad'7202'f3fb'8308ULL;
    CHECK(manifest_hash(bytes) == fixture_hash);
    CHECK(parse_manifest(bytes)->manifest_hash == fixture_hash);
    CHECK(parse_manifest(bytes)->manifest_hash == parse_manifest(bytes)->manifest_hash);

    // Any byte counts, a comment too
    std::string text{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    text += "# one more line\n";
    const avis::result<manifest> changed = parse_manifest(text);
    REQUIRE(changed);
    CHECK(changed->manifest_hash != fixture_hash);
    CHECK(changed->manifest_hash == XXH3_64bits(text.data(), text.size()));
}

TEST_CASE("world_asset manifest: an unknown major version is refused, a newer minor read", "[world_asset][unit]")
{
    using namespace avis::world_asset;
    const std::string text = fixture::small_manifest();
    REQUIRE(parse_manifest(text));

    SECTION("major 2, even with the rest in a shape this build doesn't know")
    {
        const avis::result<manifest> parsed =
            parse_manifest("format_version: { major: 2, minor: 0 }\nworld_id: [ 1, 2 ]\n");
        REQUIRE_FALSE(parsed);
        CHECK(is_error(parsed.error(), world_asset_error_kind::unsupported_format_version));
        CHECK_THAT(parsed.error().message, Catch::Matchers::ContainsSubstring("format version 2.0"));
    }
    SECTION("major 0")
    {
        const avis::result<manifest> parsed = parse_manifest(replaced(text, "major: 1", "major: 0"));
        REQUIRE_FALSE(parsed);
        CHECK(is_error(parsed.error(), world_asset_error_kind::unsupported_format_version));
    }
    SECTION("a newer minor version with a key this build doesn't know")
    {
        const avis::result<manifest> parsed =
            parse_manifest(replaced(text, "minor: 0 }", "minor: 7 }\nlater_key: { anything: [1, 2] }"));
        REQUIRE(parsed);
        CHECK(parsed->format_version == format_version{ 1, 7 });
    }
}

TEST_CASE("world_asset manifest: invalid manifests name the key", "[world_asset][unit]")
{
    using namespace avis::world_asset;
    const std::string text = fixture::small_manifest();

    struct bad_case
    {
        std::string_view what;
        std::string text;
        std::string_view message;
    };
    const std::vector<bad_case> cases{
        { "not YAML", "format_version: { major: 1", "isn't valid YAML" },
        { "not a mapping", "- 1\n- 2\n", "isn't a mapping" },
        { "no format version",
          replaced(text, "format_version: { major: 1, minor: 0 }", ""),
          "format_version: is missing" },
        { "no world id", replaced(text, "world_id: small", ""), "world_id: is missing" },
        { "a world id with a slash", replaced(text, "world_id: small", "world_id: a/b"), "world_id: has characters" },
        { "another datum", replaced(text, "itrf2020", "itrf2014"), "datum.realisation: isn't itrf2020" },
        { "no drives",
          replaced(text, "drives:\n  - id: only", "drives: []\nunused:\n  - id: only"),
          "drives: is empty" },
        { "no main drive", replaced(text, "    main: true\n", ""), "exactly one drive with main: true" },
        { "a window ending before it starts",
          replaced(text, "{ start_ns: 0, end_ns: 10 }", "{ start_ns: 10, end_ns: 0 }"),
          "drives[0].time_window: ends before it starts" },
        { "a sun below the nadir",
          replaced(text, "elevation_deg: 30.0", "elevation_deg: -91"),
          "drives[0].sun.elevation_deg" },
        { "a mistyped epoch",
          replaced(text, "epoch: 2024.5", "epoch: soon"),
          "drives[0].epoch: isn't a finite number" },
        { "an anchor at the wrong level",
          replaced(text, "\"16/34297/22504\"", "\"17/68594/45008\""),
          "is at level 17, not 16" },
        { "a negative cell version", replaced(text, "\"16/34297/22504\": 2", "\"16/34297/22504\": -1"), "isn't in 0" },
        { "a cell id that doesn't parse", replaced(text, "\"16/34297/22504\"", "\"16/x/1\""), "isn't a cell id" },
        { "class table version 0",
          replaced(text, "class_table_version: 1", "class_table_version: 0"),
          "class_table_version" },
        { "a short hash", replaced(text, "\"0000000000000001\"", "\"01\""), "tool.configuration_hash" },
        { "an uppercase hash", replaced(text, "\"0000000000000002\"", "\"000000000000000A\""), "tool.lock_hash" },
        { "tile quality outside the anchors",
          text + "tile_quality:\n  - { tile: \"20/0/0\", coverage: 1, pose_quality: 1, absolute_accuracy_m: 0 }\n",
          "isn't in cell_versions" },
        { "coverage above 1",
          text + "tile_quality:\n  - { tile: \"20/548759/360071\", coverage: 1.5, pose_quality: 1, "
                 "absolute_accuracy_m: 0 }\n",
          "tile_quality[0].coverage" },
    };
    for (const bad_case& bad : cases)
    {
        INFO(bad.what);
        const avis::result<manifest> parsed = parse_manifest(bad.text, "small.yaml");
        REQUIRE_FALSE(parsed);
        CHECK(is_error(parsed.error(), world_asset_error_kind::manifest_invalid));
        CHECK_THAT(parsed.error().message, Catch::Matchers::StartsWith("small.yaml:"));
        CHECK_THAT(parsed.error().message, Catch::Matchers::ContainsSubstring(std::string{ bad.message }));
    }
}

TEST_CASE("world_asset pack: open reads the manifest and the index", "[world_asset]")
{
    using namespace avis::world_asset;
    const avis::result<world_asset_pack> pack = world_asset_pack::open(fixture::fixture_directory());
    REQUIRE(pack);
    CHECK(pack->manifest().world_id == "two_tiles");
    CHECK(pack->index().size() == 4);

    const avis::result<world_asset_pack> slashed = world_asset_pack::open(fixture::fixture_directory() / "");
    REQUIRE(slashed);
    CHECK(slashed->directory() == fixture::fixture_directory());

    const tile_entry a = *pack->index().find(fixture::fixture_tile_a(), 20);
    CHECK(
        pack->tile_path(a) == fixture::fixture_directory() / "tiles" / "16_34297_22504" /
                                  std::format("20_548759_360071.20.{:016x}.glb", a.gltf_hash));
    CHECK(
        pack->texture_path(0x00ab'0000'0000'00cdULL) ==
        fixture::fixture_directory() / "textures" / "00ab0000000000cd.ktx2");

    const avis::tests::temporary_directory root;
    SECTION("no directory")
    {
        const auto missing = world_asset_pack::open(root.path() / "nothing");
        REQUIRE_FALSE(missing);
        CHECK(is_error(missing.error(), world_asset_error_kind::pack_not_found));
    }
    SECTION("no manifest")
    {
        std::filesystem::create_directories(root.path() / "empty");
        const auto missing = world_asset_pack::open(root.path() / "empty");
        REQUIRE_FALSE(missing);
        CHECK(is_error(missing.error(), world_asset_error_kind::pack_not_found));
    }
    SECTION("no index")
    {
        const std::filesystem::path directory = copy_fixture(root.path(), "unindexed");
        std::filesystem::remove(directory / "index.bin");
        const auto unindexed = world_asset_pack::open(directory);
        REQUIRE_FALSE(unindexed);
        CHECK(is_error(unindexed.error(), world_asset_error_kind::index_invalid));
    }
    SECTION("a world id that isn't the directory's name")
    {
        const std::filesystem::path directory = copy_fixture(root.path(), "renamed");
        std::filesystem::rename(directory, root.path() / "other_name");
        const auto renamed = world_asset_pack::open(root.path() / "other_name");
        REQUIRE_FALSE(renamed);
        CHECK(is_error(renamed.error(), world_asset_error_kind::manifest_invalid));
        CHECK_THAT(renamed.error().message, Catch::Matchers::ContainsSubstring("isn't the pack's directory name"));
    }
    SECTION("a newer class table")
    {
        const std::filesystem::path directory = copy_fixture(root.path(), "newer_classes");
        const std::vector<std::byte> bytes = avis::tests::read_file(directory / "manifest.yaml");
        write_text(
            directory / "manifest.yaml",
            replaced(
                { reinterpret_cast<const char*>(bytes.data()), bytes.size() },
                "class_table_version: 1",
                std::format("class_table_version: {}", avis_class_table().version() + 1)));
        const auto newer = world_asset_pack::open(directory);
        REQUIRE_FALSE(newer);
        CHECK(is_error(newer.error(), world_asset_error_kind::unsupported_format_version));
    }
}

TEST_CASE("world_asset pack: a scan lists every pack, unusable ones with the reason", "[world_asset]")
{
    using namespace avis::world_asset;
    const avis::tests::temporary_directory first;
    const avis::tests::temporary_directory second;

    copy_fixture(first.path(), "beta");
    copy_fixture(first.path(), "alpha");
    write_text(first.path() / "zeta" / "manifest.yaml", "format_version: { major: 9, minor: 1 }\n");
    std::filesystem::create_directories(first.path() / "not_a_pack"); // no manifest: not listed
    write_text(first.path() / "loose_file.yaml", "x: 1\n");
    const std::filesystem::path broken = copy_fixture(first.path(), "gamma");
    avis::tests::write_file(broken / "index.bin", std::as_bytes(std::span{ "XXXX", 4 }));
    const std::filesystem::path bad_routes = copy_fixture(first.path(), "zz_routes");
    write_text(bad_routes / "routes.yaml", "format_version: { major: 1, minor: 0 }\nroutes: 3\nspawns: []\n");
    copy_fixture(second.path(), "alpha"); // served from the first root already

    const std::array roots{ first.path(), second.path(), first.path() / "missing_root" };
    const pack_scan scan = scan_roots(roots);

    REQUIRE(scan.root_errors.size() == 1);
    CHECK(is_error(scan.root_errors[0], world_asset_error_kind::pack_not_found));

    REQUIRE(scan.packs.size() == 6);
    const auto& [alpha, beta, gamma, zeta, routes, shadowed] =
        std::tie(scan.packs[0], scan.packs[1], scan.packs[2], scan.packs[3], scan.packs[4], scan.packs[5]);
    CHECK(alpha.directory == first.path() / "alpha");
    CHECK(beta.directory == first.path() / "beta");
    CHECK(gamma.directory == first.path() / "gamma");
    CHECK(zeta.directory == first.path() / "zeta");
    CHECK(shadowed.directory == second.path() / "alpha");

    CHECK(alpha.usable());
    CHECK(beta.usable());
    REQUIRE(alpha.summary);
    CHECK(alpha.summary->world_id == "alpha");
    CHECK(alpha.summary->name == "Two-tile test pack");
    CHECK(alpha.summary->main_drive == "drive_2024");
    CHECK(alpha.summary->recorded_time == time_window{ 0, 45'500'000'000 });
    CHECK(alpha.summary->anchors == std::vector{ fixture::fixture_anchor_p(), fixture::fixture_anchor_q() });
    CHECK(alpha.summary->capabilities.size() == 4);
    CHECK(alpha.summary->manifest_hash != 0);
    CHECK(alpha.summary->routes == std::vector<std::string>{ "detour", "recorded_drive" });
    CHECK(alpha.summary->spawns == std::vector<std::string>{ "junction", "middle", "start" });

    // The box covers both anchors, around the fixture's point (49.0069° N, 8.4037° E)
    CHECK(alpha.summary->wgs84_min.latitude_deg < 49.0069);
    CHECK(alpha.summary->wgs84_max.latitude_deg > 49.0069);
    CHECK(alpha.summary->wgs84_min.longitude_deg < 8.4037);
    CHECK(alpha.summary->wgs84_max.longitude_deg > 8.4037);
    CHECK_THAT(
        alpha.summary->wgs84_max.longitude_deg - alpha.summary->wgs84_min.longitude_deg,
        Catch::Matchers::WithinAbs(2.0 * 360.0 / (1 << 16), 1e-12));

    CHECK_FALSE(gamma.usable());
    CHECK(gamma.summary.has_value()); // the manifest parsed; the index didn't
    REQUIRE(gamma.problem);
    CHECK(is_error(*gamma.problem, world_asset_error_kind::index_invalid));

    CHECK_FALSE(zeta.usable());
    CHECK_FALSE(zeta.summary.has_value());
    REQUIRE(zeta.problem);
    CHECK(is_error(*zeta.problem, world_asset_error_kind::unsupported_format_version));
    CHECK_THAT(zeta.problem->message, Catch::Matchers::ContainsSubstring("format version 9.1"));

    CHECK_FALSE(routes.usable());
    CHECK(routes.directory == first.path() / "zz_routes");
    REQUIRE(routes.summary); // without routes and spawns
    CHECK(routes.summary->routes.empty());
    REQUIRE(routes.problem);
    CHECK(is_error(*routes.problem, world_asset_error_kind::routes_invalid));

    CHECK_FALSE(shadowed.usable());
    REQUIRE(shadowed.problem);
    CHECK(shadowed.problem->domain == avis::error_domain::generic);
    CHECK(shadowed.problem->code == static_cast<std::int32_t>(avis::generic_error_kind::already_exists));
    CHECK_THAT(shadowed.problem->message, Catch::Matchers::ContainsSubstring((first.path() / "alpha").string()));
}
