// The World's CPU BVH (docs/tasks/19-world.md §19.5, docs/design/05-world.md §5.3, D-220): a mesh BVH and the two-level
// BVH return what a brute-force loop over every triangle returns for 10,000 random rays, equal-distance hits follow
// the tie-break (triangle index, tile id, entity id, tiles before entities), the filters work, the face flags follow
// the class table, and overlap finds the faces within its tolerance.

#include "world/geometry/bvh.h"
#include "world/geometry/ray_caster.h"
#include "world/geometry/two_level_bvh.h"

#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"

#include <Eigen/Geometry>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <optional>
#include <random>
#include <vector>

using namespace avis;
using namespace avis::world::geometry;

namespace
{
    struct mesh
    {
        std::vector<Eigen::Vector3f> positions;
        std::vector<std::uint32_t> indices;
        std::vector<std::uint8_t> flags;
        std::vector<world_asset::class_id> classes;

        void triangle(
            const Eigen::Vector3f& a,
            const Eigen::Vector3f& b,
            const Eigen::Vector3f& c,
            const std::uint8_t face_flags = face_obstacle,
            const world_asset::class_id class_id = 0)
        {
            const auto first = static_cast<std::uint32_t>(positions.size());
            positions.insert(positions.end(), { a, b, c });
            indices.insert(indices.end(), { first, first + 1, first + 2 });
            flags.push_back(face_flags);
            classes.push_back(class_id);
        }

        // Two triangles over the rectangle a, b, c, d (counter-clockwise seen from the side the normal points to)
        void quad(
            const Eigen::Vector3f& a,
            const Eigen::Vector3f& b,
            const Eigen::Vector3f& c,
            const Eigen::Vector3f& d,
            const std::uint8_t face_flags = face_obstacle,
            const world_asset::class_id class_id = 0)
        {
            triangle(a, b, c, face_flags, class_id);
            triangle(a, c, d, face_flags, class_id);
        }

        std::shared_ptr<const mesh_bvh> bvh() const
        {
            return std::make_shared<const mesh_bvh>(mesh_bvh::build(positions, indices, flags, classes));
        }
    };

    // An axis-aligned box of 12 triangles, wound outwards
    mesh box(const Eigen::Vector3f& minimum, const Eigen::Vector3f& maximum)
    {
        const auto corner = [&](const int x, const int y, const int z)
        {
            return Eigen::Vector3f{ x != 0 ? maximum.x() : minimum.x(),
                                    y != 0 ? maximum.y() : minimum.y(),
                                    z != 0 ? maximum.z() : minimum.z() };
        };
        mesh out;
        out.quad(corner(0, 0, 0), corner(0, 1, 0), corner(1, 1, 0), corner(1, 0, 0)); // bottom
        out.quad(corner(0, 0, 1), corner(1, 0, 1), corner(1, 1, 1), corner(0, 1, 1)); // top
        out.quad(corner(0, 0, 0), corner(1, 0, 0), corner(1, 0, 1), corner(0, 0, 1)); // south
        out.quad(corner(0, 1, 0), corner(0, 1, 1), corner(1, 1, 1), corner(1, 1, 0)); // north
        out.quad(corner(0, 0, 0), corner(0, 0, 1), corner(0, 1, 1), corner(0, 1, 0)); // west
        out.quad(corner(1, 0, 0), corner(1, 1, 0), corner(1, 1, 1), corner(1, 0, 1)); // east
        return out;
    }

    // Random triangles in a 100 m cube, plus a 10 × 10 grid of 1 m quads at z = 0 (shared edges and vertices)
    mesh random_mesh(std::mt19937& random)
    {
        std::uniform_real_distribution<float> position{ -50.0f, 50.0f };
        std::uniform_real_distribution<float> offset{ -3.0f, 3.0f };
        std::uniform_int_distribution<int> kind{ 0, 2 };
        mesh out;
        for (int index = 0; index < 600; ++index)
        {
            const Eigen::Vector3f a{ position(random), position(random), position(random) };
            const Eigen::Vector3f b = a + Eigen::Vector3f{ offset(random), offset(random), offset(random) };
            const Eigen::Vector3f c = a + Eigen::Vector3f{ offset(random), offset(random), offset(random) };
            const std::array<std::uint8_t, 3> flags{ face_ground, face_ground | face_drivable, face_obstacle };
            out.triangle(a, b, c, flags[static_cast<std::size_t>(kind(random))]);
        }
        for (int x = -5; x < 5; ++x)
        {
            for (int y = -5; y < 5; ++y)
            {
                const auto fx = static_cast<float>(x);
                const auto fy = static_cast<float>(y);
                out.quad(
                    { fx, fy, 0.0f },
                    { fx + 1, fy, 0.0f },
                    { fx + 1, fy + 1, 0.0f },
                    { fx, fy + 1, 0.0f },
                    face_ground);
            }
        }
        return out;
    }

    std::optional<mesh_hit> brute_force(const mesh& input, const ray& ray, const std::uint8_t face_mask)
    {
        std::optional<mesh_hit> best;
        for (std::uint32_t face = 0; face < input.indices.size() / 3; ++face)
        {
            if (face_mask != 0 && (input.flags[face] & face_mask) == 0)
            {
                continue;
            }
            const auto corner = [&](const int at)
            { return input.positions[input.indices[3 * face + at]].cast<double>(); };
            const std::optional<triangle_intersection> hit = intersect_triangle(ray, corner(0), corner(1), corner(2));
            if (!hit || hit->distance < ray.t_min || hit->distance > ray.t_max)
            {
                continue;
            }
            const mesh_hit candidate{ face, hit->distance, hit->u, hit->v };
            if (!best || nearer(candidate, *best))
            {
                best = candidate;
            }
        }
        return best;
    }

    std::vector<ray> random_rays(std::mt19937& random, const std::size_t count)
    {
        std::uniform_real_distribution<double> position{ -60.0, 60.0 };
        std::normal_distribution<double> direction{ 0.0, 1.0 };
        std::uniform_real_distribution<double> reach{ 10.0, 200.0 };
        std::uniform_int_distribution<int> grid{ -5, 5 };
        std::vector<ray> rays;
        for (std::size_t index = 0; index < count; ++index)
        {
            ray next;
            if (index % 10 == 0)
            {
                // Straight down onto a grid vertex or edge: two or more triangles meet there
                next.origin = { static_cast<double>(grid(random)),
                                static_cast<double>(grid(random)) + (index % 20 == 0 ? 0.5 : 0.0),
                                10.0 };
                next.direction = -Eigen::Vector3d::UnitZ();
            }
            else
            {
                next.origin = { position(random), position(random), position(random) };
                Eigen::Vector3d heading{ direction(random), direction(random), direction(random) };
                next.direction = heading.normalized();
            }
            next.t_max = reach(random);
            rays.push_back(next);
        }
        return rays;
    }

    void check_same(const std::optional<mesh_hit>& actual, const std::optional<mesh_hit>& expected)
    {
        REQUIRE(actual.has_value() == expected.has_value());
        if (actual)
        {
            CHECK(actual->triangle == expected->triangle);
            CHECK(actual->distance == expected->distance);
            CHECK(actual->u == expected->u);
            CHECK(actual->v == expected->v);
        }
    }

    geo::cell_id tile_id(const std::uint32_t x)
    {
        return *geo::cell_id::from_xyz(20, 548766 + x, 360062);
    }

    geo::rigid_transform rigid(const Eigen::Vector3d& translation, const double yaw = 0.0)
    {
        geo::rigid_transform transform;
        transform.translation = translation;
        transform.rotation = Eigen::Quaterniond{ Eigen::AngleAxisd{ yaw, Eigen::Vector3d::UnitZ() } };
        return transform;
    }
} // namespace

TEST_CASE("Mesh BVH hits equal a brute-force loop over 10,000 random rays", "[world][unit]")
{
    std::mt19937 random{ 1905 };
    const mesh input = random_mesh(random);
    const std::shared_ptr<const mesh_bvh> bvh = input.bvh();
    REQUIRE(bvh->triangle_count() == input.indices.size() / 3);

    std::size_t hits = 0;
    std::size_t grid_ties = 0;
    std::size_t count = 0;
    for (const ray& ray : random_rays(random, 10'000))
    {
        // Every other ray sees ground faces only
        const std::uint8_t mask = count++ % 3 == 1 ? std::uint8_t{ face_ground } : std::uint8_t{ 0 };
        const std::optional<mesh_hit> expected = brute_force(input, ray, mask);
        check_same(bvh->intersect(ray, mask), expected);
        hits += expected ? 1 : 0;
        grid_ties += expected && ray.direction.z() == -1.0 && expected->distance == 10.0 ? 1 : 0;
    }
    CHECK(hits > 1'000); // the rays really hit
    CHECK(grid_ties > 500); // and many land on shared grid edges and vertices
}

TEST_CASE("Equal-distance hits follow the tie-break", "[world][unit]")
{
    const ray down{ .origin = { 0.25, 0.25, 5.0 }, .direction = -Eigen::Vector3d::UnitZ() };

    SECTION("The lowest triangle index in a mesh")
    {
        mesh input;
        input.triangle({ 5, 5, 3 }, { 6, 5, 3 }, { 5, 6, 3 }); // elsewhere
        input.triangle({ -1, -1, 0 }, { 2, -1, 0 }, { -1, 2, 0 }); // 1
        input.triangle({ 5, 5, 3 }, { 6, 5, 3 }, { 5, 6, 3 });
        input.triangle({ -1, -1, 0 }, { 2, -1, 0 }, { -1, 2, 0 }); // 3, the same as 1
        const std::optional<mesh_hit> hit = input.bvh()->intersect(down);
        REQUIRE(hit.has_value());
        CHECK(hit->triangle == 1);
        CHECK(hit->distance == 5.0);

        // A ray along the diagonal both halves of a quad share
        mesh quad;
        quad.quad({ 0, 0, 0 }, { 1, 0, 0 }, { 1, 1, 0 }, { 0, 1, 0 });
        const std::optional<mesh_hit> diagonal =
            quad.bvh()->intersect({ .origin = { 0.5, 0.5, 2.0 }, .direction = -Eigen::Vector3d::UnitZ() });
        REQUIRE(diagonal.has_value());
        CHECK(diagonal->triangle == 0);
    }

    mesh plate;
    plate.quad({ -1, -1, 0 }, { 1, -1, 0 }, { 1, 1, 0 }, { -1, 1, 0 }, face_ground, 1);
    const std::shared_ptr<const mesh_bvh> shared = plate.bvh();
    // An entity's mesh has no face flags: its faces are obstacles
    const auto entity_plate = std::make_shared<const mesh_bvh>(mesh_bvh::build(plate.positions, plate.indices));

    SECTION("The lowest tile id, whatever the instances' order")
    {
        const two_level_bvh scene = two_level_bvh::build(
            {
                { .kind = instance_kind::tile, .tile = tile_id(3), .mesh = shared },
                { .kind = instance_kind::tile, .tile = tile_id(1), .mesh = shared },
                { .kind = instance_kind::tile, .tile = tile_id(2), .mesh = shared },
            });
        const bvh_ray_caster caster{ std::make_shared<two_level_bvh>(scene) };
        const std::vector<std::optional<ray_hit>> hits = caster.cast(std::span{ &down, 1 }, {});
        REQUIRE(hits[0].has_value());
        CHECK(hits[0]->kind == instance_kind::tile);
        CHECK(hits[0]->tile == tile_id(1));
        CHECK(hits[0]->distance == 5.0);
        CHECK(hits[0]->point.isApprox(Eigen::Vector3d{ 0.25, 0.25, 0.0 }));
        CHECK(hits[0]->normal == Eigen::Vector3f::UnitZ());
        CHECK(hits[0]->flags == face_ground);
        CHECK(hits[0]->class_id == 1);
    }

    SECTION("The lowest entity id, and tiles before entities")
    {
        std::vector<bvh_instance> instances{
            { .kind = instance_kind::entity, .entity = 9, .visibility_group = 1, .mesh = entity_plate },
            { .kind = instance_kind::entity, .entity = 4, .visibility_group = 2, .mesh = entity_plate },
        };
        auto entities = std::make_shared<two_level_bvh>(two_level_bvh::build(instances));
        const bvh_ray_caster caster{ entities };
        CHECK(caster.cast(std::span{ &down, 1 }, {})[0]->entity == 4);
        CHECK(caster.cast(std::span{ &down, 1 }, { .exclude_entity = 4 })[0]->entity == 9);
        CHECK(
            caster.cast(std::span{ &down, 1 }, { .sees = [](const std::uint32_t group) { return group == 1; } })[0]
                ->entity == 9);
        CHECK_FALSE(caster.cast(std::span{ &down, 1 }, { .entities = false })[0].has_value());
        CHECK_FALSE(
            caster.cast(std::span{ &down, 1 }, { .face_mask = face_ground })[0].has_value()); // entities are obstacles

        instances.push_back({ .kind = instance_kind::tile, .tile = tile_id(0), .mesh = shared });
        const bvh_ray_caster mixed{ std::make_shared<two_level_bvh>(two_level_bvh::build(instances)) };
        CHECK(mixed.cast(std::span{ &down, 1 }, {})[0]->kind == instance_kind::tile);
        CHECK(mixed.cast(std::span{ &down, 1 }, { .tiles = false })[0]->entity == 4);
    }
}

TEST_CASE("Two-level BVH hits equal a brute-force loop over its instances", "[world][unit]")
{
    std::mt19937 random{ 2205 };
    std::uniform_real_distribution<double> place{ -40.0, 40.0 };
    std::uniform_real_distribution<double> angle{ 0.0, 2.0 * std::numbers::pi };

    std::vector<mesh> meshes;
    std::vector<bvh_instance> instances;
    for (std::uint32_t index = 0; index < 8; ++index)
    {
        mesh next;
        std::uniform_real_distribution<float> position{ -8.0f, 8.0f };
        for (int face = 0; face < 60; ++face)
        {
            const Eigen::Vector3f a{ position(random), position(random), position(random) };
            next.triangle(
                a,
                a + Eigen::Vector3f{ 1.5f, 0.2f, 0.4f },
                a + Eigen::Vector3f{ -0.3f, 1.2f, 0.8f },
                face % 2 == 0 ? face_ground : face_obstacle);
        }
        const bool is_tile = index < 4;
        instances.push_back(
            {
                .kind = is_tile ? instance_kind::tile : instance_kind::entity,
                .tile = is_tile ? tile_id(11 - index) : geo::cell_id{},
                .entity = is_tile ? no_entity : entity_id{ 100 - index },
                .visibility_group = index % 3,
                .mesh = next.bvh(),
                .to_run = is_tile ? geo::rigid_transform{} :
                                    rigid({ place(random), place(random), place(random) / 4.0 }, angle(random)),
            });
        meshes.push_back(std::move(next));
    }
    const two_level_bvh scene = two_level_bvh::build(instances);
    REQUIRE(scene.instances().size() == 8);

    const ray_filter filters[] = {
        {},
        { .face_mask = face_ground },
        { .exclude_entity = 95, .sees = [](const std::uint32_t group) { return group != 1; } },
    };
    std::size_t hits = 0;
    std::size_t count = 0;
    for (const ray& ray : random_rays(random, 10'000))
    {
        {
            const ray_filter& filter = filters[count++ % 3];
            // Brute force: every accepted instance's every triangle, in the instances' tie-break order
            std::optional<instance_hit> expected;
            for (std::uint32_t index = 0; index < scene.instances().size(); ++index)
            {
                const bvh_instance& instance = scene.instances()[index];
                if (!filter.accepts(instance))
                {
                    continue;
                }
                const geo::rigid_transform to_mesh = instance.to_run.inverse();
                avis::world::geometry::ray local = ray;
                local.origin = to_mesh.apply(ray.origin);
                local.direction = to_mesh.apply_direction(ray.direction);
                const mesh& source = meshes
                    [std::ranges::find_if(
                         instances, [&](const bvh_instance& original) { return original.mesh == instance.mesh; }) -
                     instances.begin()];
                const std::optional<mesh_hit> hit = brute_force(source, local, filter.face_mask);
                if (hit && (!expected || hit->distance < expected->hit.distance))
                {
                    expected = instance_hit{ index, *hit };
                }
            }
            const std::optional<instance_hit> actual = scene.intersect(ray, filter);
            REQUIRE(actual.has_value() == expected.has_value());
            if (actual)
            {
                CHECK(actual->instance == expected->instance);
                CHECK(actual->hit.triangle == expected->hit.triangle);
                CHECK(std::abs(actual->hit.distance - expected->hit.distance) == 0.0);
                ++hits;
            }
        }
    }
    CHECK(hits > 300);
}

TEST_CASE("Face flags follow the class table and the slope", "[world][unit]")
{
    const Eigen::Vector3d up = Eigen::Vector3d::UnitZ();
    const Eigen::Vector3d side = Eigen::Vector3d::UnitX();
    const Eigen::Vector3d steep = Eigen::Vector3d{ std::sin(0.6), 0.0, std::cos(0.6) }; // about 34°
    const world_asset::class_table& table = world_asset::avis_class_table();
    const world_asset::class_id road = table.find("road")->id;
    const world_asset::class_id kerb = table.find("kerb")->id;
    const world_asset::class_id wall = table.find("wall")->id;
    const world_asset::class_id unknown = table.find("unknown")->id;

    CHECK(face_flags_of(road, up) == (face_ground | face_drivable));
    CHECK(face_flags_of(kerb, up) == face_ground); // a kerb's top: ground, not drivable
    CHECK(face_flags_of(kerb, side) == face_obstacle); // its side
    CHECK(face_flags_of(road, steep) == face_obstacle);
    CHECK(face_flags_of(road, -up) == face_obstacle);
    CHECK(face_flags_of(wall, up) == face_obstacle);
    CHECK(face_flags_of(unknown, up) == face_ground);
    CHECK(face_flags_of(unknown, side) == face_obstacle);
}

TEST_CASE("overlap finds the faces within its tolerance", "[world][unit]")
{
    // A tile with a road at z = 0 and a wall at x = 0 facing west
    mesh world;
    world.quad({ -10, -5, 0 }, { 0, -5, 0 }, { 0, 5, 0 }, { -10, 5, 0 }, face_ground | face_drivable, 1);
    world.quad({ 0, -5, 0 }, { 0, -5, 3 }, { 0, 5, 3 }, { 0, 5, 0 }, face_obstacle, 11);
    mesh other_car = box({ -4, 2, 0.2f }, { -3, 3, 1.2f });
    auto scene = std::make_shared<two_level_bvh>(two_level_bvh::build(
        {
            { .kind = instance_kind::tile, .tile = tile_id(0), .mesh = world.bvh() },
            { .kind = instance_kind::entity, .entity = 7, .mesh = other_car.bvh() },
        }));
    const bvh_ray_caster caster{ scene };
    const mesh_bvh car = mesh_bvh::build(
        box({ -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f }).positions,
        box({ -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f }).indices);
    const ray_filter obstacles{ .face_mask = face_obstacle };

    SECTION("1.5 cm from the wall touches it, 3 cm doesn't")
    {
        const std::vector<contact> close_by = caster.overlap(car, rigid({ -0.515, 0.0, 1.0 }), obstacles, 0.02);
        REQUIRE(close_by.size() == 1);
        CHECK(close_by[0].kind == instance_kind::tile);
        CHECK(close_by[0].tile == tile_id(0));
        CHECK(close_by[0].class_id == 11);
        CHECK(close_by[0].flags == face_obstacle);
        CHECK_THAT(close_by[0].distance, Catch::Matchers::WithinAbs(0.015, 1e-6));
        CHECK_THAT(close_by[0].point.x(), Catch::Matchers::WithinAbs(-0.0075, 1e-6));
        CHECK(caster.overlap(car, rigid({ -0.53, 0.0, 1.0 }), obstacles, 0.02).empty());
    }

    SECTION("Into the wall is distance 0; the road counts without the obstacle filter")
    {
        const std::vector<contact> into = caster.overlap(car, rigid({ -0.4, 0.0, 0.51 }), {}, 0.02);
        REQUIRE(into.size() == 2);
        CHECK(into[0].class_id == 1);
        CHECK_THAT(into[0].distance, Catch::Matchers::WithinAbs(0.01, 1e-6));
        CHECK(into[1].class_id == 11);
        CHECK(into[1].distance == 0.0);
        CHECK(caster.overlap(car, rigid({ -0.4, 0.0, 0.51 }), obstacles, 0.02).size() == 1);
    }

    SECTION("Another entity, rotated, and the filters")
    {
        const std::vector<contact> touching = caster.overlap(car, rigid({ -3.5, 2.0, 0.7 }, 0.3), obstacles, 0.02);
        REQUIRE(touching.size() == 1);
        CHECK(touching[0].kind == instance_kind::entity);
        CHECK(touching[0].entity == 7);
        CHECK(touching[0].distance == 0.0);
        CHECK(
            caster
                .overlap(car, rigid({ -3.5, 2.0, 0.7 }, 0.3), { .face_mask = face_obstacle, .exclude_entity = 7 }, 0.02)
                .empty());
    }
}
