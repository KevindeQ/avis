// The scene representation's trails and staleness (docs/tasks/12-visualizer.md §12.11): trails drawn in blocks of 128
// samples that share their boundary sample, where a tick rewrites only the newest and the oldest block; a
// discontinuity breaking the line; turning a trail off; and stale entities drawn with dimmed material variants, one
// per material.

#include "helpers/recorded_assertions.h"
#include "representation/presentation_state.h"
#include "representation/representation_system.h"
#include "representation/stale_representation.h"
#include "representation/trail_representation.h"

#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/rendering.h"
#include "avis/scene/components/viewing.h"
#include "avis/scene/scene.h"
#include "avis/simulation/time.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using avis::result;
namespace representation = avis::visualizer::representation;
namespace scene = avis::scene;
namespace tests = avis::tests;
using namespace avis::scene::components;
using namespace std::chrono_literals;
using avis::simulation::simulation_duration;
using Catch::Approx;

namespace
{
    constexpr scene::object_id driver_id(const std::uint64_t index) noexcept
    {
        return (std::uint64_t{ 1 } << 56) | index;
    }

    constexpr simulation_duration tick_interval = 100ms;

    // A scene and a representation_system, ticked as the simulation loop does: transforms, trails, the
    // representation, transforms, end of tick
    struct trail_fixture
    {
        trail_fixture()
        {
            result<std::unique_ptr<representation::representation_system>> created =
                representation::representation_system::create(assets);
            REQUIRE(created);
            system = std::move(*created);
            state.grid = false;
            state.axes_gizmo = false;

            const result<scene::entity> group = world.create_entity(
                { .name = representation::helpers_group_name, .category = scene::entity_category::helper });
            REQUIRE(group);
            helpers = *group;
        }

        // Moves made before it are this tick's (step 1); it ends the tick, unlike the loop, which defers that
        void tick()
        {
            time += tick_interval;
            world.update_world_transforms();
            world.update_trails(time);
            system->update(world, state, time);
            world.update_world_transforms();
            world.end_tick();
        }

        // A presentation republish: no samples, same time
        void republish()
        {
            world.update_world_transforms();
            system->update(world, state, time);
            world.update_world_transforms();
        }

        scene::entity add(const std::uint64_t index, const scene::entity_category category)
        {
            const result<scene::entity> created = world.create_entity(
                { .id = driver_id(index), .name = "entity " + std::to_string(index), .category = category });
            REQUIRE(created);
            world.registry().emplace<driver_entity>(*created, driver_entity{ .category = category });
            return *created;
        }

        void move(const scene::entity target, const Eigen::Vector3f& position, const bool jump = false)
        {
            scene::transform local;
            local.position = position;
            world.set_local(target, local, jump);
        }

        scene::versioned_mesh block(const scene::entity owner, const std::size_t index) const
        {
            const representation::dynamic_mesh* found = system->trails().block_mesh(owner, index);
            REQUIRE(found != nullptr);
            REQUIRE(found->exists(world));
            return assets.current(world.registry().get<mesh>(found->helper).asset);
        }

        const scene::material_description& material_of(const scene::entity part, const std::size_t index = 0) const
        {
            const scene::versioned_material current =
                assets.current(world.registry().get<material>(part).materials.at(index));
            REQUIRE(current.data);
            return *current.data;
        }

        // The parent of every entity added since the last call, by id
        std::unordered_map<scene::object_id, scene::object_id> take_parents()
        {
            std::unordered_map<scene::object_id, scene::object_id> parents;
            for (const scene::tree_change& change : world.take_tree_changes())
            {
                if (change.kind == scene::tree_change_kind::added)
                {
                    parents[change.id] = change.parent;
                }
            }
            return parents;
        }

        scene::object_id id_of(const scene::entity target) const
        {
            return world.registry().get<identity>(target).id;
        }

        scene::asset_cache assets;
        scene::scene world{ assets };
        std::unique_ptr<representation::representation_system> system;
        representation::presentation_state state = representation::presentation_state::from_settings({});
        scene::entity helpers = entt::null;
        simulation_duration time{ 0 };
    };

    // The segments of a block, as pairs of positions
    std::vector<std::pair<Eigen::Vector3f, Eigen::Vector3f>> segments(const scene::versioned_mesh& mesh)
    {
        REQUIRE(mesh.data);
        REQUIRE(mesh.data->topology == scene::mesh_topology::lines);
        std::vector<std::pair<Eigen::Vector3f, Eigen::Vector3f>> found;
        const std::vector<std::uint32_t>& indices = mesh.data->indices;
        REQUIRE(indices.size() % 2 == 0);
        for (std::size_t index = 0; index < indices.size(); index += 2)
        {
            found.emplace_back(mesh.data->positions.at(indices[index]), mesh.data->positions.at(indices[index + 1]));
        }
        return found;
    }

    display_shape box_shape()
    {
        display_shape shape;
        shape.shape = shape_kind::box;
        shape.extent = { 4.0f, 2.0f, 1.5f };
        shape.shape_color = scene::color::from_srgb8({ 200, 60, 60, 255 });
        shape.opacity = 0.8f;
        return shape;
    }
} // namespace

TEST_CASE(
    "representation: a trail is drawn in blocks, and a tick rewrites only the newest and the oldest",
    "[visualizer][unit]")
{
    tests::recorded_assertions assertions;
    trail_fixture fixture;
    // 300 samples kept: one per tick, 1 m apart, 29.95 s at 10 Hz
    fixture.state.representation.trails[static_cast<std::size_t>(scene::entity_category::vehicle)] = {
        .duration_seconds = 29.95f, .minimum_spacing = 0.25f
    };
    const scene::entity car = fixture.add(1, scene::entity_category::vehicle);

    fixture.tick(); // adds the trail, which samples from the next tick
    REQUIRE(fixture.world.registry().all_of<trail>(car));
    const scene::entity helper = fixture.system->trails().helper(car);
    REQUIRE(helper != entt::null);
    CHECK(fixture.world.registry().get<identity>(helper).name == "entity 1 trail");
    CHECK(fixture.world.registry().get<represents>(helper).owner == car);
    std::unordered_map<scene::object_id, scene::object_id> parents = fixture.take_parents();
    CHECK(parents.at(fixture.id_of(helper)) == fixture.id_of(fixture.helpers)); // at the world root, under `helpers`
    CHECK(fixture.system->trails().block_count(car) == 0);

    for (int step = 0; step < 300; ++step)
    {
        fixture.move(car, { static_cast<float>(step), 0.0f, 0.0f });
        fixture.tick();
    }
    REQUIRE(fixture.world.registry().get<trail>(car).samples.size() == 300);

    // 300 samples make three blocks: [0, 127], [127, 254], [254, 299]
    REQUIRE(fixture.system->trails().block_count(car) == 3);
    parents = fixture.take_parents();
    std::vector<std::uint64_t> versions;
    for (std::size_t index = 0; index < 3; ++index)
    {
        const scene::versioned_mesh block = fixture.block(car, index);
        versions.push_back(block.version);
        const representation::dynamic_mesh& owner = *fixture.system->trails().block_mesh(car, index);
        CHECK(fixture.world.registry().get<represents>(owner.helper).owner == car);
        CHECK(parents.at(fixture.id_of(owner.helper)) == fixture.id_of(helper));
        CHECK(fixture.world.registry().get<render_options>(owner.helper).layer == scene::draw_layer::overlay);
    }
    CHECK(fixture.block(car, 0).data->positions.size() == 128);
    CHECK(fixture.block(car, 1).data->positions.size() == 128);
    CHECK(fixture.block(car, 2).data->positions.size() == 46);

    // In world space: the trail doesn't move with the car
    CHECK(fixture.block(car, 0).data->positions.front().x() == Approx(0.0f));
    CHECK(fixture.block(car, 2).data->positions.back().x() == Approx(299.0f));

    // A tick appends one sample and expires one: the oldest and the newest block change, the middle one doesn't
    for (int step = 300; step < 310; ++step)
    {
        fixture.move(car, { static_cast<float>(step), 0.0f, 0.0f });
        fixture.tick();
        REQUIRE(fixture.world.registry().get<trail>(car).samples.size() == 300);
        REQUIRE(fixture.system->trails().block_count(car) == 3);
        CHECK(fixture.block(car, 0).version > versions[0]);
        CHECK(fixture.block(car, 1).version == versions[1]);
        CHECK(fixture.block(car, 2).version > versions[2]);
        versions = { fixture.block(car, 0).version, fixture.block(car, 1).version, fixture.block(car, 2).version };
    }

    // A republish samples nothing and rebuilds nothing
    fixture.republish();
    CHECK(fixture.block(car, 0).version == versions[0]);
    CHECK(fixture.block(car, 2).version == versions[2]);

    // The budget counts the blocks
    std::uint64_t bytes = 0;
    for (std::size_t index = 0; index < 3; ++index)
    {
        bytes += fixture.block(car, index).data->byte_size();
    }
    CHECK(fixture.system->reduction().used_bytes == bytes);

    // The oldest block empties and goes: ten ticks expired ten of its samples; after 117 more only its shared last
    // sample is left
    for (int step = 310; step < 427; ++step)
    {
        fixture.move(car, { static_cast<float>(step), 0.0f, 0.0f });
        fixture.tick();
    }
    CHECK(fixture.system->trails().block_count(car) == 3); // [127, 254], [254, 381], [381, 426]
    CHECK(fixture.block(car, 0).data->positions.size() == 128);
    CHECK(fixture.block(car, 0).data->positions.front().x() == Approx(127.0f));
}

TEST_CASE("representation: consecutive trail blocks share their boundary sample", "[visualizer][unit]")
{
    tests::recorded_assertions assertions;
    trail_fixture fixture;
    const scene::entity car = fixture.add(1, scene::entity_category::vehicle); // 30 s by default
    fixture.tick();
    for (int step = 0; step < 280; ++step)
    {
        // A curve, so every sample is distinct
        fixture.move(car, { static_cast<float>(step), 0.01f * static_cast<float>(step * step), 0.0f });
        fixture.tick();
    }
    const std::deque<trail_sample>& samples = fixture.world.registry().get<trail>(car).samples;
    REQUIRE(samples.size() == 280);
    REQUIRE(fixture.system->trails().block_count(car) == 3);

    for (std::size_t index = 0; index + 1 < 3; ++index)
    {
        const scene::versioned_mesh block = fixture.block(car, index);
        const scene::versioned_mesh next = fixture.block(car, index + 1);
        CHECK(block.data->positions.back() == next.data->positions.front());
    }

    // Together the blocks draw every pair of consecutive samples, once
    std::set<std::pair<float, float>> drawn;
    std::size_t count = 0;
    for (std::size_t index = 0; index < 3; ++index)
    {
        for (const auto& [from, to] : segments(fixture.block(car, index)))
        {
            CHECK((to - from).norm() > 0.0f);
            drawn.emplace(from.x(), to.x());
            ++count;
        }
    }
    CHECK(count == samples.size() - 1);
    for (std::size_t index = 0; index + 1 < samples.size(); ++index)
    {
        CHECK(drawn.contains({ samples[index].position.x(), samples[index + 1].position.x() }));
    }
}

TEST_CASE("representation: a discontinuity splits the trail", "[visualizer][unit]")
{
    tests::recorded_assertions assertions;
    trail_fixture fixture;
    const scene::entity car = fixture.add(1, scene::entity_category::vehicle);
    fixture.tick();
    for (int step = 0; step < 20; ++step)
    {
        // A jump of 100 m at step 10, flagged as a discontinuity
        const float x = static_cast<float>(step) + (step >= 10 ? 100.0f : 0.0f);
        fixture.move(car, { x, 0.0f, 0.0f }, step == 10);
        fixture.tick();
    }
    const std::deque<trail_sample>& samples = fixture.world.registry().get<trail>(car).samples;
    REQUIRE(samples.size() == 20);
    CHECK(samples[10].starts_segment);

    REQUIRE(fixture.system->trails().block_count(car) == 1);
    const auto drawn = segments(fixture.block(car, 0));
    CHECK(drawn.size() == 18); // 19 pairs, less the one across the jump
    for (const auto& [from, to] : drawn)
    {
        CHECK((to - from).norm() == Approx(1.0f));
    }

    // build_trail_block on its own: only the jump gives no line at all
    CHECK_FALSE(representation::build_trail_block(samples, 9, 10).has_value());
    CHECK(representation::build_trail_block(samples, 8, 10).has_value());
}

TEST_CASE("representation: turning a trail off destroys its helper and meshes", "[visualizer][unit]")
{
    tests::recorded_assertions assertions;
    trail_fixture fixture;
    const std::uint32_t meshes_before = fixture.assets.statistics().meshes;
    const scene::entity car = fixture.add(1, scene::entity_category::vehicle);
    const scene::entity box = fixture.add(2, scene::entity_category::object);
    fixture.tick();
    CHECK_FALSE(fixture.world.registry().all_of<trail>(box)); // objects have no trail by default

    // The scene tree's context menu turns one on for the box, with the default duration
    fixture.state.entity_trails[driver_id(2)] = true;
    for (int step = 0; step < 200; ++step)
    {
        fixture.move(car, { static_cast<float>(step), 0.0f, 0.0f });
        fixture.move(box, { 0.0f, static_cast<float>(step), 0.0f });
        fixture.tick();
    }
    REQUIRE(fixture.world.registry().all_of<trail>(box));
    CHECK(fixture.world.registry().get<trail>(box).settings.duration_seconds == Approx(10.0f));
    // The car: samples 0 to 199, in blocks [0, 127] and [127, 199]. The box: 10 s at 10 Hz keeps 101 of its 199
    // samples, 98 to 198, in blocks [98, 127] and [127, 198].
    CHECK(fixture.world.registry().get<trail>(box).samples.size() == 101);
    CHECK(fixture.system->trails().block_count(car) == 2);
    CHECK(fixture.system->trails().block_count(box) == 2);
    CHECK(fixture.assets.statistics().meshes == meshes_before + 4);
    const scene::entity car_trail = fixture.system->trails().helper(car);
    const scene::entity block = fixture.system->trails().block_mesh(car, 0)->helper;

    // The View menu turns vehicle trails off
    fixture.state.trails[static_cast<std::size_t>(scene::entity_category::vehicle)] = false;
    fixture.republish();
    CHECK_FALSE(fixture.world.registry().all_of<trail>(car));
    CHECK_FALSE(fixture.world.alive(car_trail));
    CHECK_FALSE(fixture.world.alive(block));
    CHECK(fixture.system->trails().helper(car) == entt::null);
    CHECK(fixture.assets.statistics().meshes == meshes_before + 2);

    // On again: a new trail starts empty
    fixture.state.trails[static_cast<std::size_t>(scene::entity_category::vehicle)] = true;
    fixture.tick();
    CHECK(fixture.world.registry().get<trail>(car).samples.empty());
    fixture.tick();
    CHECK(fixture.world.registry().get<trail>(car).samples.size() == 1);

    // Destroying the entity destroys its trail, which lives elsewhere in the tree
    const scene::entity box_trail = fixture.system->trails().helper(box);
    static_cast<void>(fixture.world.destroy_entity(box));
    fixture.tick();
    CHECK_FALSE(fixture.world.alive(box_trail));
    CHECK(fixture.system->trails().size() == 1);
    CHECK(fixture.assets.statistics().meshes == meshes_before);
}

TEST_CASE("representation: a stale entity is dimmed and comes back on its next update", "[visualizer][unit]")
{
    tests::recorded_assertions assertions;
    trail_fixture fixture;
    fixture.state.stale = true; // after 2 s, objects only
    fixture.state.trails.fill(false);

    std::vector<scene::entity> boxes;
    for (std::uint64_t index = 1; index <= 10; ++index)
    {
        const scene::entity box = fixture.add(index, scene::entity_category::object);
        fixture.world.registry().emplace<display_shape>(box, box_shape());
        fixture.world.registry().emplace<update_stamp>(box, update_stamp{ .created = { .step = 0, .time = 0s } });
        boxes.push_back(box);
    }
    // A vehicle isn't in the stale categories
    const scene::entity car = fixture.add(20, scene::entity_category::vehicle);
    fixture.world.registry().emplace<display_shape>(car, box_shape());
    fixture.world.registry().emplace<update_stamp>(car, update_stamp{});

    fixture.tick();
    const scene::entity faces = fixture.system->parts(boxes[0])[0];
    const scene::entity edges = fixture.system->parts(boxes[0])[1];
    const scene::material_handle face_material = fixture.world.registry().get<material>(faces).materials.at(0);
    const scene::material_handle edge_material = fixture.world.registry().get<material>(edges).materials.at(0);
    const float face_alpha = fixture.material_of(faces).base_color_factor.alpha;
    CHECK(fixture.system->take_stale_changes().empty());

    // 2 s exactly isn't older than 2 s
    while (fixture.time < 2s)
    {
        fixture.tick();
    }
    CHECK(fixture.system->stale().stale_count() == 0);

    fixture.tick(); // 2.1 s
    CHECK(fixture.system->stale().stale_count() == 10);
    std::vector<representation::stale_change> changes = fixture.system->take_stale_changes();
    CHECK(changes.size() == 10);
    for (const representation::stale_change& change : changes)
    {
        CHECK(change.stale);
    }

    // Faces and edges switch to their variants: opacity × 0.4, blended, desaturated
    const scene::material_description& dimmed = fixture.material_of(faces);
    CHECK(dimmed.base_color_factor.alpha == Approx(face_alpha * representation::dimmed_opacity));
    CHECK(dimmed.alpha == scene::alpha_mode::blend);
    const scene::color& base = fixture.assets.current(face_material).data->base_color_factor;
    CHECK(dimmed.base_color_factor.red < base.red);
    CHECK(dimmed.base_color_factor.green > base.green);
    CHECK(fixture.material_of(edges).base_color_factor.alpha == Approx(representation::dimmed_opacity));

    // One variant per material, not per entity: the ten boxes share a face and an edge material
    CHECK(fixture.system->stale().variants() == 2);
    for (const scene::entity box : boxes)
    {
        CHECK(
            fixture.world.registry().get<material>(fixture.system->parts(box)[0]).materials ==
            fixture.world.registry().get<material>(faces).materials);
    }

    // The vehicle stays as it was
    const scene::entity car_faces = fixture.system->parts(car)[0];
    CHECK(fixture.world.registry().get<material>(car_faces).materials.at(0) == face_material);

    // A republish keeps them dimmed
    fixture.republish();
    CHECK(fixture.world.registry().get<material>(faces).materials.at(0) != face_material);
    CHECK(fixture.system->take_stale_changes().empty());

    // The Driver updates the first box: it's fresh on the next update, with its own materials
    fixture.world.registry().patch<update_stamp>(
        boxes[0], [&](update_stamp& stamp) { stamp.pose = update_time{ .step = 22, .time = fixture.time }; });
    fixture.tick();
    CHECK(fixture.world.registry().get<material>(faces).materials.at(0) == face_material);
    CHECK(fixture.world.registry().get<material>(edges).materials.at(0) == edge_material);
    CHECK(fixture.system->stale().stale_count() == 9);
    changes = fixture.system->take_stale_changes();
    REQUIRE(changes.size() == 1);
    CHECK(changes[0] == representation::stale_change{ .id = driver_id(1), .stale = false });

    // Staleness off: everything goes back, and the variants stay cached for next time
    fixture.state.stale = false;
    fixture.republish();
    for (const scene::entity box : boxes)
    {
        CHECK(fixture.world.registry().get<material>(fixture.system->parts(box)[0]).materials.at(0) == face_material);
    }
    CHECK(fixture.system->take_stale_changes().size() == 9);
    CHECK(fixture.system->stale().variants() == 2);
}

TEST_CASE("representation: dimming keeps a material's settings and desaturates its colour", "[visualizer][unit]")
{
    scene::material_description base;
    base.base_color_factor = { 1.0f, 0.0f, 0.0f, 0.5f };
    base.roughness_factor = 0.3f;
    base.double_sided = true;
    base.debug_name = "box faces";
    const scene::material_description dimmed = representation::dim(base);
    CHECK(dimmed.base_color_factor.alpha == Approx(0.2f));
    CHECK(dimmed.roughness_factor == base.roughness_factor);
    CHECK(dimmed.double_sided);
    CHECK(dimmed.alpha == scene::alpha_mode::blend);
    CHECK(dimmed.debug_name == "box faces (stale)");

    // 30% of the distance from the luminance is kept
    const float grey = 0.2126f;
    CHECK(dimmed.base_color_factor.red == Approx(grey + (1.0f - grey) * representation::dimmed_saturation));
    CHECK(dimmed.base_color_factor.green == Approx(grey * (1.0f - representation::dimmed_saturation)));
}
