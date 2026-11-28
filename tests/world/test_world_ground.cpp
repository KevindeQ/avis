// The ground rule (docs/tasks/19-world.md §19.5, D-222, A-88) on the synthetic test world: under the bridge deck it
// answers the road below from below the deck and the deck from above it, a point over the hole is no_ground, the
// sidewalk at kerb height is ground but not drivable, and a point outside the active set is answered the same as
// inside it.
//
// The synthetic world's geometry (tools/world-builder/scripts/make_synthetic_world.py) is laid out in its level-19
// cell's centre, x east and y north, heights above 162 m in the anchor frame: the road at |y| ≤ 5, kerbs 0.15 m high,
// sidewalks to |y| = 9, terrain south with a hole at 10 ≤ x ≤ 12, −14 ≤ y ≤ −12, and a deck over the road at
// −16 ≤ x ≤ −10, from 4.2 to 5 m.

#include "helpers/runtime_fixture.h"
#include "world/geometry/ground_rule.h"
#include "world/world_store.h"

#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/runtime.h"
#include "avis/world_asset/class_table.h"
#include "avis/world_asset/world_asset_pack.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <filesystem>
#include <future>
#include <memory>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;
using avis::network::protocol::world_host::ground_sample;

namespace
{
    constexpr double ground_height_m = 162.0;
    constexpr double kerb_height_m = 0.15;
    constexpr double deck_top_m = 5.0;

    geo::cell_id synthetic_cell()
    {
        return geo::cell_id::containing(geo::geodetic{ .latitude_deg = 49.0094, .longitude_deg = 8.4044 }, 19);
    }

    // The generator's local origin in the run frame (the anchor's frame)
    Eigen::Vector3d local_origin()
    {
        const geo::cell_id cell = synthetic_cell();
        return geo::geodetic_to_anchor(geo::cell_centre_geodetic(cell), cell.ancestor(geo::anchor_level)) +
               Eigen::Vector3d{ 0.0, 0.0, ground_height_m };
    }

    Eigen::Vector3d local(const double x, const double y, const double height)
    {
        return local_origin() + Eigen::Vector3d{ x, y, height };
    }

    world_asset::class_id class_named(const std::string_view name)
    {
        return world_asset::avis_class_table().find(name)->id;
    }

    runtime_configuration ground_runtime_configuration()
    {
        runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 4;
        return configuration;
    }

    class ground_fixture
    {
    protected:
        ground_fixture()
        {
            result<std::unique_ptr<world_store>> created =
                world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
            REQUIRE(created.has_value());
            store_ = std::move(*created);
            result<world_asset::world_asset_pack> pack =
                world_asset::world_asset_pack::open(std::filesystem::path{ AVIS_TEST_WORLDS_DIRECTORY } / "synthetic");
            REQUIRE(pack.has_value());
            result<geo::run_frame> frame = geo::make_run_frame(synthetic_cell());
            REQUIRE(frame.has_value());
            store_->open(std::move(*pack), *frame);
        }

        ground_sample sample_at(const Eigen::Vector3d& point) const
        {
            const geometry::ground_rule rule{ *store_ };
            result<ground_sample> sample = rule.answer(point);
            if (!sample)
            {
                FAIL(sample.error().message);
            }
            return *sample;
        }

        void check_ground(
            const ground_sample& sample,
            const double height_above_origin,
            const std::string_view class_name,
            const bool drivable) const
        {
            REQUIRE_FALSE(sample.no_ground);
            CHECK_THAT(sample.height, Catch::Matchers::WithinAbs(local_origin().z() + height_above_origin, 1e-4));
            CHECK(sample.class_id == class_named(class_name));
            CHECK(sample.drivable == drivable);
            CHECK(sample.normal.z() > 0.999f);
        }

        avis::runtime runtime_{ ground_runtime_configuration() };
        std::unique_ptr<world_store> store_;
    };
} // namespace

TEST_CASE_METHOD(ground_fixture, "The ground rule on the synthetic world", "[world][unit]")
{
    SECTION("The road")
    {
        check_ground(sample_at(local(3.3, -2.2, 0.0)), 0.0, "road", true);
        check_ground(sample_at(local(3.3, -2.2, 1.9)), 0.0, "road", true); // from 1.9 m above it
        check_ground(sample_at(local(3.3, -2.2, -1.9)), 0.0, "road", true); // from 1.9 m below it
        CHECK(sample_at(local(3.3, -2.2, -2.1)).no_ground); // the ray starts below the road
    }

    SECTION("Under the bridge deck the road below, from below the deck")
    {
        check_ground(sample_at(local(-11.3, -3.3, 0.0)), 0.0, "road", true);
        check_ground(sample_at(local(-11.3, -3.3, 1.0)), 0.0, "road", true);
        // The ray starts inside the deck (above its underside at 4.2 m): the underside isn't ground and doesn't
        // stop it
        check_ground(sample_at(local(-11.3, -3.3, 2.9)), 0.0, "road", true);
    }

    SECTION("On the deck, the deck")
    {
        check_ground(sample_at(local(-11.3, -3.3, deck_top_m)), deck_top_m, "road", true);
        check_ground(sample_at(local(-11.3, -3.3, deck_top_m - 1.0)), deck_top_m, "road", true);
    }

    SECTION("Over the hole and outside the world, no_ground")
    {
        const ground_sample hole = sample_at(local(11.1, -13.2, kerb_height_m));
        CHECK(hole.no_ground);
        CHECK(hole.height == 0.0);
        check_ground(sample_at(local(9.5, -13.2, kerb_height_m)), kerb_height_m, "terrain", false); // beside it
        CHECK(sample_at(local(500.0, 500.0, 0.0)).no_ground);
        CHECK(sample_at(local(3.3, -2.2, 7.5)).no_ground); // the road more than 5 m below
    }

    SECTION("The sidewalk at kerb height is ground, not drivable")
    {
        check_ground(sample_at(local(0.3, 7.2, kerb_height_m)), kerb_height_m, "sidewalk", false);
        check_ground(sample_at(local(0.3, -7.2, kerb_height_m)), kerb_height_m, "sidewalk", false);
    }

    SECTION("A batch answers in order")
    {
        const std::vector<Eigen::Vector3d> points{ local(3.3, -2.2, 0.0),
                                                   local(11.1, -13.2, 0.15),
                                                   local(0.3, 7.2, 0.15) };
        const geometry::ground_rule rule{ *store_ };
        const result<std::vector<ground_sample>> samples = rule.answer(points);
        REQUIRE(samples.has_value());
        REQUIRE(samples->size() == 3);
        CHECK(samples->at(0).class_id == class_named("road"));
        CHECK(samples->at(1).no_ground);
        CHECK(samples->at(2).class_id == class_named("sidewalk"));
    }
}

TEST_CASE_METHOD(ground_fixture, "A point outside the active set is answered the same as inside", "[world][unit]")
{
    const std::vector<Eigen::Vector3d> points{
        local(3.3, -2.2, 0.0), local(-11.3, -3.3, 0.0), local(-11.3, -3.3, deck_top_m), local(11.1, -13.2, 0.15),
        local(0.3, 7.2, 0.15), local(-20.4, 6.1, 0.15), local(20.4, -20.1, 0.15),       local(-0.5, 0.0, 0.0),
    };
    const auto answer = [&](world_store& store)
    {
        const geometry::ground_rule rule{ store };
        result<std::vector<ground_sample>> samples = rule.answer(points);
        REQUIRE(samples.has_value());
        return std::move(*samples);
    };
    const auto open_store = [&](const double radius, const Eigen::Vector3d& centre)
    {
        result<std::unique_ptr<world_store>> created =
            world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
        REQUIRE(created.has_value());
        std::unique_ptr<world_store> store = std::move(*created);
        result<world_asset::world_asset_pack> pack =
            world_asset::world_asset_pack::open(std::filesystem::path{ AVIS_TEST_WORLDS_DIRECTORY } / "synthetic");
        REQUIRE(pack.has_value());
        store->open(std::move(*pack), *geo::make_run_frame(synthetic_cell()));
        store->set_active_radius(radius);
        std::promise<result<void>> done;
        std::future<result<void>> finished = done.get_future();
        const active_centre centres[] = { { .position = centre } };
        store->ensure_active(centres, [&done](result<void> outcome) { done.set_value(std::move(outcome)); });
        REQUIRE(finished.get().has_value());
        return store;
    };

    // Nothing resident (the fixture's store); one tile active in a corner; the whole world active
    const std::vector<ground_sample> cold = answer(*store_);
    const std::unique_ptr<world_store> corner = open_store(1.0, local(-25.0, -25.0, 0.0));
    REQUIRE(corner->active()->tiles.size() == 1);
    const std::vector<ground_sample> from_corner = answer(*corner);
    const std::unique_ptr<world_store> whole = open_store(1'000.0, local(0.0, 0.0, 0.0));
    REQUIRE(whole->active()->whole_world);
    const std::vector<ground_sample> from_whole = answer(*whole);

    const auto same = [](const ground_sample& left, const ground_sample& right)
    {
        return left.no_ground == right.no_ground && left.height == right.height && left.normal == right.normal &&
               left.class_id == right.class_id && left.material == right.material && left.drivable == right.drivable;
    };
    REQUIRE(cold.size() == points.size());
    std::size_t grounded = 0;
    for (std::size_t index = 0; index < points.size(); ++index)
    {
        CHECK(same(from_corner[index], cold[index]));
        CHECK(same(from_whole[index], cold[index]));
        grounded += cold[index].no_ground ? 0 : 1;
    }
    CHECK(grounded == points.size() - 1); // all but the hole
}
