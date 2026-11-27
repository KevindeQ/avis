// Tile payloads (docs/tasks/16-geo-and-world-assets.md §16.6): the class filters and the slope limit, the payload's
// layout and renumbering, byte-identical payloads across calls and thread counts, and the session-independent key.

#include "helpers/runtime_fixture.h"
#include "world_asset_test_support.h"

#include "avis/network/byte_views.h"
#include "avis/network/key_expressions.h"
#include "avis/runtime.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/threading/parallel_helpers.h"
#include "avis/world_asset/class_table.h"
#include "avis/world_asset/tile_mesh.h"
#include "avis/world_asset/tile_payload.h"
#include "avis/world_asset/world_asset_pack.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <numbers>
#include <thread>
#include <vector>

using namespace avis;
using namespace avis::world_asset;
using namespace avis::tests::world_asset;
using network::protocol::world_host::tile_payload;

namespace
{
    constexpr class_id unknown = 0;
    constexpr class_id road = 1;
    constexpr class_id kerb = 4;
    constexpr class_id wall = 11;

    constexpr std::array<tile_filter, 4> every_filter{
        tile_filter::ground, tile_filter::drivable, tile_filter::obstacle, tile_filter::all
    };

    // A triangle tilted about the x axis by slope_deg, facing up for slopes below 90°, at x offset
    struct face_spec
    {
        class_id face_class = road;
        double slope_deg = 0.0;
        std::uint8_t flags = 0;
    };

    // One triangle per spec, each with its own three vertices, placed 2 m apart in x
    tile_mesh tile_of(const std::vector<face_spec>& specs)
    {
        tile_mesh mesh;
        mesh.tile = fixture_tile_a();
        mesh.anchor = fixture_anchor_p();
        mesh.gltf_hash = 0x0123'4567'89ab'cdefULL;
        for (const face_spec& spec : specs)
        {
            const auto x = static_cast<float>(2 * mesh.face_count());
            const double angle = spec.slope_deg * std::numbers::pi / 180.0;
            // The edge along +x stays level; the third corner goes "uphill" along the tilted y direction
            const Eigen::Vector3f tilted{ 0.0F,
                                          static_cast<float>(std::cos(angle)),
                                          static_cast<float>(std::sin(angle)) };
            const auto first = static_cast<std::uint32_t>(mesh.positions.size());
            mesh.positions.insert(
                mesh.positions.end(),
                { { x, 0.0F, 0.0F }, { x + 1.0F, 0.0F, 0.0F }, Eigen::Vector3f{ x, 0.0F, 0.0F } + tilted });
            const Eigen::Vector3f normal{ 0.0F,
                                          -static_cast<float>(std::sin(angle)),
                                          static_cast<float>(std::cos(angle)) };
            mesh.normals.insert(mesh.normals.end(), { normal, normal, normal });
            mesh.indices.insert(mesh.indices.end(), { first, first + 1, first + 2 });
            mesh.faces.classes.push_back(spec.face_class);
            mesh.faces.materials.push_back(static_cast<std::uint8_t>(mesh.faces.materials.size()));
            mesh.faces.reflectivity.push_back(0);
            mesh.faces.flags.push_back(spec.flags);
        }
        return mesh;
    }

    class payload_fixture : public avis::tests::runtime_fixture
    {
    protected:
        tile_mesh load(const geo::cell_id tile)
        {
            result<world_asset_pack> pack = world_asset_pack::open(fixture_directory());
            REQUIRE(pack.has_value());
            result<tile_load_sender> sender = load_tile(cache_, *pack, tile, 20);
            REQUIRE(sender.has_value());
            result<tile_mesh> mesh = threading::sync_wait_result(std::move(*sender));
            REQUIRE(mesh.has_value());
            return std::move(*mesh);
        }

        scene::asset_cache cache_{ avis::runtime::io_context() };
    };
} // namespace

TEST_CASE("World asset payloads: slopes and filters", "[world_asset][unit]")
{
    const Eigen::Vector3f o{ 0.0F, 0.0F, 0.0F };
    CHECK(face_slope_deg(o, { 1, 0, 0 }, { 0, 1, 0 }) == Catch::Approx(0.0));
    CHECK(face_slope_deg(o, { 0, 1, 0 }, { 1, 0, 0 }) == Catch::Approx(180.0)); // facing down
    CHECK(face_slope_deg(o, { 1, 0, 0 }, { 0, 0, 1 }) == Catch::Approx(90.0)); // vertical
    CHECK(face_slope_deg(o, { 1, 0, 0 }, { 0, 1, 1 }) == Catch::Approx(45.0));
    CHECK(face_slope_deg(o, { 1, 0, 0 }, { 2, 0, 0 }) == 90.0); // degenerate

    const class_table& table = avis_class_table();
    REQUIRE(table.slope_limit_deg() == 30.0);
    struct expectation
    {
        class_id face_class;
        double slope_deg;
        bool ground;
        bool drivable;
    };
    const std::vector<expectation> expectations{
        { road, 0.0, true, true },      { road, 30.0, true, true },      { road, 31.0, false, false },
        { kerb, 10.0, true, false },    { kerb, 90.0, false, false },    { wall, 0.0, false, false },
        { unknown, 10.0, true, false }, { unknown, 45.0, false, false }, { 40, 0.0, false, false }, // car
        { 99, 0.0, false, false }, // not in the table
    };
    for (const expectation& e : expectations)
    {
        INFO("class " << int{ e.face_class } << " at " << e.slope_deg << "°");
        CHECK(passes(tile_filter::ground, e.face_class, e.slope_deg, table) == e.ground);
        CHECK(passes(tile_filter::drivable, e.face_class, e.slope_deg, table) == e.drivable);
        CHECK(passes(tile_filter::obstacle, e.face_class, e.slope_deg, table) == !e.ground);
        CHECK(passes(tile_filter::all, e.face_class, e.slope_deg, table));
    }
}

TEST_CASE("World asset payloads: a filtered payload's faces and vertices", "[world_asset][unit]")
{
    // A kerb top and a kerb side, flat and steep road, a wall, flat and steep unknown
    const tile_mesh mesh = tile_of(
        { { kerb, 0.0 },
          { kerb, 89.0 },
          { road, 5.0, face_filled },
          { road, 45.0 },
          { wall, 0.0 },
          { unknown, 0.0, face_filled | face_changed },
          { unknown, 60.0 } });

    SECTION("ground keeps the gentle ground and unknown faces, in order, with only their vertices")
    {
        const tile_payload payload = make_tile_payload(mesh, tile_filter::ground);
        CHECK(payload.face_class == std::vector<std::uint8_t>{ kerb, road, unknown });
        CHECK(payload.face_material == std::vector<std::uint8_t>{ 0, 2, 5 }); // the faces' own values
        CHECK(payload.face_filled == std::vector<std::uint8_t>{ 0, 1, 1 });
        REQUIRE(payload.positions.size() == 9);
        CHECK(payload.indices == std::vector<std::uint32_t>{ 0, 1, 2, 3, 4, 5, 6, 7, 8 });
        CHECK(payload.positions[3] == mesh.positions[6]); // the road face's vertices follow the kerb top's
        CHECK(payload.positions[6] == mesh.positions[15]);
        REQUIRE(payload.normals.has_value());
        CHECK(payload.normals->size() == 9);
        CHECK((*payload.normals)[3] == mesh.normals[6]);
    }

    SECTION("the other filters")
    {
        CHECK(make_tile_payload(mesh, tile_filter::drivable).face_class == std::vector<std::uint8_t>{ road });
        CHECK(
            make_tile_payload(mesh, tile_filter::obstacle).face_class ==
            std::vector<std::uint8_t>{ kerb, road, wall, unknown });

        const tile_payload all = make_tile_payload(mesh, tile_filter::all);
        CHECK(all.positions == mesh.positions);
        CHECK(all.indices == mesh.indices);
        CHECK(all.face_class == mesh.faces.classes);
        CHECK(all.face_material == mesh.faces.materials);
        CHECK(*all.normals == mesh.normals);
    }

    SECTION("shared vertices are kept once, in the tile's order")
    {
        tile_mesh shared = mesh;
        shared.indices = { 6, 7, 8, 0, 1, 2, 6, 8, 0 }; // a road face first, then the kerb top, then one using both
        shared.faces.classes = { road, kerb, road };
        shared.faces.materials = { 0, 0, 0 };
        shared.faces.reflectivity = { 0, 0, 0 };
        shared.faces.flags = { 0, 0, 0 };
        const tile_payload payload = make_tile_payload(shared, tile_filter::ground);
        CHECK(payload.positions.size() == 6); // vertices 0, 1, 2, 6, 7, 8
        CHECK(payload.indices == std::vector<std::uint32_t>{ 3, 4, 5, 0, 1, 2, 3, 5, 0 });
    }

    SECTION("nothing passes: an empty payload")
    {
        const tile_payload payload = make_tile_payload(tile_of({ { wall, 0.0 } }), tile_filter::ground);
        CHECK(payload.positions.empty());
        CHECK(payload.indices.empty());
        CHECK(payload.face_class.empty());
        REQUIRE(payload.normals.has_value());
        CHECK(payload.normals->empty());
    }
}

TEST_CASE_METHOD(
    payload_fixture, "World asset payloads: byte-identical across calls and thread counts", "[world_asset]")
{
    const tile_mesh c = load(fixture_tile_c()); // a steep bump: some of its road faces are obstacles
    const tile_mesh a = load(fixture_tile_a());

    for (const tile_mesh* mesh : { &a, &c })
    {
        // One thread, every filter in turn
        std::vector<std::vector<std::byte>> single;
        for (const tile_filter filter : every_filter)
        {
            result<std::vector<std::byte>> bytes = derive_tile_payload(*mesh, filter);
            REQUIRE(bytes.has_value());
            CHECK(derive_tile_payload(*mesh, filter).value() == *bytes); // a second call
            single.push_back(std::move(*bytes));
        }

        // One thread per filter, twice over, all at once
        std::vector<result<std::vector<std::byte>>> parallel(2 * every_filter.size());
        {
            std::vector<std::jthread> threads;
            for (std::size_t at = 0; at < parallel.size(); ++at)
            {
                threads.emplace_back(
                    [&, at] { parallel[at] = derive_tile_payload(*mesh, every_filter[at % every_filter.size()]); });
            }
        }
        for (std::size_t at = 0; at < parallel.size(); ++at)
        {
            REQUIRE(parallel[at].has_value());
            CHECK(*parallel[at] == single[at % every_filter.size()]);
        }

        // The bytes are the message body: they decode to the payload
        const result<tile_payload> decoded = network::from_bytes<tile_payload>(single[0]);
        REQUIRE(decoded.has_value());
        const tile_payload ground = make_tile_payload(*mesh, tile_filter::ground);
        CHECK(decoded->positions == ground.positions);
        CHECK(decoded->indices == ground.indices);
        CHECK(decoded->face_class == ground.face_class);
        CHECK(decoded->normals == ground.normals);
    }

    // Ground and obstacle split every face; ground keeps only gentle ground-class (or unknown) faces
    const class_table& table = avis_class_table();
    const tile_payload ground = make_tile_payload(c, tile_filter::ground);
    const tile_payload obstacle = make_tile_payload(c, tile_filter::obstacle);
    CHECK(ground.face_class.size() + obstacle.face_class.size() == c.face_count());
    CHECK(ground.face_class.size() > 0);
    std::size_t steep_road = 0;
    for (std::size_t face = 0; face < obstacle.face_class.size(); ++face)
    {
        const std::uint32_t* corners = &obstacle.indices[face * 3];
        const double slope = face_slope_deg(
            obstacle.positions[corners[0]], obstacle.positions[corners[1]], obstacle.positions[corners[2]]);
        if (obstacle.face_class[face] == road)
        {
            CHECK(slope > table.slope_limit_deg());
            ++steep_road;
        }
    }
    CHECK(steep_road > 0);
    for (std::size_t face = 0; face < ground.face_class.size(); ++face)
    {
        const std::uint32_t* corners = &ground.indices[face * 3];
        const double slope =
            face_slope_deg(ground.positions[corners[0]], ground.positions[corners[1]], ground.positions[corners[2]]);
        CHECK(slope <= table.slope_limit_deg());
        CHECK((table.is_ground(ground.face_class[face]) || ground.face_class[face] == unknown));
    }

    // Tile A is gentle: ground is everything but its vegetation quad
    const tile_payload a_ground = make_tile_payload(a, tile_filter::ground);
    CHECK(a_ground.face_class.size() == a.face_count() - 2);
    CHECK(a_ground.positions.size() == a.positions.size() - 1); // the south-east corner is only the vegetation's
}

TEST_CASE("World asset payloads: the session-independent key", "[world_asset][unit]")
{
    tile_mesh mesh;
    mesh.tile = fixture_tile_a();
    mesh.lod = 20;
    mesh.gltf_hash = 0x0123'4567'89ab'cdefULL;
    const result<std::string> key = tile_payload_key("two_tiles", mesh, tile_filter::ground);
    REQUIRE(key.has_value());
    CHECK(*key == std::format("avis/world/two_tiles/tile/{}/20/0123456789abcdef/ground", fixture_tile_a().value()));
    CHECK(
        *key ==
        network::keys::world_tile("two_tiles", fixture_tile_a().value(), 20, mesh.gltf_hash, tile_filter::ground)
            .value());
    CHECK(
        tile_payload_key("two_tiles", fixture_tile_a().ancestor(19), 19, 1, tile_filter::all).value() ==
        network::keys::world_tile("two_tiles", fixture_tile_a().ancestor(19).value(), 19, 1, tile_filter::all).value());
    CHECK_FALSE(tile_payload_key("not a valid id", mesh, tile_filter::all).has_value());
}
