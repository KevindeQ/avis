// 12.24: the world tile representation. LOD selection follows screen size and the bias; a tile is placed by its
// anchor's transform within 0.1 mm of avis::geo's; filled and changed faces are coloured with the debug colouring;
// actors' large height offsets get a marker.

#include "representation/lidar_representation.h"
#include "representation/material_cache.h"
#include "representation/presentation_state.h"
#include "representation/shared_assets.h"
#include "representation/world_tile_representation.h"
#include "simulation/scene_applier.h"

#include "avis/geo/frames.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/scene.h"
#include "avis/world_asset/face_attributes.h"
#include "avis/world_asset/tile_mesh.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <vector>

#include "../world_asset/world_asset_test_support.h"

namespace
{
    namespace representation = avis::workbench::representation;
    namespace protocol = avis::network::protocol;
    namespace scene = avis::scene;
    using namespace avis::scene::components;
    using Catch::Matchers::WithinAbs;

    class tiles_fixture
    {
    public:
        tiles_fixture()
        {
            auto created = representation::shared_assets::create(assets_);
            REQUIRE(created.has_value());
            shared_ = std::move(*created);
            materials_ = std::make_unique<representation::material_cache>(assets_);
            scene_ = std::make_unique<scene::scene>(assets_);
            tiles_ =
                std::make_unique<representation::world_tile_representation>(assets_, *materials_, *shared_, nullptr);
        }

        ~tiles_fixture()
        {
            tiles_.reset();
            scene_.reset();
            materials_.reset();
            shared_.reset();
        }

        tiles_fixture(const tiles_fixture&) = delete;
        tiles_fixture& operator=(const tiles_fixture&) = delete;

        // A tile entity at the run's origin, with its bounds in the run frame
        scene::entity
            add_tile(const avis::geo::cell_id cell, const Eigen::Vector3f& minimum, const Eigen::Vector3f& maximum)
        {
            const avis::result<scene::entity> tile =
                scene_->create_entity({ .name = cell.to_string(), .category = scene::entity_category::world_tile });
            REQUIRE(tile.has_value());
            scene_->registry().emplace<world_tile>(
                *tile,
                world_tile{ .tile_id = cell.value(),
                            .lods = { { .lod = cell.level(), .hash = cell.value() } },
                            .bounds = { .minimum = minimum, .maximum = maximum } });
            return *tile;
        }

        void update()
        {
            scene_->update_world_transforms();
            tiles_->update(*scene_, state);
            scene_->update_world_transforms();
        }

        // The view `distance` m south of the run's origin, 1080 px high, 60°, looking north
        void look_from(const float distance)
        {
            state.view =
                avis::workbench::rendering::view_point{ .eye = { 0.0f, -distance, 0.0f },
                                                        .forward = Eigen::Vector3f::UnitY(),
                                                        .vertical_field_of_view = std::numbers::pi_v<float> / 3.0f,
                                                        .viewport_height = 1080.0f };
        }

        scene::asset_cache assets_;
        std::unique_ptr<representation::shared_assets> shared_;
        std::unique_ptr<representation::material_cache> materials_;
        std::unique_ptr<scene::scene> scene_;
        std::unique_ptr<representation::world_tile_representation> tiles_;
        representation::presentation_state state = representation::presentation_state::from_settings({});
    };
} // namespace

TEST_CASE("world tiles: LOD selection follows screen size and the bias", "[workbench][unit]")
{
    // The size on screen: a 1 m sphere 100 m away, 60° over 1080 px
    const avis::workbench::rendering::view_point view{ .vertical_field_of_view = std::numbers::pi_v<float> / 3.0f,
                                                       .viewport_height = 1080.0f };
    const float expected =
        1080.0f * (1.0f / std::sqrt(100.0f * 100.0f - 1.0f)) / std::tan(std::numbers::pi_v<float> / 6.0f);
    CHECK_THAT(representation::tile_screen_size({ 0.0f, 100.0f, 0.0f }, 1.0f, view), WithinAbs(expected, 1e-3));
    CHECK(std::isinf(representation::tile_screen_size({ 0.0f, 0.5f, 0.0f }, 1.0f, view))); // the eye inside
    CHECK(representation::tile_screen_size({ 0.0f, 200.0f, 0.0f }, 1.0f, view) < expected);

    // Over 512 px it splits; each level of bias halves (or doubles) the threshold
    CHECK(representation::split_tile(513.0f, 0));
    CHECK_FALSE(representation::split_tile(511.0f, 0));
    CHECK(representation::split_tile(300.0f, 1));
    CHECK_FALSE(representation::split_tile(300.0f, 0));
    CHECK_FALSE(representation::split_tile(1000.0f, -1));
    CHECK(representation::split_tile(1100.0f, -1));
    CHECK(representation::split_tile(65.0f, 3));
    CHECK(representation::split_tile(65.0f, 9)); // clamped to 3
    CHECK_FALSE(representation::split_tile(63.0f, 9));

    // A level-19 cell over its four level-20 children: 50 m and 25 m squares around the origin. The parent's sphere
    // (radius 35.4 m) is over 512 px nearer than about 134 m.
    tiles_fixture fixture;
    const avis::geo::cell_id parent = avis::tests::world_asset::fixture_tile_a().parent();
    const scene::entity coarse = fixture.add_tile(parent, { -25.0f, -25.0f, 0.0f }, { 25.0f, 25.0f, 1.0f });
    std::vector<scene::entity> fine;
    for (std::size_t child = 0; child < 4; ++child)
    {
        const float x = (child & 2u) != 0 ? 0.0f : -25.0f;
        const float y = (child & 1u) != 0 ? 0.0f : -25.0f;
        fine.push_back(fixture.add_tile(parent.children()[child], { x, y, 0.0f }, { x + 25.0f, y + 25.0f, 1.0f }));
    }
    const auto chosen_fine = [&]
    { return std::ranges::all_of(fine, [&](const scene::entity tile) { return fixture.tiles_->chosen(tile); }); };
    const auto none_fine = [&]
    { return std::ranges::none_of(fine, [&](const scene::entity tile) { return fixture.tiles_->chosen(tile); }); };

    // No view yet: the coarsest cells
    fixture.update();
    CHECK(fixture.tiles_->chosen(coarse));
    CHECK(none_fine());
    // Nothing loads without a cache: the chosen tile shows its bounds, the others nothing
    CHECK(fixture.tiles_->bounds_part(coarse) != entt::null);
    CHECK(fixture.tiles_->bounds_part(fine[0]) == entt::null);
    CHECK(fixture.tiles_->mesh_part(coarse) == entt::null);

    // Far: the parent
    fixture.look_from(200.0f);
    CHECK_FALSE(fixture.tiles_->view_changed(*fixture.scene_, fixture.state));
    fixture.update();
    CHECK(fixture.tiles_->chosen(coarse));

    // Near: the children
    fixture.look_from(100.0f);
    CHECK(fixture.tiles_->view_changed(*fixture.scene_, fixture.state));
    fixture.update();
    CHECK_FALSE(fixture.tiles_->chosen(coarse));
    CHECK(chosen_fine());
    CHECK(fixture.tiles_->bounds_part(coarse) == entt::null);
    CHECK(fixture.tiles_->bounds_part(fine[3]) != entt::null);
    CHECK_FALSE(fixture.tiles_->view_changed(*fixture.scene_, fixture.state));

    // The bias: coarser at 100 m, finer at 200 m
    fixture.state.world_tiles.lod_bias = -1;
    CHECK(fixture.tiles_->view_changed(*fixture.scene_, fixture.state));
    fixture.update();
    CHECK(fixture.tiles_->chosen(coarse));
    CHECK(none_fine());

    fixture.state.world_tiles.lod_bias = 1;
    fixture.look_from(200.0f);
    fixture.update();
    CHECK(chosen_fine());
    fixture.state.world_tiles.lod_bias = 0;
    fixture.update();
    CHECK(fixture.tiles_->chosen(coarse));
    CHECK(fixture.tiles_->statistics().tiles == 5);
}

TEST_CASE("world tiles: a tile is placed by its anchor's transform within 0.1 mm of avis::geo's", "[workbench][unit]")
{
    // The run in anchor P, a tile stored in its neighbour Q, about 600 m east
    const avis::geo::cell_id run_anchor = avis::tests::world_asset::fixture_anchor_p();
    const avis::geo::cell_id tile_anchor = avis::tests::world_asset::fixture_anchor_q();
    const avis::geo::rigid_transform to_run = avis::geo::anchor_to_run(tile_anchor, run_anchor);
    REQUIRE(to_run.translation.norm() > 300.0);

    const Eigen::Vector3d origin{ 312.625, -187.375, 4.5 }; // anchor frame
    const Eigen::Vector3f minimum{ -12.0f, -13.0f, -0.5f };
    const Eigen::Vector3f maximum{ 12.5f, 11.0f, 6.0f };
    protocol::world_tiles message{ .step_index = 0 };
    message.anchors.push_back(
        { .anchor_cell = tile_anchor.value(), .translation = to_run.translation, .rotation = to_run.rotation });
    message.tiles.push_back(
        { .tile_id = avis::tests::world_asset::fixture_tile_c().value(),
          .anchor_cell = tile_anchor.value(),
          .lods = { { .lod = 20, .hash = 1 } },
          .origin = origin,
          .bounds_min = (origin + minimum.cast<double>()).cast<float>(),
          .bounds_max = (origin + maximum.cast<double>()).cast<float>() });

    tiles_fixture fixture;
    avis::workbench::simulation::scene_applier applier;
    const auto applied = applier.apply(
        *fixture.scene_, { { .source = 0, .message = message } }, 0, avis::simulation::simulation_duration{ 0 });
    REQUIRE(applied.problems.empty());
    const auto view = fixture.scene_->registry().view<world_tile>();
    REQUIRE(view.size() == 1);
    const scene::entity tile = *view.begin();
    fixture.update();

    // The tile's frame: a point relative to the origin, in the anchor's axes
    for (const Eigen::Vector3f& local :
         { Eigen::Vector3f::Zero().eval(), minimum, maximum, Eigen::Vector3f{ 7.25f, -3.5f, 1.0f } })
    {
        const Eigen::Vector3d expected = to_run.apply(origin + local.cast<double>());
        const Eigen::Vector3f drawn = fixture.scene_->world(tile) * local;
        INFO("local " << local.transpose());
        CHECK((drawn.cast<double>() - expected).norm() < 1e-4);
    }

    // The bounds box the representation draws until the mesh is in: its corners are the tile's bounds
    const scene::entity bounds = fixture.tiles_->bounds_part(tile);
    REQUIRE(bounds != entt::null);
    const Eigen::Vector3f corner = fixture.scene_->world(bounds) * Eigen::Vector3f::Constant(0.5f);
    CHECK((corner.cast<double>() - to_run.apply(origin + maximum.cast<double>())).norm() < 1e-4);
}

TEST_CASE("world tiles: filled and changed faces are coloured with the debug colouring", "[workbench][unit]")
{
    using avis::world_asset::face_changed;
    using avis::world_asset::face_filled;

    avis::world_asset::tile_mesh tile;
    tile.positions = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } };
    tile.normals = std::vector<Eigen::Vector3f>(4, Eigen::Vector3f::UnitZ());
    tile.indices = { 0, 1, 2, 0, 2, 3, 0, 1, 3, 1, 2, 3 };
    tile.faces.classes = { 1, 1, 30, 3 };
    tile.faces.materials = { 0, 0, 0, 0 };
    tile.faces.reflectivity = { 26, 26, 50, 40 };
    tile.faces.flags = { 0, face_filled, face_changed, face_filled | face_changed };

    const std::array<std::uint8_t, 4> magenta{ 255, 0, 255, 255 };
    const std::array<std::uint8_t, 4> orange{ 255, 140, 0, 255 };
    const auto road = representation::lidar_label_color(1);
    const auto vegetation = representation::lidar_label_color(30);
    const auto sidewalk = representation::lidar_label_color(3);

    // Off: every face in its class's colour, three vertices of its own
    scene::mesh_data data = representation::make_tile_mesh_data(tile, false);
    REQUIRE(data.positions.size() == 12);
    REQUIRE(data.color0.size() == 12);
    REQUIRE(data.normals.size() == 12);
    CHECK(data.positions[3] == tile.positions[0]);
    CHECK(data.positions[5] == tile.positions[3]);
    const auto face_color = [&](const std::size_t face) { return data.color0[face * 3 + 1]; };
    CHECK(face_color(0) == road);
    CHECK(face_color(1) == road);
    CHECK(face_color(2) == vegetation);
    CHECK(face_color(3) == sidewalk);
    CHECK(road != magenta);

    // On: filled faces magenta, changed ones orange; filled wins
    representation::recolor_tile_mesh(data, tile.faces, true);
    CHECK(face_color(0) == road);
    CHECK(face_color(1) == magenta);
    CHECK(face_color(2) == orange);
    CHECK(face_color(3) == magenta);
    CHECK(data.color0[3] == magenta);
    CHECK(data.color0[5] == magenta);
    CHECK(representation::make_tile_mesh_data(tile, true).color0 == data.color0);

    // Off again
    representation::recolor_tile_mesh(data, tile.faces, false);
    CHECK(face_color(1) == road);
    CHECK(face_color(2) == vegetation);
}

TEST_CASE("world tiles: an actor's large height offset is marked with the debug colouring", "[workbench][unit]")
{
    tiles_fixture fixture;
    const auto add_actor = [&](const double offset)
    {
        const avis::result<scene::entity> actor =
            fixture.scene_->create_entity({ .name = "actor", .category = scene::entity_category::actor });
        REQUIRE(actor.has_value());
        fixture.scene_->registry().emplace<display_shape>(
            *actor, display_shape{ .shape = shape_kind::box, .extent = { 4.0f, 2.0f, 1.5f } });
        properties values;
        values.set("actor.height_offset", offset, "m");
        fixture.scene_->registry().emplace<properties>(*actor, std::move(values));
        return *actor;
    };
    const scene::entity floating = add_actor(0.3);
    const scene::entity sunk = add_actor(-0.25);
    const scene::entity standing = add_actor(0.05);

    fixture.update();
    CHECK(fixture.tiles_->height_marker(floating) == entt::null); // off

    fixture.state.world_tiles.debug_colouring = true;
    fixture.update();
    const scene::entity above = fixture.tiles_->height_marker(floating);
    REQUIRE(above != entt::null);
    REQUIRE(fixture.scene_->alive(above));
    REQUIRE(fixture.scene_->registry().all_of<represents>(above));
    CHECK(fixture.scene_->registry().get<represents>(above).owner == floating);
    // From the box's bottom (0.75 m below its centre) 0.3 m down to the ground
    CHECK_THAT(fixture.scene_->local(above).position.z(), WithinAbs(-0.75, 1e-6));
    CHECK_THAT(fixture.scene_->local(above).scale.z(), WithinAbs(0.3, 1e-6));
    // A box below the ground: from the ground down to its bottom
    const scene::entity below = fixture.tiles_->height_marker(sunk);
    REQUIRE(below != entt::null);
    CHECK_THAT(fixture.scene_->local(below).position.z(), WithinAbs(-0.5, 1e-6));
    CHECK_THAT(fixture.scene_->local(below).scale.z(), WithinAbs(0.25, 1e-6));
    CHECK(fixture.tiles_->height_marker(standing) == entt::null); // within 10 cm

    fixture.state.world_tiles.debug_colouring = false;
    fixture.update();
    CHECK(fixture.tiles_->height_marker(floating) == entt::null);
    CHECK_FALSE(fixture.scene_->alive(above));
}
