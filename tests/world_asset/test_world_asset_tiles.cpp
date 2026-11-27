// World tiles (docs/tasks/16-geo-and-world-assets.md §16.6): the fixture's tiles load with their face arrays through
// the asset cache, a changed or missing file is refused, tiles convert into the run frame of any anchor as avis::geo
// transforms them, neighbours weld without gaps, a moved border vertex is reported, and the world's bounds hold every
// tile.

#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"
#include "world_asset_test_support.h"

#include "avis/geo/frames.h"
#include "avis/runtime.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/error.h"
#include "avis/threading/parallel_helpers.h"
#include "avis/world_asset/error.h"
#include "avis/world_asset/face_attributes.h"
#include "avis/world_asset/tile_mesh.h"
#include "avis/world_asset/world_asset_pack.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world_asset;
using namespace avis::tests::world_asset;

namespace
{
    class tiles_fixture : public avis::tests::runtime_fixture
    {
    protected:
        world_asset_pack open_fixture() const
        {
            result<world_asset_pack> pack = world_asset_pack::open(fixture_directory());
            REQUIRE(pack.has_value());
            return std::move(*pack);
        }

        result<tile_mesh> load(const world_asset_pack& pack, const tile_entry& entry)
        {
            return threading::sync_wait_result(load_tile(cache_, pack, entry));
        }

        result<tile_mesh> load(const world_asset_pack& pack, const geo::cell_id tile, const std::uint8_t lod = 20)
        {
            result<tile_load_sender> sender = load_tile(cache_, pack, tile, lod);
            if (!sender)
            {
                return std::unexpected(std::move(sender.error()));
            }
            return threading::sync_wait_result(std::move(*sender));
        }

        tile_mesh require_tile(const world_asset_pack& pack, const geo::cell_id tile, const std::uint8_t lod = 20)
        {
            result<tile_mesh> mesh = load(pack, tile, lod);
            REQUIRE(mesh.has_value());
            return std::move(*mesh);
        }

        scene::asset_cache cache_{ avis::runtime::io_context() };
    };

    geo::run_frame frame_of(const geo::cell_id anchor)
    {
        result<geo::run_frame> frame = geo::make_run_frame(anchor);
        REQUIRE(frame.has_value());
        return *frame;
    }

    // The face of quad (i, j) of the fixture's 4 × 4 grid, half 0 or 1 (make_world_asset_fixture.py)
    std::size_t face_of(const std::size_t i, const std::size_t j, const std::size_t half)
    {
        return (j * 4 + i) * 2 + half;
    }

    std::vector<std::uint32_t> border_on(const run_tile& tile, const tile_edge edge)
    {
        std::vector<std::uint32_t> vertices;
        for (const border_vertex& border : tile.borders)
        {
            if (border.on(edge))
            {
                vertices.push_back(border.vertex);
            }
        }
        return vertices;
    }

    // The largest distance from a vertex on one tile's edge to the nearest on the other's
    double
        edge_gap(const run_tile& first, const tile_edge first_edge, const run_tile& second, const tile_edge second_edge)
    {
        double gap = 0.0;
        for (const std::uint32_t a : border_on(first, first_edge))
        {
            double nearest = std::numeric_limits<double>::infinity();
            for (const std::uint32_t b : border_on(second, second_edge))
            {
                nearest =
                    std::min(nearest, (first.positions[a].cast<double>() - second.positions[b].cast<double>()).norm());
            }
            gap = std::max(gap, nearest);
        }
        return gap;
    }

    // A flat tile of grid × grid quads whose vertices are on the chords between its corners (ECEF), in its anchor's
    // frame: its border vertices lie exactly on its border planes
    tile_mesh chord_tile(const geo::cell_id tile, const int grid)
    {
        tile_mesh mesh;
        mesh.tile = tile;
        mesh.lod = tile.level();
        mesh.anchor = tile.ancestor(geo::anchor_level);
        const std::array<Eigen::Vector3d, 4> corners = geo::tile_corners_ecef(tile); // SW, SE, NE, NW
        const geo::rigid_transform to_anchor = geo::anchor_frame(mesh.anchor).inverse();
        mesh.origin = to_anchor.apply((corners[0] + corners[1] + corners[2] + corners[3]) / 4.0);
        for (int j = 0; j <= grid; ++j)
        {
            for (int i = 0; i <= grid; ++i)
            {
                const double u = static_cast<double>(i) / grid;
                const double v = static_cast<double>(j) / grid;
                const Eigen::Vector3d north = corners[3] + u * (corners[2] - corners[3]);
                const Eigen::Vector3d south = corners[0] + u * (corners[1] - corners[0]);
                const Eigen::Vector3d point = north + v * (south - north);
                mesh.positions.push_back((to_anchor.apply(point) - mesh.origin).cast<float>());
                mesh.normals.push_back(Eigen::Vector3f::UnitZ());
            }
        }
        const auto row = static_cast<std::uint32_t>(grid + 1);
        for (std::uint32_t j = 0; j < static_cast<std::uint32_t>(grid); ++j)
        {
            for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(grid); ++i)
            {
                const std::uint32_t nw = j * row + i;
                const std::uint32_t sw = nw + row;
                mesh.indices.insert(mesh.indices.end(), { sw, sw + 1, nw + 1, sw, nw + 1, nw });
                for (int half = 0; half < 2; ++half)
                {
                    mesh.faces.classes.push_back(1);
                    mesh.faces.materials.push_back(0);
                    mesh.faces.reflectivity.push_back(26);
                    mesh.faces.flags.push_back(0);
                }
            }
        }
        return mesh;
    }
} // namespace

TEST_CASE_METHOD(tiles_fixture, "World asset tiles: a fixture tile loads with its face arrays", "[world_asset]")
{
    const world_asset_pack pack = open_fixture();
    const tile_mesh a = require_tile(pack, fixture_tile_a());
    const tile_entry entry = *pack.index().find(fixture_tile_a(), 20);

    CHECK(a.tile == fixture_tile_a());
    CHECK(a.lod == 20);
    CHECK(a.cell_version == 2); // the pinned one
    CHECK(a.anchor == fixture_anchor_p());
    CHECK(a.gltf_hash == entry.gltf_hash);
    CHECK(a.origin == entry.origin);

    // 5 × 5 vertices, 4 × 4 quads of two triangles, one face attribute set per triangle
    REQUIRE(a.positions.size() == 25);
    REQUIRE(a.normals.size() == 25);
    REQUIRE(a.face_count() == 32);
    REQUIRE(a.faces.size() == 32);
    CHECK(std::ranges::all_of(a.indices, [](const std::uint32_t index) { return index < 25; }));

    // z up in the anchor frame: row j = 0 is the north edge, column i = 0 the west edge; the surface is level within
    // the bump, and its normals point up
    CHECK(a.positions[0].y() > a.positions[20].y() + 20.0F);
    CHECK(a.positions[4].x() > a.positions[0].x() + 15.0F);
    for (std::size_t vertex = 0; vertex < a.positions.size(); ++vertex)
    {
        INFO("vertex " << vertex);
        CHECK(std::abs(a.positions[vertex].z()) < 0.35F);
        CHECK((a.positions[vertex].array() >= entry.aabb_min.array()).all());
        CHECK((a.positions[vertex].array() <= entry.aabb_max.array()).all());
        CHECK(std::abs(a.normals[vertex].norm() - 1.0F) < 1e-5F);
        CHECK(a.normals[vertex].z() > 0.9F);
    }

    // The face arrays in glTF's triangle order
    CHECK(a.faces.classes[face_of(0, 0, 0)] == 3); // sidewalk along the north edge
    CHECK(a.faces.classes[face_of(2, 1, 0)] == 1); // road
    CHECK(a.faces.classes[face_of(1, 1, 1)] == 0); // unknown
    CHECK(a.faces.classes[face_of(3, 3, 0)] == 30); // vegetation
    CHECK(a.faces.classes[face_of(3, 3, 1)] == 30);
    CHECK(a.faces.reflectivity[face_of(2, 1, 0)] == 26); // road's 0.10
    CHECK(a.faces.filled(face_of(2, 2, 0)));
    CHECK(a.faces.changed(face_of(1, 2, 0))); // version 2 only
    CHECK(std::ranges::count_if(a.faces.flags, [](const std::uint8_t flags) { return flags != 0; }) == 2);
    CHECK(std::ranges::all_of(a.faces.materials, [](const std::uint8_t material) { return material == 0; }));

    SECTION("a finer tile finds the LOD covering it")
    {
        const tile_mesh lod = require_tile(pack, fixture_tile_a(), 19);
        CHECK(lod.tile == fixture_tile_a().ancestor(19));
        CHECK(lod.lod == 19);
        CHECK(lod.face_count() == 32);
        CHECK(lod.positions[4].x() - lod.positions[0].x() > 30.0F); // a 50 m cell
    }

    SECTION("an unpinned version loads by its entry")
    {
        std::optional<tile_entry> first;
        for (std::size_t at = 0; at < pack.index().entry_count(); ++at)
        {
            const tile_entry candidate = pack.index().entry(at);
            if (candidate.tile == fixture_tile_a() && candidate.cell_version == 1)
            {
                first = candidate;
            }
        }
        REQUIRE(first.has_value());
        result<tile_mesh> old = load(pack, *first);
        REQUIRE(old.has_value());
        CHECK(old->cell_version == 1);
        CHECK(old->positions != a.positions); // a lower bump
        CHECK_FALSE(old->faces.changed(face_of(1, 2, 0)));
    }

    SECTION("loading again gives the same tile")
    {
        CHECK(require_tile(pack, fixture_tile_a()) == a);
    }

    CHECK(cache_.statistics().meshes == 0); // every load released its assets
}

TEST_CASE_METHOD(tiles_fixture, "World asset tiles: a changed, missing or foreign file is refused", "[world_asset]")
{
    const avis::tests::temporary_directory directory;
    const std::filesystem::path copy = copy_fixture(directory.path());
    result<world_asset_pack> opened = world_asset_pack::open(copy);
    REQUIRE(opened.has_value());
    const world_asset_pack& pack = *opened;

    SECTION("a changed byte is hash_mismatch, before the file is parsed")
    {
        const std::filesystem::path file = pack.tile_path(*pack.index().find(fixture_tile_a(), 20));
        std::fstream stream{ file, std::ios::in | std::ios::out | std::ios::binary };
        stream.seekp(12); // the JSON chunk's length: the changed file doesn't parse either
        stream.put('\x7f');
        stream.close();
        const result<tile_mesh> loaded = load(pack, fixture_tile_a());
        REQUIRE_FALSE(loaded.has_value());
        CHECK(is_error(loaded.error(), world_asset_error_kind::hash_mismatch));
        CHECK_THAT(loaded.error().message, Catch::Matchers::ContainsSubstring(fixture_tile_a().to_string()));
    }

    SECTION("a missing file is tile_missing")
    {
        std::filesystem::remove(pack.tile_path(*pack.index().find(fixture_tile_b(), 20)));
        const result<tile_mesh> loaded = load(pack, fixture_tile_b());
        REQUIRE_FALSE(loaded.has_value());
        CHECK(is_error(loaded.error(), world_asset_error_kind::tile_missing));
    }

    SECTION("a tile the index doesn't have is tile_missing")
    {
        const geo::cell_id elsewhere = *geo::cell_id::from_xyz(20, fixture_tile_a().x(), fixture_tile_a().y() + 1);
        const result<tile_load_sender> sender = load_tile(cache_, pack, elsewhere, 20);
        REQUIRE_FALSE(sender.has_value());
        CHECK(is_error(sender.error(), world_asset_error_kind::tile_missing));
        CHECK_FALSE(load_tile(cache_, pack, fixture_tile_a().ancestor(18), 20).has_value()); // coarser than lod
    }

    SECTION("a glTF without AVIS_face_attributes isn't a tile")
    {
        const tile_entry entry = *pack.index().find(fixture_tile_a(), 20);
        result<scene::gltf_asset_set> set = threading::sync_wait_result(cache_.load_gltf(pack.tile_path(entry)));
        REQUIRE(set.has_value());
        CHECK(set->file_hash == entry.gltf_hash);
        const result<tile_mesh> mesh = world_asset::detail::take_tile_mesh(cache_, *set, entry);
        REQUIRE_FALSE(mesh.has_value());
        CHECK(is_error(mesh.error(), world_asset_error_kind::tile_invalid));
        CHECK_THAT(mesh.error().message, Catch::Matchers::ContainsSubstring("AVIS_face_attributes"));
    }

    SECTION("the importer checks an expected hash itself")
    {
        const tile_entry entry = *pack.index().find(fixture_tile_a(), 20);
        const result<scene::gltf_asset_set> wrong =
            threading::sync_wait_result(cache_.load_gltf(pack.tile_path(entry), {}, entry.gltf_hash ^ 1));
        REQUIRE_FALSE(wrong.has_value());
        CHECK(scene::is_error(wrong.error(), scene::error_kind::gltf_hash_mismatch));
        result<scene::gltf_asset_set> right =
            threading::sync_wait_result(cache_.load_gltf(pack.tile_path(entry), {}, entry.gltf_hash));
        REQUIRE(right.has_value());
        CHECK(right->file_hash == entry.gltf_hash);
        cache_.release_all(*right);
    }

    CHECK(cache_.statistics().meshes == 0);
}

TEST_CASE_METHOD(tiles_fixture, "World asset tiles: the run frame of any anchor", "[world_asset]")
{
    const world_asset_pack pack = open_fixture();
    const tile_mesh a = require_tile(pack, fixture_tile_a());

    SECTION("another anchor's run frame matches avis::geo's transform within 0.1 mm")
    {
        const geo::run_frame frame = frame_of(fixture_anchor_q());
        const geo::rigid_transform transform = geo::anchor_to_run(fixture_anchor_p(), fixture_anchor_q());
        const run_tile tile = to_run_frame(a, frame);
        REQUIRE(tile.positions.size() == a.positions.size());
        CHECK(tile.indices == a.indices);
        CHECK(tile.faces == a.faces);
        CHECK(tile.tile == a.tile);
        CHECK(tile.anchor == a.anchor);
        for (std::size_t vertex = 0; vertex < a.positions.size(); ++vertex)
        {
            INFO("vertex " << vertex);
            const Eigen::Vector3d stored = a.origin + a.positions[vertex].cast<double>();
            CHECK((tile.positions[vertex].cast<double>() - transform.apply(stored)).norm() < 1e-4);

            // The same point through geodetic coordinates
            const geo::geodetic point = geo::anchor_to_geodetic(stored, fixture_anchor_p());
            const Eigen::Vector3d through_geodetic = geo::geodetic_to_anchor(point, fixture_anchor_q());
            CHECK((tile.positions[vertex].cast<double>() - through_geodetic).norm() < 1e-4);

            CHECK(
                (tile.normals[vertex].cast<double>() - transform.apply_direction(a.normals[vertex].cast<double>()))
                    .norm() < 1e-6);
            CHECK((tile.positions[vertex].array() >= tile.bounds.minimum.array()).all());
            CHECK((tile.positions[vertex].array() <= tile.bounds.maximum.array()).all());
        }
        CHECK(tile.bounds.minimum.x() < -400.0F); // A is about 17 leaves west of Q's centre
    }

    SECTION("its own anchor's run frame keeps the stored values")
    {
        const run_tile tile = to_run_frame(a, frame_of(fixture_anchor_p()));
        for (std::size_t vertex = 0; vertex < a.positions.size(); ++vertex)
        {
            CHECK(
                (tile.positions[vertex].cast<double>() - (a.origin + a.positions[vertex].cast<double>())).norm() <
                1e-5);
        }
    }

    SECTION("the border vertices, whatever the run frame")
    {
        const run_tile tile = to_run_frame(a, frame_of(fixture_anchor_p()));
        CHECK(tile.borders == to_run_frame(a, frame_of(fixture_anchor_q())).borders);
        REQUIRE(tile.borders.size() == 16); // the 5 × 5 grid's rim
        CHECK(std::ranges::is_sorted(tile.borders, {}, &border_vertex::vertex));
        CHECK(border_on(tile, tile_edge::north) == std::vector<std::uint32_t>{ 0, 1, 2, 3, 4 });
        CHECK(border_on(tile, tile_edge::south) == std::vector<std::uint32_t>{ 20, 21, 22, 23, 24 });
        CHECK(border_on(tile, tile_edge::west) == std::vector<std::uint32_t>{ 0, 5, 10, 15, 20 });
        CHECK(border_on(tile, tile_edge::east) == std::vector<std::uint32_t>{ 4, 9, 14, 19, 24 });
        CHECK(
            std::ranges::count_if(tile.borders, [](const border_vertex& b) { return std::popcount(b.edges) == 2; }) ==
            4);
    }
}

TEST_CASE_METHOD(tiles_fixture, "World asset tiles: neighbours weld without gaps", "[world_asset]")
{
    const world_asset_pack pack = open_fixture();
    const geo::run_frame frame = frame_of(fixture_anchor_p());
    const tile_mesh a = require_tile(pack, fixture_tile_a());
    const tile_mesh b = require_tile(pack, fixture_tile_b());
    const tile_mesh c = require_tile(pack, fixture_tile_c()); // not a neighbour

    std::vector<run_tile> tiles{ to_run_frame(a, frame), to_run_frame(b, frame), to_run_frame(c, frame) };
    const double before = edge_gap(tiles[0], tile_edge::east, tiles[1], tile_edge::west);
    CHECK(before < 1e-5); // the same points, rounded relative to two origins

    SECTION("A's east edge and B's west edge become one")
    {
        const std::vector<Eigen::Vector3f> a_positions = tiles[0].positions;
        const std::vector<Eigen::Vector3f> c_positions = tiles[2].positions;
        const weld_report report = weld_borders(tiles);
        CHECK(report.warnings.empty());
        CHECK(report.welded_vertices == 10);
        CHECK(report.moved_vertices <= 5);
        CHECK(edge_gap(tiles[0], tile_edge::east, tiles[1], tile_edge::west) == 0.0);
        CHECK(edge_gap(tiles[1], tile_edge::west, tiles[0], tile_edge::east) == 0.0);
        CHECK(tiles[0].positions == a_positions); // A has the lower id: its values win
        CHECK(tiles[2].positions == c_positions);

        // Welding again changes nothing
        const weld_report again = weld_borders(tiles);
        CHECK(again.welded_vertices == 10);
        CHECK(again.moved_vertices == 0);
    }

    SECTION("the result doesn't depend on the tiles' order")
    {
        std::vector<run_tile> reversed{ tiles.rbegin(), tiles.rend() };
        weld_borders(tiles);
        weld_borders(reversed);
        CHECK(reversed[2].positions == tiles[0].positions);
        CHECK(reversed[1].positions == tiles[1].positions);
        CHECK(reversed[1].bounds.minimum == tiles[1].bounds.minimum);
    }

    SECTION("a border vertex moved along the edge is reported, and left where it is")
    {
        tile_mesh moved = b;
        moved.positions[10].y() += 0.005F; // the west edge's middle vertex, 5 mm north, still on the edge
        std::vector<run_tile> with_moved{ to_run_frame(a, frame), to_run_frame(moved, frame) };
        REQUIRE(with_moved[1].borders == tiles[1].borders);
        const Eigen::Vector3f moved_position = with_moved[1].positions[10];
        const weld_report report = weld_borders(with_moved);
        REQUIRE(report.warnings.size() == 2);
        CHECK(report.warnings[0].tile == fixture_tile_a());
        CHECK(report.warnings[0].vertex == 14); // A's east edge's middle vertex
        CHECK(report.warnings[0].neighbour == fixture_tile_b());
        CHECK(report.warnings[1].tile == fixture_tile_b());
        CHECK(report.warnings[1].vertex == 10);
        CHECK(report.warnings[1].neighbour == fixture_tile_a());
        for (const weld_warning& warning : report.warnings)
        {
            CHECK(std::abs(warning.distance_m - 0.005) < 1e-4);
        }
        CHECK(report.welded_vertices == 8);
        CHECK(with_moved[1].positions[10] == moved_position);
    }

    SECTION("a vertex moved by less than the tolerance is welded")
    {
        tile_mesh moved = b;
        moved.positions[10].y() += 0.0005F;
        std::vector<run_tile> with_moved{ to_run_frame(a, frame), to_run_frame(moved, frame) };
        const weld_report report = weld_borders(with_moved);
        CHECK(report.warnings.empty());
        CHECK(report.welded_vertices == 10);
        CHECK(with_moved[1].positions[10] == with_moved[0].positions[14]);
    }
}

TEST_CASE("World asset tiles: welding across anchors and at a corner of four tiles", "[world_asset][unit]")
{
    // Four tiles around a corner on the border between anchors P (west) and Q (east)
    const std::uint32_t x = fixture_tile_c().x(); // Q's westernmost column
    const std::uint32_t y = fixture_tile_c().y();
    const std::vector<geo::cell_id> cells{ *geo::cell_id::from_xyz(20, x - 1, y),
                                           *geo::cell_id::from_xyz(20, x, y),
                                           *geo::cell_id::from_xyz(20, x - 1, y + 1),
                                           *geo::cell_id::from_xyz(20, x, y + 1) };
    REQUIRE(cells[0].ancestor(geo::anchor_level) == fixture_anchor_p());
    REQUIRE(cells[1].ancestor(geo::anchor_level) == fixture_anchor_q());

    const geo::run_frame frame = frame_of(fixture_anchor_p());
    std::vector<run_tile> tiles;
    for (const geo::cell_id cell : cells)
    {
        tiles.push_back(to_run_frame(chord_tile(cell, 2), frame));
        REQUIRE(tiles.back().borders.size() == 8);
    }
    CHECK(edge_gap(tiles[0], tile_edge::east, tiles[1], tile_edge::west) < 1e-4);

    std::vector<run_tile> shuffled{ tiles[3], tiles[0], tiles[2], tiles[1] };
    const weld_report report = weld_borders(tiles);
    CHECK(report.warnings.empty());
    // Each of the four shared edges has three vertices on both sides; the centre corner is on all four tiles
    CHECK(report.welded_vertices == 4 * 3 * 2 - 4);
    CHECK(edge_gap(tiles[0], tile_edge::east, tiles[1], tile_edge::west) == 0.0);
    CHECK(edge_gap(tiles[2], tile_edge::east, tiles[3], tile_edge::west) == 0.0);
    CHECK(edge_gap(tiles[0], tile_edge::south, tiles[2], tile_edge::north) == 0.0);
    CHECK(edge_gap(tiles[1], tile_edge::south, tiles[3], tile_edge::north) == 0.0);

    // The centre: vertex 8 (south-east) of the first, 6 of the second, 2 of the third, 0 of the fourth, all at the
    // value of the tile with the lowest id
    const auto lowest =
        std::ranges::min_element(tiles, {}, [](const run_tile& tile) { return tile.tile.value(); }) - tiles.begin();
    const std::array<std::uint32_t, 4> centre{ 8, 6, 2, 0 };
    for (std::size_t at = 0; at < tiles.size(); ++at)
    {
        CHECK(tiles[at].positions[centre[at]] == tiles[static_cast<std::size_t>(lowest)].positions[centre[lowest]]);
    }

    weld_borders(shuffled);
    CHECK(shuffled[1].positions == tiles[0].positions);
    CHECK(shuffled[3].positions == tiles[1].positions);
    CHECK(shuffled[2].positions == tiles[2].positions);
    CHECK(shuffled[0].positions == tiles[3].positions);

    SECTION("tiles of different levels or two entries of one tile aren't neighbours")
    {
        std::vector<run_tile> mixed{ to_run_frame(chord_tile(cells[0], 2), frame),
                                     to_run_frame(chord_tile(cells[0], 2), frame),
                                     to_run_frame(chord_tile(cells[1].ancestor(19), 2), frame) };
        const weld_report none = weld_borders(mixed);
        CHECK(none.welded_vertices == 0);
        CHECK(none.warnings.empty());
    }
}

TEST_CASE("World asset tiles: the world's bounds hold every tile", "[world_asset]")
{
    const result<world_asset_pack> pack = world_asset_pack::open(fixture_directory());
    REQUIRE(pack.has_value());
    for (const geo::cell_id anchor : { fixture_anchor_p(), fixture_anchor_q() })
    {
        const geo::run_frame frame = frame_of(anchor);
        const scene::aabb bounds = world_bounds(*pack, frame);
        REQUIRE_FALSE(bounds.empty());
        for (const tile_entry& entry : pack->index().tiles())
        {
            const geo::rigid_transform transform = geo::anchor_to_run(entry.anchor, anchor);
            for (int corner = 0; corner < 8; ++corner)
            {
                const Eigen::Vector3d local{ (corner & 1) != 0 ? entry.aabb_max.x() : entry.aabb_min.x(),
                                             (corner & 2) != 0 ? entry.aabb_max.y() : entry.aabb_min.y(),
                                             (corner & 4) != 0 ? entry.aabb_max.z() : entry.aabb_min.z() };
                const Eigen::Vector3d point = transform.apply(entry.origin + local);
                CHECK((point.array() >= bounds.minimum.cast<double>().array()).all());
                CHECK((point.array() <= bounds.maximum.cast<double>().array()).all());
            }
        }
        // From the west edge of A's LOD to C's east edge, and the LOD's two leaves north to south
        const Eigen::Vector3f size = bounds.maximum - bounds.minimum;
        CHECK(size.x() > 10 * 24.0F); // 11 leaves, from the LOD's west edge
        CHECK(size.x() < 12 * 26.0F);
        CHECK(size.y() > 40.0F); // the level-19 LOD is two leaves high
        CHECK(size.y() < 60.0F);
    }

    SECTION("a pack without tiles has empty bounds")
    {
        const avis::tests::temporary_directory directory;
        const std::filesystem::path small = directory.path() / "small";
        std::filesystem::create_directories(small);
        std::ofstream{ small / "manifest.yaml", std::ios::binary } << small_manifest();
        const std::vector<std::byte> index = index_writer{}.bytes();
        std::ofstream{ small / "index.bin", std::ios::binary }.write(
            reinterpret_cast<const char*>(index.data()), static_cast<std::streamsize>(index.size()));
        const result<world_asset_pack> empty = world_asset_pack::open(small);
        REQUIRE(empty.has_value());
        CHECK(world_bounds(*empty, frame_of(fixture_anchor_p())).empty());
    }
}
