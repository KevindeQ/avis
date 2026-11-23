// The world asset pack's tile index, index.bin (docs/tasks/16-geo-and-world-assets.md §16.5): the fixture's index finds
// every tile, honours the pinned cell version when several versions of a tile exist, and tiles_near returns exactly
// the tiles whose bounds meet the circle; the layout checks refuse what doesn't fit.

#include "helpers/temporary_directory.h"
#include "world_asset/world_asset_test_support.h"

#include "avis/geo/frames.h"
#include "avis/world_asset/error.h"
#include "avis/world_asset/manifest.h"
#include "avis/world_asset/tile_index.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cmath>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fixture = avis::tests::world_asset;
    using avis::world_asset::world_asset_error_kind;

    avis::world_asset::manifest fixture_manifest()
    {
        // The fixture's anchors and pins, and one drive
        auto manifest = avis::world_asset::parse_manifest(avis::tests::world_asset::small_manifest());
        REQUIRE(manifest);
        return *manifest;
    }

    avis::world_asset::tile_index open_fixture_index(avis::world_asset::manifest& manifest)
    {
        const std::filesystem::path directory = fixture::fixture_directory();
        const std::vector<std::byte> bytes = avis::tests::read_file(directory / "manifest.yaml");
        auto parsed = avis::world_asset::parse_manifest(bytes);
        REQUIRE(parsed);
        manifest = std::move(*parsed);
        auto index = avis::world_asset::tile_index::open(directory / "index.bin", manifest);
        REQUIRE(index);
        return std::move(*index);
    }

    std::vector<avis::geo::cell_id> tiles_of(const std::vector<avis::world_asset::tile_entry>& entries)
    {
        std::vector<avis::geo::cell_id> tiles;
        for (const auto& entry : entries)
        {
            tiles.push_back(entry.tile);
        }
        return tiles;
    }

    // The fixture's tile origin: the tile's centre at 115 m, in its anchor frame
    Eigen::Vector3d expected_origin(const avis::geo::cell_id tile)
    {
        avis::geo::geodetic centre = avis::geo::cell_centre_geodetic(tile);
        centre.height_m = 115.0;
        return avis::geo::geodetic_to_anchor(centre, tile.ancestor(avis::geo::anchor_level));
    }
} // namespace

TEST_CASE("world_asset index: the fixture's index finds every pinned tile", "[world_asset]")
{
    using namespace avis::world_asset;
    manifest manifest;
    const tile_index index = open_fixture_index(manifest);
    const auto a = fixture::fixture_tile_a();
    const auto b = fixture::fixture_tile_b();
    const auto c = fixture::fixture_tile_c();
    const auto lod_a = a.ancestor(19);

    CHECK(index.format_version() == format_version{ 1, 0 });
    CHECK(index.entry_count() == 7); // every version
    REQUIRE(index.size() == 4); // A, B and A's LOD at version 2 in P; C at version 1 in Q

    // In id order: the level-19 cell first (the level is in the top bits), then the leaves along the Z curve
    CHECK(tiles_of(index.tiles()) == std::vector{ lod_a, a, b, c });
    for (std::size_t i = 0; i < index.size(); ++i)
    {
        const tile_entry entry = index.at(i);
        INFO(entry.tile.to_string());
        CHECK(entry.cell_version == manifest.pinned_version(entry.anchor));
        CHECK(entry.anchor == entry.tile.ancestor(avis::geo::anchor_level));
        CHECK(entry.lod == entry.tile.level());
        CHECK((entry.origin - expected_origin(entry.tile)).norm() < 1e-6);
        CHECK(entry.appearance == appearance_slot{});
        CHECK(index.find(entry.tile, entry.lod) == entry);
    }

    SECTION("the pinned version wins over older and newer ones")
    {
        const std::optional<tile_entry> found_a = index.find(a, 20);
        REQUIRE(found_a);
        CHECK(found_a->cell_version == 2); // P pins 2; version 1 is older
        CHECK(found_a->texture_hashes.size() == 2);
        CHECK(found_a->source_drive == 1);
        CHECK(manifest.drives[found_a->source_drive].id == "drive_2024");

        const std::optional<tile_entry> found_c = index.find(c, 20);
        REQUIRE(found_c);
        CHECK(found_c->cell_version == 1); // Q pins 1; version 2 is newer and unpinned
        CHECK(found_c->texture_hashes.empty());

        // The file keeps both versions of A, in version order, with different contents
        std::vector<std::uint32_t> versions;
        std::vector<std::uint64_t> hashes;
        for (std::size_t i = 0; i < index.entry_count(); ++i)
        {
            if (index.entry(i).tile == a)
            {
                versions.push_back(index.entry(i).cell_version);
                hashes.push_back(index.entry(i).gltf_hash);
            }
        }
        CHECK(versions == std::vector<std::uint32_t>{ 1, 2 });
        REQUIRE(hashes.size() == 2);
        CHECK(hashes[0] != hashes[1]);
    }
    SECTION("LODs: a leaf finds the coarser mesh covering it")
    {
        CHECK(index.find(a, 19)->tile == lod_a);
        CHECK(index.find(lod_a, 19)->tile == lod_a);
        CHECK_FALSE(index.find(b, 19).has_value()); // B's parent has no LOD-19 mesh
        CHECK_FALSE(index.find(a, 18).has_value());
        CHECK_FALSE(index.find(lod_a, 20).has_value()); // coarser than the LOD
        CHECK_FALSE(index.find(fixture::fixture_anchor_p(), 20).has_value());
    }
    SECTION("tiles in an anchor")
    {
        CHECK(tiles_of(index.tiles_in(fixture::fixture_anchor_p())) == std::vector{ lod_a, a, b });
        CHECK(tiles_of(index.tiles_in(fixture::fixture_anchor_q())) == std::vector{ c });
        CHECK(index.tiles_in(fixture::fixture_anchor_p().parent().children()[0]).empty());
    }
}

TEST_CASE("world_asset index: tiles_near returns exactly the tiles whose bounds meet the circle", "[world_asset]")
{
    using namespace avis::world_asset;
    manifest manifest;
    const tile_index index = open_fixture_index(manifest);
    const auto frame = avis::geo::make_run_frame(fixture::fixture_anchor_p());
    REQUIRE(frame);
    const tile_entry a = *index.find(fixture::fixture_tile_a(), 20);
    const tile_entry b = *index.find(fixture::fixture_tile_b(), 20);
    const tile_entry c = *index.find(fixture::fixture_tile_c(), 20);

    // The run frame is P's anchor frame, so A's and B's run-frame bounds are their stored ones
    const Eigen::Vector3d a_min = a.origin + a.aabb_min.cast<double>();
    const Eigen::Vector3d a_max = a.origin + a.aabb_max.cast<double>();

    CHECK(tiles_of(index.tiles_near(a.origin, 1.0, *frame)) == std::vector{ a.tile });
    CHECK(tiles_of(index.tiles_near((a.origin + b.origin) / 2.0, 0.5, *frame)) == std::vector{ a.tile, b.tile });
    CHECK(tiles_of(index.tiles_near(a.origin, 5'000.0, *frame)) == std::vector{ a.tile, b.tile, c.tile });
    CHECK(tiles_of(index.tiles_near(a.origin, 1.0, *frame, 19)) == std::vector{ a.tile.ancestor(19) });
    CHECK(index.tiles_near(a.origin + Eigen::Vector3d{ 0.0, 1'000.0, 0.0 }, 10.0, *frame).empty());

    SECTION("west of A by 2 m: an edge")
    {
        const Eigen::Vector3d point{ a_min.x() - 2.0, a.origin.y(), 0.0 };
        CHECK(index.tiles_near(point, 1.999, *frame).empty());
        CHECK(tiles_of(index.tiles_near(point, 2.001, *frame)) == std::vector{ a.tile });
    }
    SECTION("3 m west and 4 m south of A's corner: a circle, not a box")
    {
        const Eigen::Vector3d point{ a_min.x() - 3.0, a_min.y() - 4.0, 0.0 };
        CHECK(index.tiles_near(point, 4.99, *frame).empty());
        CHECK(tiles_of(index.tiles_near(point, 5.01, *frame)) == std::vector{ a.tile });
    }
    SECTION("height doesn't matter")
    {
        const Eigen::Vector3d point{ a.origin.x(), a.origin.y(), a_max.z() + 500.0 };
        CHECK(tiles_of(index.tiles_near(point, 0.1, *frame)) == std::vector{ a.tile });
    }
    SECTION("a tile of another anchor, through anchor_to_run")
    {
        const Eigen::Vector3d c_in_run = avis::geo::anchor_to_run(c.anchor, frame->anchor).apply(c.origin);
        CHECK(tiles_of(index.tiles_near(c_in_run, 1.0, *frame)) == std::vector{ c.tile });

        // From Q's own run frame the same tile is at its stored origin
        const auto frame_q = avis::geo::make_run_frame(fixture::fixture_anchor_q());
        CHECK(tiles_of(index.tiles_near(c.origin, 1.0, *frame_q)) == std::vector{ c.tile });
    }
}

TEST_CASE("world_asset index: layout, order and references are checked", "[world_asset][unit]")
{
    using namespace avis::world_asset;
    const manifest manifest = fixture_manifest();
    const auto p_tile = fixture::fixture_tile_a();
    const auto q_tile = fixture::fixture_tile_c();

    const auto good = [&]
    {
        fixture::index_writer writer;
        writer.entries = { fixture::entry_for(p_tile, 1),
                           fixture::entry_for(p_tile, 2),
                           fixture::entry_for(q_tile, 1) };
        writer.entries[1].texture_first = 1;
        writer.entries[1].texture_count = 2;
        writer.textures = { 11, 22, 33 };
        return writer;
    };

    SECTION("a valid index")
    {
        const auto index = tile_index::from_bytes(good().bytes(), manifest);
        REQUIRE(index);
        CHECK(index->entry_count() == 3);
        CHECK(index->size() == 2);
        CHECK(index->find(p_tile, 20)->texture_hashes == std::vector<std::uint64_t>{ 22, 33 });
    }
    SECTION("empty")
    {
        const auto index = tile_index::from_bytes(fixture::index_writer{}.bytes(), manifest);
        REQUIRE(index);
        CHECK(index->size() == 0);
        CHECK_FALSE(index->find(p_tile, 20).has_value());
    }
    SECTION("a newer minor version with larger entries and an unknown appearance kind")
    {
        fixture::index_writer writer = good();
        writer.minor = 3;
        writer.header_size = 40;
        writer.entry_size = 120;
        writer.padding_after_entries = 8;
        writer.entries[1].appearance_kind = 7;
        writer.entries[1].appearance_hash = 0xabc;
        const auto index = tile_index::from_bytes(writer.bytes(), manifest);
        REQUIRE(index);
        CHECK(index->format_version() == format_version{ 1, 3 });
        const tile_entry entry = *index->find(p_tile, 20);
        CHECK(entry.appearance == appearance_slot{ 7, 0xabc });
        CHECK(entry.texture_hashes == std::vector<std::uint64_t>{ 22, 33 });
        CHECK(index->find(q_tile, 20)->cell_version == 1);
    }
    SECTION("no pinned version of a tile: not found")
    {
        fixture::index_writer writer;
        writer.entries = { fixture::entry_for(q_tile, 0), fixture::entry_for(q_tile, 2) };
        const auto index = tile_index::from_bytes(writer.bytes(), manifest);
        REQUIRE(index);
        CHECK(index->size() == 0);
        CHECK_FALSE(index->find(q_tile, 20).has_value());
    }
    SECTION("another major version")
    {
        fixture::index_writer writer = good();
        writer.major = 2;
        const auto index = tile_index::from_bytes(writer.bytes(), manifest);
        REQUIRE_FALSE(index);
        CHECK(is_error(index.error(), world_asset_error_kind::unsupported_format_version));
    }

    struct bad_case
    {
        std::string_view what;
        std::vector<std::byte> bytes;
        std::string_view message;
    };
    std::vector<bad_case> cases;
    const auto add =
        [&](const std::string_view what, const fixture::index_writer& writer, const std::string_view message)
    { cases.push_back({ what, writer.bytes(), message }); };
    {
        auto w = good();
        w.magic = { 'A', 'V', 'W', 'X' };
        add("the magic", w, "doesn't start with \"AVWI\"");
    }
    {
        std::vector<std::byte> bytes = good().bytes();
        bytes.resize(20);
        cases.push_back({ "a short header", bytes, "shorter than the 32-byte header" });
    }
    {
        std::vector<std::byte> bytes = good().bytes();
        bytes.resize(bytes.size() - 1);
        cases.push_back({ "a truncated table", bytes, "runs past the file" });
    }
    {
        auto w = good();
        w.entry_size = 96;
        add("small entries", w, "smaller than this version's");
    }
    {
        auto w = good();
        w.texture_table_offset = 32 + 104 * 3 + 4;
        add("an unaligned table", w, "isn't 8-byte aligned");
    }
    {
        auto w = good();
        w.texture_table_offset = 32 + 104 * 2;
        add("a table overlapping the entries", w, "isn't 8-byte aligned after");
    }
    {
        auto w = good();
        std::swap(w.entries[0], w.entries[1]);
        add("versions out of order", w, "entry 1 (tile 20/548759/360071, lod 20, version 1): isn't after");
    }
    {
        auto w = good();
        w.entries[1] = w.entries[0];
        add("a duplicate", w, "isn't after");
    }
    {
        auto w = good();
        std::swap(w.entries[1], w.entries[2]);
        add("tiles out of order", w, "isn't after");
    }
    {
        auto w = good();
        w.entries[0].lod = 19;
        add("a LOD that isn't the tile's level", w, "the tile is at level 20, not at its LOD");
    }
    {
        auto w = good();
        w.entries[0] = fixture::entry_for(p_tile.ancestor(16), 1);
        add("a LOD out of range", w, "the LOD isn't in 17");
    }
    {
        auto w = good();
        w.entries[0].tile = ~std::uint64_t{ 0 };
        add("a tile that isn't a cell", w, "the tile isn't a cell id");
    }
    {
        auto w = good();
        w.entries[2].anchor = fixture::fixture_anchor_p().value();
        add("the wrong anchor", w, "isn't the tile's level-16 ancestor");
    }
    {
        auto w = good();
        const auto elsewhere = *avis::geo::cell_id::from_xyz(20, (1U << 20) - 1, (1U << 20) - 1); // sorts last
        w.entries.push_back(fixture::entry_for(elsewhere, 1));
        add("an anchor the manifest doesn't pin", w, "isn't in the manifest's cell_versions");
    }
    {
        auto w = good();
        w.entries[1].texture_count = 3;
        add("textures past the table", w, "run past the table's 3 hashes");
    }
    {
        auto w = good();
        w.entries[0].source_drive = 1;
        add("a source drive the manifest doesn't list", w, "source drive 1 isn't one of the manifest's 1 drives");
    }
    {
        auto w = good();
        w.entries[0].aabb_min[2] = 2.0F;
        add("bounds inside out", w, "the bounds' minimum exceeds the maximum");
    }
    {
        auto w = good();
        w.entries[0].origin[1] = std::numeric_limits<double>::quiet_NaN();
        add("a NaN origin", w, "aren't finite");
    }

    for (const bad_case& bad : cases)
    {
        INFO(bad.what);
        const auto index = tile_index::from_bytes(bad.bytes, manifest, "test.bin");
        REQUIRE_FALSE(index);
        CHECK(is_error(index.error(), world_asset_error_kind::index_invalid));
        CHECK_THAT(index.error().message, Catch::Matchers::StartsWith("test.bin: "));
        CHECK_THAT(index.error().message, Catch::Matchers::ContainsSubstring(std::string{ bad.message }));
    }
}
