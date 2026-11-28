// The World's store (docs/tasks/19-world.md §19.4, docs/design/05-world.md §5.1, §5.2): on the synthetic test world,
// the active set for a pose equals a brute-force selection, a step whose active tile isn't resident waits for it and
// gets the same tiles as with everything preloaded, eviction keeps the budget without evicting an active tile, a
// restart of the same world keeps its tiles, and reads and prefetch load tiles outside the active set.

#include "helpers/runtime_fixture.h"
#include "world/tile_source.h"
#include "world/world_store.h"

#include "avis/geo/frames.h"
#include "avis/runtime.h"
#include "avis/world_asset/error.h"
#include "avis/world_asset/world_asset_pack.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;

namespace
{
    std::filesystem::path synthetic_directory()
    {
        return std::filesystem::path{ AVIS_TEST_WORLDS_DIRECTORY } / "synthetic";
    }

    world_asset::world_asset_pack open_synthetic()
    {
        result<world_asset::world_asset_pack> pack = world_asset::world_asset_pack::open(synthetic_directory());
        REQUIRE(pack.has_value());
        return std::move(*pack);
    }

    geo::run_frame frame_of(const geo::cell_id anchor)
    {
        result<geo::run_frame> frame = geo::make_run_frame(anchor);
        REQUIRE(frame.has_value());
        return *frame;
    }

    // The synthetic world's run frame: its one anchor cell
    geo::run_frame synthetic_frame()
    {
        return frame_of(*geo::cell_id::from_xyz(16, 34297, 22503));
    }

    // A full-detail tile's run-frame box in x and y, computed here on its own from the index entry's eight corners
    struct brute_box
    {
        geo::cell_id tile;
        Eigen::Vector2d min = Eigen::Vector2d::Constant(std::numeric_limits<double>::infinity());
        Eigen::Vector2d max = Eigen::Vector2d::Constant(-std::numeric_limits<double>::infinity());

        Eigen::Vector3d centre() const
        {
            const Eigen::Vector2d middle = (min + max) / 2.0;
            return { middle.x(), middle.y(), 0.0 };
        }
    };

    std::vector<brute_box> brute_boxes(const world_asset::world_asset_pack& pack, const geo::run_frame& frame)
    {
        std::vector<brute_box> boxes;
        for (const world_asset::tile_entry& entry : pack.index().tiles())
        {
            if (entry.lod != geo::leaf_level)
            {
                continue;
            }
            const geo::rigid_transform to_run = geo::anchor_to_run(entry.anchor, frame.anchor);
            brute_box box{ .tile = entry.tile };
            for (const float x : { entry.aabb_min.x(), entry.aabb_max.x() })
            {
                for (const float y : { entry.aabb_min.y(), entry.aabb_max.y() })
                {
                    for (const float z : { entry.aabb_min.z(), entry.aabb_max.z() })
                    {
                        const Eigen::Vector3d corner = to_run.apply(entry.origin + Eigen::Vector3d{ x, y, z });
                        box.min = box.min.cwiseMin(corner.head<2>());
                        box.max = box.max.cwiseMax(corner.head<2>());
                    }
                }
            }
            boxes.push_back(box);
        }
        std::ranges::sort(boxes, {}, &brute_box::tile);
        return boxes;
    }

    // Every tile whose box comes within radius of a centre, by distance to the box, tile by tile
    std::vector<geo::cell_id> brute_select(
        const std::vector<brute_box>& boxes, const std::vector<active_centre>& centres, const double radius_m)
    {
        std::vector<geo::cell_id> tiles;
        for (const brute_box& box : boxes)
        {
            for (const active_centre& centre : centres)
            {
                const double dx =
                    std::max({ box.min.x() - centre.position.x(), 0.0, centre.position.x() - box.max.x() });
                const double dy =
                    std::max({ box.min.y() - centre.position.y(), 0.0, centre.position.y() - box.max.y() });
                if (dx * dx + dy * dy <= radius_m * radius_m)
                {
                    tiles.push_back(box.tile);
                    break;
                }
            }
        }
        return tiles;
    }

    std::vector<geo::cell_id> ids_of(const active_set& set)
    {
        std::vector<geo::cell_id> ids;
        for (const tile_handle& tile : set.tiles)
        {
            ids.push_back(tile->mesh.tile);
        }
        return ids;
    }

    // A runtime with room for the loader threads
    runtime_configuration store_runtime_configuration()
    {
        runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 4;
        return configuration;
    }

    class store_fixture
    {
    protected:
        std::unique_ptr<world_store> make_store(const world_store_options options = {})
        {
            result<std::unique_ptr<world_store>> store =
                world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool(), options);
            REQUIRE(store.has_value());
            return std::move(*store);
        }

        // ensure_active, waiting for it
        static result<void> ensure(tile_residency& store, const std::vector<active_centre>& centres)
        {
            std::promise<result<void>> done;
            std::future<result<void>> finished = done.get_future();
            store.ensure_active(centres, [&done](result<void> outcome) { done.set_value(std::move(outcome)); });
            return finished.get();
        }

        static void require_ensure(tile_residency& store, const std::vector<active_centre>& centres)
        {
            const result<void> outcome = ensure(store, centres);
            if (!outcome)
            {
                FAIL(outcome.error().message);
            }
        }

        avis::runtime runtime_{ store_runtime_configuration() };
    };

    active_centre at(const Eigen::Vector3d& position, const Eigen::Vector3d& velocity = Eigen::Vector3d::Zero())
    {
        return { .position = position, .velocity = velocity };
    }
} // namespace

TEST_CASE("active_radius follows the subscriptions and the setup", "[world][unit]")
{
    CHECK(active_radius({}, {}) == 25.0);
    const std::array lidars{ 80.0, 120.0 };
    CHECK(active_radius(lidars, {}) == 145.0);
    const std::array cameras{ 500.0 };
    CHECK(active_radius(lidars, cameras) == 225.0); // the camera capped at 200 m
    CHECK(active_radius(lidars, {}, 250.0) == 250.0);
    CHECK(active_radius(lidars, {}, 10.0) == 145.0); // a setup's radius never makes it smaller
}

TEST_CASE_METHOD(store_fixture, "The active set for a pose equals a brute-force selection", "[world]")
{
    const geo::run_frame frame = synthetic_frame();
    const world_asset::world_asset_pack pack = open_synthetic();
    const std::vector<brute_box> boxes = brute_boxes(pack, frame);
    REQUIRE(boxes.size() == 4);

    Eigen::Vector2d world_min = boxes.front().min;
    Eigen::Vector2d world_max = boxes.front().max;
    for (const brute_box& box : boxes)
    {
        world_min = world_min.cwiseMin(box.min);
        world_max = world_max.cwiseMax(box.max);
    }

    std::unique_ptr<world_store> store = make_store();
    store->open(open_synthetic(), frame);

    std::size_t partial_sets = 0;
    for (const double radius : { 2.0, 8.0, 20.0 })
    {
        store->set_active_radius(radius);
        for (double x = world_min.x() - 15.0; x <= world_max.x() + 15.0; x += 6.5)
        {
            for (double y = world_min.y() - 15.0; y <= world_max.y() + 15.0; y += 6.5)
            {
                const std::vector<active_centre> centres{ at({ x, y, 160.0 }) };
                const std::vector<geo::cell_id> expected = brute_select(boxes, centres, radius);
                require_ensure(*store, centres);
                const std::shared_ptr<const active_set> set = store->active();
                CHECK(ids_of(*set) == expected);
                CHECK_FALSE(set->whole_world);
                CHECK(store->tiles_near(centres[0].position, radius) == expected);
                partial_sets += expected.size() > 0 && expected.size() < boxes.size() ? 1 : 0;
            }
        }
    }
    CHECK(partial_sets > 10); // the grid really selects parts of the world

    SECTION("Two centres select the union")
    {
        store->set_active_radius(2.0);
        const std::vector<active_centre> centres{ at(boxes[0].centre()), at(boxes[3].centre()) };
        require_ensure(*store, centres);
        CHECK(ids_of(*store->active()) == brute_select(boxes, centres, 2.0));
        CHECK(ids_of(*store->active()) == std::vector{ boxes[0].tile, boxes[3].tile });
    }

    SECTION("A world within R everywhere is loaded whole, wherever the centre is")
    {
        store->set_active_radius((world_max - world_min).norm());
        require_ensure(*store, { at({ world_max.x() + 500.0, world_max.y() + 500.0, 0.0 }) });
        CHECK(store->active()->whole_world);
        CHECK(store->active()->tiles.size() == 4);
    }
}

TEST_CASE_METHOD(
    store_fixture, "A step waits for a missing active tile and gets the same tiles as preloaded", "[world]")
{
    const geo::run_frame frame = synthetic_frame();
    const std::vector<brute_box> boxes = brute_boxes(open_synthetic(), frame);

    // Everything preloaded: the whole world first
    std::unique_ptr<world_store> preloaded = make_store();
    preloaded->open(open_synthetic(), frame);
    preloaded->set_active_radius(1'000.0);
    require_ensure(*preloaded, { at(boxes[0].centre()) });
    REQUIRE(preloaded->telemetry().resident_tiles == 4);
    preloaded->set_active_radius(2.0);

    // Nothing resident: every step loads its tiles
    std::unique_ptr<world_store> lazy = make_store();
    lazy->open(open_synthetic(), frame);
    lazy->set_active_radius(2.0);

    // A drive across the world, one tile after the other, then across a corner where all four meet
    const Eigen::Vector3d corner = (boxes[0].centre() + boxes[3].centre()) / 2.0;
    const std::vector<Eigen::Vector3d> poses{
        boxes[3].centre(), boxes[1].centre(), boxes[0].centre(), boxes[2].centre(), corner
    };
    for (const Eigen::Vector3d& pose : poses)
    {
        require_ensure(*preloaded, { at(pose) });
        require_ensure(*lazy, { at(pose) });
        const std::shared_ptr<const active_set> expected = preloaded->active();
        const std::shared_ptr<const active_set> actual = lazy->active();
        REQUIRE(ids_of(*actual) == ids_of(*expected));
        for (std::size_t index = 0; index < actual->tiles.size(); ++index)
        {
            const world_asset::run_tile& left = actual->tiles[index]->mesh;
            const world_asset::run_tile& right = expected->tiles[index]->mesh;
            CHECK(left.positions == right.positions); // bit for bit: welding doesn't depend on residency
            CHECK(left.normals == right.normals);
            CHECK(left.indices == right.indices);
            CHECK(left.bounds.minimum == right.bounds.minimum);
            CHECK(left.bounds.maximum == right.bounds.maximum);
            CHECK(left.borders == right.borders);
        }
    }
    CHECK(ids_of(*lazy->active()).size() == 4); // the corner

    const world_store_telemetry telemetry = lazy->telemetry();
    CHECK(telemetry.waits == 4); // the corner's tiles were all resident
    CHECK(telemetry.prefetch_misses == 4);
    CHECK(telemetry.loads == 4);
    CHECK(telemetry.border_loads > 0); // a neighbour loaded for its borders before it was active
    CHECK(telemetry.wait_time.count() > 0);
    CHECK(preloaded->telemetry().waits == 1);
}

TEST_CASE_METHOD(store_fixture, "Eviction keeps the budget and never evicts an active tile", "[world]")
{
    const geo::run_frame frame = synthetic_frame();
    const std::vector<brute_box> boxes = brute_boxes(open_synthetic(), frame);

    // The tiles' sizes, from a store that holds them all
    std::uint64_t largest = 0;
    {
        std::unique_ptr<world_store> sizing = make_store();
        sizing->open(open_synthetic(), frame);
        for (const brute_box& box : boxes)
        {
            result<tile_handle> tile = sizing->read_now(box.tile);
            REQUIRE(tile.has_value());
            largest = std::max(largest, (*tile)->bytes);
        }
    }
    REQUIRE(largest > 0);

    SECTION("Within the budget")
    {
        const std::uint64_t budget = 2 * largest;
        std::unique_ptr<world_store> store = make_store({ .memory_budget = budget });
        store->open(open_synthetic(), frame);
        store->set_active_radius(2.0);
        for (int lap = 0; lap < 2; ++lap)
        {
            for (const brute_box& box : boxes)
            {
                require_ensure(*store, { at(box.centre()) });
                REQUIRE(ids_of(*store->active()) == std::vector{ box.tile });
                CHECK(store->resident(box.tile));
                const world_store_telemetry telemetry = store->telemetry();
                CHECK(telemetry.resident_bytes <= budget);
                CHECK(telemetry.resident_tiles <= 2);
            }
        }
        CHECK(store->telemetry().evictions >= 6);
    }

    SECTION("Active tiles stay even over the budget")
    {
        std::unique_ptr<world_store> store = make_store({ .memory_budget = 1 });
        store->open(open_synthetic(), frame);
        store->set_active_radius(2.0);
        const Eigen::Vector3d between = (boxes[0].centre() + boxes[1].centre()) / 2.0;
        const std::vector<geo::cell_id> pair = brute_select(boxes, { at(between) }, 2.0);
        REQUIRE(pair.size() == 2);
        require_ensure(*store, { at(between) });
        CHECK(ids_of(*store->active()) == pair);
        CHECK(store->resident(pair[0]));
        CHECK(store->resident(pair[1]));
        CHECK(store->telemetry().resident_bytes > 1);

        // The next step's set: the pair isn't active any more and goes
        require_ensure(*store, { at(boxes[3].centre()) });
        CHECK(store->resident(boxes[3].tile));
        CHECK(store->telemetry().resident_tiles == 1);
        for (const geo::cell_id tile : pair)
        {
            if (tile != boxes[3].tile)
            {
                CHECK_FALSE(store->resident(tile));
            }
        }
    }
}

TEST_CASE_METHOD(store_fixture, "A restart of the same world keeps its tiles", "[world]")
{
    const geo::run_frame frame = synthetic_frame();
    const std::vector<brute_box> boxes = brute_boxes(open_synthetic(), frame);
    std::unique_ptr<world_store> store = make_store();
    store->open(open_synthetic(), frame);
    store->set_active_radius(1'000.0);
    require_ensure(*store, { at(boxes[0].centre()) });
    const world_store_telemetry before = store->telemetry();
    REQUIRE(before.resident_tiles == 4);

    // The same world in the same frame: a restart (05 §4)
    store->open(open_synthetic(), frame);
    CHECK(store->active()->tiles.empty());
    CHECK(store->telemetry().resident_tiles == 4);
    require_ensure(*store, { at(boxes[0].centre()) });
    const world_store_telemetry after = store->telemetry();
    CHECK(after.loads == before.loads);
    CHECK(after.waits == before.waits);
    CHECK(after.prefetch_hits == before.prefetch_hits + 4);
    CHECK(store->active()->tiles.size() == 4);

    SECTION("Another run frame drops them")
    {
        store->open(open_synthetic(), frame_of(*geo::cell_id::from_xyz(16, 34298, 22503)));
        CHECK(store->telemetry().resident_tiles == 0);
        CHECK(store->telemetry().resident_bytes == 0);
    }

    SECTION("close drops them")
    {
        store->close();
        CHECK(store->telemetry().resident_tiles == 0);
        const result<void> outcome = ensure(*store, { at(boxes[0].centre()) });
        REQUIRE_FALSE(outcome.has_value());
        CHECK(outcome.error().code == static_cast<std::int32_t>(generic_error_kind::logic_error));
    }
}

TEST_CASE_METHOD(store_fixture, "Reads and prefetch load tiles outside the active set", "[world]")
{
    const geo::run_frame frame = synthetic_frame();
    const std::vector<brute_box> boxes = brute_boxes(open_synthetic(), frame);
    std::unique_ptr<world_store> store = make_store();
    store->open(open_synthetic(), frame);
    store->set_active_radius(2.0);
    require_ensure(*store, { at(boxes[0].centre()) });
    REQUIRE(ids_of(*store->active()) == std::vector{ boxes[0].tile });

    SECTION("A read loads the tile and waits for it, and a second read finds it resident")
    {
        REQUIRE_FALSE(store->resident(boxes[3].tile));
        const result<tile_handle> tile = store->read_now(boxes[3].tile);
        REQUIRE(tile.has_value());
        CHECK((*tile)->mesh.tile == boxes[3].tile);
        CHECK((*tile)->mesh.face_count() > 0);
        CHECK(store->resident(boxes[3].tile));
        const result<tile_handle> again = store->read_now(boxes[3].tile);
        REQUIRE(again.has_value());
        CHECK(again->get() == tile->get());
        CHECK(ids_of(*store->active()) == std::vector{ boxes[0].tile }); // reads never change the active set
    }

    SECTION("A tile the world doesn't have is tile_missing")
    {
        const result<tile_handle> tile = store->read_now(*geo::cell_id::from_xyz(20, 1, 1));
        REQUIRE_FALSE(tile.has_value());
        CHECK(tile.error().domain == error_domain::world);
        CHECK(tile.error().code == static_cast<std::int32_t>(world_asset::world_asset_error_kind::tile_missing));
    }

    SECTION("Prefetch loads the tiles ahead of a moving vehicle")
    {
        // Towards tile 3 at a speed that reaches it within the 2 s horizon
        const Eigen::Vector3d velocity = (boxes[3].centre() - boxes[0].centre()) / 1.5;
        require_ensure(*store, { at(boxes[0].centre(), velocity) });
        store->wait_idle();
        CHECK(store->resident(boxes[3].tile));
        CHECK(ids_of(*store->active()) == std::vector{ boxes[0].tile });

        // The next step there finds it resident: a hit, without waiting
        const std::uint64_t waits = store->telemetry().waits;
        require_ensure(*store, { at(boxes[3].centre()) });
        CHECK(store->telemetry().waits == waits);
    }
}
