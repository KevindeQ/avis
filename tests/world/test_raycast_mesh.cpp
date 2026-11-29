// raycast_mesh and the acceleration scene (docs/tasks/19-world.md §19.12, docs/design/05-world.md §5.4, §8.1, 19 §6) on
// the synthetic test world: hits against the CPU BVH's, what a sensor sees (its own vehicle, other groups', more than
// seven hosts), intensity, noise and dropout, the sample's encoding, repeatability, and a 64-beam sweep's time. The
// parameters and masks are unit tests.
//
// The synthetic world (test_world_contacts.cpp has its layout): the road at |y| ≤ 5, the wall at y = 9.

#include "helpers/runtime_fixture.h"
#include "world/contacts.h"
#include "world/geometry/two_level_bvh.h"
#include "world/gpu_sensors.h"
#include "world/sensor_bench.h"
#include "world/sensors/acceleration_scene.h"
#include "world/sensors/built_in_models.h"
#include "world/sensors/raycast_mesh.h"
#include "world/world_store.h"

#include "avis/log.h"
#include "avis/runtime.h"
#include "avis/simulation/parameter_schema.h"
#include "avis/world_asset/world_asset_pack.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <future>
#include <memory>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;
using namespace avis::world::sensors;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::WithinAbs;

namespace
{
    namespace protocol = network::protocol;
    namespace wh = network::protocol::world_host;
    using avis::tests::decoded;
    using avis::tests::sensor_bench;

    raycast_mesh_parameters resolved(
        const std::string_view parameters, const wh::lidar_kind_parameters& kind = {}, const bool reflectivity = true)
    {
        std::vector<std::string> warnings;
        auto values = resolve_raycast_mesh(parameters, kind, reflectivity, warnings);
        REQUIRE(values.has_value());
        CHECK(warnings.empty());
        return *values;
    }

    std::vector<std::string> warnings_of(
        const std::string_view parameters, const wh::lidar_kind_parameters& kind = {}, const bool reflectivity = true)
    {
        std::vector<std::string> warnings;
        REQUIRE(resolve_raycast_mesh(parameters, kind, reflectivity, warnings).has_value());
        return warnings;
    }

    runtime_configuration lidar_runtime_configuration()
    {
        runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 4;
        return configuration;
    }

    // Car-sized, in the vehicle frame (test_world_contacts.cpp's)
    std::shared_ptr<const geometry::mesh_bvh> car_box()
    {
        return box_mesh({ 4.0F, 2.0F, 1.4F }, { 1.2F, 0.0F, 0.75F });
    }

    // The bench with the whole synthetic world active, a device, and an actor: a truck's box on the road, 8 m east
    class lidar_fixture
    {
    protected:
        lidar_fixture() :
            runtime_{ lidar_runtime_configuration() },
            gpu_{ std::make_unique<avis::tests::gpu_sensors>() }
        {
            REQUIRE(add_built_in_models(models_, gpu_->raycast_mesh()).has_value());
            bench_.gpu = [this](const wired_run& run) { return gpu_->scene(run); };
            bench_.vehicle().contact_bvh = car_box();
            const std::vector<placed_actor> added{
                { .actor_class = world_asset::avis_class_table().find("truck")->id,
                  .extent = { 5.0F, 2.5F, 3.0F },
                  .pose = { .translation = bench_.road() + Eigen::Vector3d{ 8.0, 1.0, 1.5 },
                            .rotation = Eigen::Quaterniond{ Eigen::AngleAxisd{ 0.3, Eigen::Vector3d::UnitZ() } } } },
            };
            bench_.run().actors = actor_track_player{
                nullptr, added, bench_.frame(), { .first_entity_local = first_world_entity_local }
            };

            auto created = world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
            REQUIRE(created.has_value());
            store_ = std::move(*created);
            open_world();
        }

        void open_world()
        {
            auto pack =
                world_asset::world_asset_pack::open(std::filesystem::path{ AVIS_TEST_WORLDS_DIRECTORY } / "synthetic");
            REQUIRE(pack.has_value());
            store_->open(std::move(*pack), bench_.frame());
            store_->set_active_radius(100.0);
            const std::vector<active_centre> centres{ { .position = bench_.road() } };
            std::promise<result<void>> done;
            store_->ensure_active(centres, [&done](result<void> outcome) { done.set_value(std::move(outcome)); });
            REQUIRE(done.get_future().get().has_value());
            bench_.active_tiles = store_->active();
            REQUIRE(bench_.active_tiles->tiles.size() == 4);
        }

        protocol::vehicle_state at(const double x, const double y, const float yaw = 0.0F) const
        {
            protocol::vehicle_state vehicle;
            vehicle.pose.position = bench_.road() + Eigen::Vector3d{ x, y, 0.0 };
            vehicle.pose.orientation = Eigen::AngleAxisf{ yaw, Eigen::Vector3f::UnitZ() };
            return vehicle;
        }

        // A lidar 1.8 m above its vehicle's origin
        static geo::rigid_transform roof(const composed_state& state, const std::size_t host = 0)
        {
            return { .translation = state.vehicles[host].state.pose.position + Eigen::Vector3d{ 0.0, 0.0, 1.8 },
                     .rotation = state.vehicles[host].state.pose.orientation.cast<double>().normalized() };
        }

        // One sweep of `model` in `scene`
        void sweep(
            acceleration_scene& scene,
            raycast_mesh& model,
            const composed_state& state,
            const geo::rigid_transform& pose,
            const std::size_t host = 0)
        {
            const sensor_capture capture{ .state = state, .host_index = host, .pose = pose };
            auto submitted =
                scene.submit(state, [&](const sensor_pass& pass) { return model.record_gpu_work(capture, pass); });
            REQUIRE(submitted.has_value());
        }

        std::unique_ptr<raycast_mesh>
            lidar(const std::string_view parameters, const bool skip_own = true, const std::uint64_t seed = 7)
        {
            auto model = raycast_mesh::create(gpu_->raycast_mesh(), resolved(parameters), seed, skip_own);
            REQUIRE(model.has_value());
            return std::move(*model);
        }

        // The beams that hit the vehicle of `entity`
        static std::size_t
            hits_on(const acceleration_scene& scene, const raycast_mesh& model, const protocol::entity_id entity)
        {
            return static_cast<std::size_t>(std::ranges::count_if(
                model.returns(),
                [&](const beam_return& beam)
                { return beam.hit() && scene.instances()[beam.instance].entity == entity; }));
        }

        avis::runtime runtime_;
        std::unique_ptr<avis::tests::gpu_sensors> gpu_;
        sensor_model_registry models_;
        sensor_bench bench_{ models_ };
        std::unique_ptr<world_store> store_;
    };

    // What the scene holds, for the CPU
    geometry::two_level_bvh cpu_scene(const sensor_bench& bench, const composed_state& state)
    {
        std::vector<geometry::bvh_instance> instances;
        for (const tile_handle& tile : state.active_tiles->tiles)
        {
            instances.push_back(
                { .kind = geometry::instance_kind::tile,
                  .tile = tile->mesh.tile,
                  .mesh = std::shared_ptr<const geometry::mesh_bvh>{ tile, &tile->bvh } });
        }
        const wired_run run = bench.wired();
        for (const actor_state& actor : state.actors)
        {
            instances.push_back(
                { .kind = geometry::instance_kind::entity,
                  .entity = actor.entity,
                  .mesh = box_mesh(run.run->actors.actors()[actor.actor].extent),
                  .to_run = actor.pose });
        }
        for (std::size_t i = 0; i < state.vehicles.size(); ++i)
        {
            const protocol::pose& pose = state.vehicles[i].state.pose;
            instances.push_back(
                { .kind = geometry::instance_kind::entity,
                  .entity = state.vehicles[i].entity,
                  .mesh = run.hosts[i].vehicle->contact_bvh,
                  .to_run = { .translation = pose.position, .rotation = pose.orientation.cast<double>() } });
        }
        return geometry::two_level_bvh::build(std::move(instances));
    }
} // namespace

// ---- Parameters and masks

TEST_CASE("raycast_mesh resolves its presets and parameters", "[world][unit]")
{
    const raycast_mesh_parameters hdl = resolved("{}");
    CHECK(hdl.preset == "hdl64e");
    CHECK(hdl.elevations_deg.size() == 64);
    CHECK(hdl.elevations_deg.front() == 2.0);
    CHECK_THAT(hdl.elevations_deg.back(), WithinAbs(-24.33, 1e-9));
    CHECK(hdl.azimuth_count == 2083);
    CHECK(hdl.min_range == 0.9);
    CHECK(hdl.max_range == 120.0);
    CHECK(hdl.encoding == wh::lidar_encoding::quantized16);
    CHECK(
        hdl.channels == (wh::lidar_channels::intensity | wh::lidar_channels::ring | wh::lidar_channels::time_offset |
                         wh::lidar_channels::label));
    CHECK(resolved("preset: vlp16").elevations_deg.size() == 16);
    CHECK(resolved("preset: vlp16").azimuth_count == 1800);
    CHECK(resolved("preset: os1_64").azimuth_count == 1024);
    CHECK(resolved("preset: generic").elevations_deg.size() == 32);

    const raycast_mesh_parameters own = resolved(
        "{ preset: generic, elevations_deg: [1, -1.5], azimuth_resolution_deg: 7, max_range: 80, "
        "min_range: 2, range_noise: 0.02, dropout: 0.1, "
        "intensity: { gain: 2, range_exponent: 1, ring_gains: [0.5, 0.75] } }");
    CHECK(own.elevations_deg == std::vector{ 1.0, -1.5 });
    CHECK(own.azimuth_count == 51);
    CHECK(own.ring_gains == std::vector{ 0.5, 0.75 });

    // The effective text gives the same again
    for (const std::string_view text : { "{}", "preset: os1_64", "{ preset: generic, azimuth_resolution_deg: 7 }" })
    {
        const raycast_mesh_parameters once = resolved(text);
        CHECK(to_yaml(resolved(to_yaml(once))) == to_yaml(once));
    }
    CHECK_THAT(to_yaml(hdl), ContainsSubstring("channels: [intensity, ring, time_offset, label]"));

    // Beams: azimuth first, then rings
    CHECK(beam_direction(own, 0).isApprox(
        Eigen::Vector3d{ std::cos(std::numbers::pi / 180.0), 0.0, std::sin(std::numbers::pi / 180.0) }, 1e-12));
    CHECK(beam_direction(own, 1).z() < 0.0);
    CHECK(beam_direction(own, 2).y() > 0.0);
}

TEST_CASE("raycast_mesh reports what it can't honour", "[world][unit]")
{
    const auto one = [](const std::vector<std::string>& warnings, const std::string& text)
    {
        REQUIRE(warnings.size() == 1);
        CHECK_THAT(warnings[0], ContainsSubstring(text));
    };
    one(warnings_of("{ preset: vlp16, elevations_deg: [1] }"), "elevations_deg is ignored");
    one(warnings_of("{ preset: generic, elevations_deg: [95, 0] }"), "outside ±90°");
    one(warnings_of("azimuth_resolution_deg: 0.001"), "below the finest");
    one(warnings_of("{ min_range: 50, max_range: 10 }"), "above max_range");
    one(warnings_of("intensity: { ring_gains: [1, 2] }"), "ring_gains has 2 values for 64 rings");
    one(warnings_of("{}", { .channels = wh::lidar_channels::color | wh::lidar_channels::ring }), "color");

    // Intensity needs a world with reflectivity; it's only missed when it was asked for
    CHECK(warnings_of("{}", {}, false).empty());
    CHECK_FALSE(wh::has_flag(resolved("{}", {}, false).channels, wh::lidar_channels::intensity));
    one(warnings_of("{}", { .channels = wh::lidar_channels::intensity }, false), "no reflectivity");

    // The descriptor: the schema, and the radius of world it reads
    const sensor_model_descriptor descriptor = raycast_mesh_descriptor(std::nullopt);
    const auto schema = simulation::parse_parameter_schema(descriptor.info.parameters_schema);
    REQUIRE(schema.has_value());
    const auto validated = simulation::validate_parameters(*schema, "max_range: 60", "p");
    CHECK(validated.diagnostics.empty());
    const effective_sensor effective =
        descriptor.resolve(wh::lidar_kind_parameters{}, validated.effective_yaml, avis::world_asset::manifest{});
    CHECK(descriptor.tile_radius(effective.parameters) == 60.0);
    CHECK_FALSE(simulation::validate_parameters(*schema, "dropout: 2", "p").diagnostics.empty());
}

TEST_CASE("Rays see the static world, and the vehicles of their group", "[world][unit]")
{
    composed_state state;
    for (const std::uint16_t group : { 0, 0, 1, 0 })
    {
        composed_vehicle vehicle;
        vehicle.group = { group };
        state.vehicles.push_back(std::move(vehicle));
    }
    CHECK(visible_from(state, 0, true).mask == 0b0001'0101);
    CHECK(visible_from(state, 0, false).mask == 0b0001'0111);
    CHECK(visible_from(state, 2, true).mask == 0b0000'0001);
    CHECK_FALSE(visible_from(state, 0, true).reject_candidates);

    // With more than seven, host 7 shares host 0's bit
    CHECK(vehicle_mask(6) == 0x80);
    CHECK(vehicle_mask(7) == vehicle_mask(0));
    state.vehicles.resize(8, state.vehicles[0]);
    const ray_visibility shared = visible_from(state, 0, true);
    CHECK(shared.reject_candidates);
    CHECK((shared.mask & vehicle_mask(0)) != 0); // host 7's
    CHECK(shared.own_host == 0);
    CHECK(shared.group == 0);
    CHECK(visible_from(state, 0, false).own_host == no_host);
}

// ---- On the GPU

TEST_CASE_METHOD(lidar_fixture, "raycast_mesh hits what the CPU BVH hits", "[world][gpu]")
{
    const std::size_t other = bench_.add_host({ 0 });
    bench_.vehicle(other).contact_bvh = car_box();
    const auto scene = gpu_->scene(bench_.wired());
    const auto model = lidar("{ azimuth_resolution_deg: 0.7, min_range: 0.01, max_range: 60 }");
    const raycast_mesh_parameters parameters =
        resolved("{ azimuth_resolution_deg: 0.7, min_range: 0.01, max_range: 60 }");

    std::size_t hits = 0;
    std::size_t entity_hits = 0;
    std::size_t silhouettes = 0; // beams only one of the two hits something with
    std::size_t other_faces = 0;
    double largest_distance = 0.0;
    const std::vector<std::pair<double, double>> places{ { 0.0, 0.0 }, { -14.0, -2.0 }, { 6.0, -3.5 } };
    for (std::size_t place = 0; place < places.size(); ++place)
    {
        const composed_state state =
            bench_.fleet_state(place, { at(places[place].first, places[place].second, 0.4F), at(-6.0, 2.5, -1.0F) });
        const geo::rigid_transform pose{
            .translation = roof(state).translation,
            .rotation = roof(state).rotation *
                        Eigen::Quaterniond{ Eigen::AngleAxisd{ 0.05, Eigen::Vector3d{ 0.6, 0.8, 0.0 } } },
        };
        sweep(*scene, *model, state, pose);
        const geometry::two_level_bvh cpu = cpu_scene(bench_, state);
        const geometry::ray_filter filter{ .exclude_entity = state.vehicles[0].entity };

        const Eigen::Vector3d origin = pose.translation.cast<float>().cast<double>();
        for (std::size_t beam = 0; beam < parameters.beam_count(); ++beam)
        {
            const Eigen::Vector3d direction = pose.rotation * beam_direction(parameters, beam);
            const auto expected =
                cpu.intersect({ .origin = origin, .direction = direction, .t_max = parameters.max_range }, filter);
            const beam_return& actual = model->returns()[beam];
            if (expected.has_value() != actual.hit())
            {
                ++silhouettes;
                continue;
            }
            if (!expected)
            {
                continue;
            }
            ++hits;
            const geometry::bvh_instance& instance = cpu.instances()[expected->instance];
            const scene_instance& traced = scene->instances()[actual.instance];
            entity_hits += instance.kind == geometry::instance_kind::entity ? 1 : 0;
            const double distance = std::abs(static_cast<double>(actual.range) - expected->hit.distance);
            if (distance > 1e-3)
            {
                // Past an edge the two surfaces differ: the beam passes it within a hair
                ++silhouettes;
                continue;
            }
            largest_distance = std::max(largest_distance, distance);
            const bool same_instance = instance.kind == geometry::instance_kind::tile ?
                                           traced.what == scene_instance::kind::tile && traced.tile == instance.tile :
                                           traced.entity == instance.entity;
            if (!same_instance || actual.face != expected->hit.triangle)
            {
                // A tie: a beam along a shared edge
                const double u = expected->hit.u;
                const double v = expected->hit.v;
                CHECK(std::min({ u, v, 1.0 - u - v }) < 1e-3);
                ++other_faces;
            }
        }
    }
    log::get("world")->info(
        "raycast_mesh against the CPU BVH: {} hits ({} on entities), {} silhouettes, {} other faces, {} mm at most",
        hits,
        entity_hits,
        silhouettes,
        other_faces,
        largest_distance * 1e3);
    CAPTURE(hits, entity_hits, silhouettes, other_faces, largest_distance);
    CHECK(hits > 40'000);
    CHECK(entity_hits > 1'000);
    CHECK(silhouettes * 10'000 <= hits); // at most 0.01 %
    CHECK(other_faces * 1'000 <= hits);
}

TEST_CASE_METHOD(lidar_fixture, "A lidar doesn't see its own vehicle unless asked, nor other groups'", "[world][gpu]")
{
    // With eight hosts and more, vehicles share mask bits: host 7 shares host 0's
    const std::size_t host_count = GENERATE(std::size_t{ 3 }, std::size_t{ 9 });
    CAPTURE(host_count);
    std::vector<protocol::vehicle_state> vehicles{ at(0.0, 0.0), at(-7.0, 0.0), at(0.0, -3.5) };
    bench_.add_host({ 0 });
    bench_.add_host({ 1 }); // a ghost
    while (vehicles.size() < host_count)
    {
        const std::size_t host = bench_.add_host({ static_cast<std::uint16_t>(vehicles.size() == 8 ? 1 : 0) });
        // Host 7 is 4 m behind host 1, host 8 a ghost next to it
        vehicles.push_back(at(-12.0, host == 8 ? -3.5 : host == 7 ? 3.0 : 1.0));
    }
    for (std::size_t host = 0; host < host_count; ++host)
    {
        bench_.vehicle(host).contact_bvh = car_box();
    }
    const composed_state state = bench_.fleet_state(0, vehicles);
    const auto scene = gpu_->scene(bench_.wired());
    const std::string parameters = "{ preset: os1_64, min_range: 0.01 }";
    const auto skipping = lidar(parameters);
    const auto seeing = lidar(parameters, false);
    const protocol::entity_id own = state.vehicles[0].entity;

    sweep(*scene, *skipping, state, roof(state));
    CHECK(hits_on(*scene, *skipping, own) == 0);
    CHECK(hits_on(*scene, *skipping, state.vehicles[1].entity) > 20);
    CHECK(hits_on(*scene, *skipping, state.vehicles[2].entity) == 0);
    sweep(*scene, *seeing, state, roof(state));
    CHECK(hits_on(*scene, *seeing, own) > 20);
    CHECK(hits_on(*scene, *seeing, state.vehicles[2].entity) == 0);
    if (host_count == 9)
    {
        CHECK(hits_on(*scene, *skipping, state.vehicles[7].entity) > 5);
        CHECK(hits_on(*scene, *seeing, state.vehicles[8].entity) == 0);
    }

    // The ghost sees its own group only
    sweep(*scene, *skipping, state, roof(state, 2), 2);
    CHECK(hits_on(*scene, *skipping, own) == 0);
    CHECK(hits_on(*scene, *skipping, state.vehicles[1].entity) == 0);
    if (host_count == 9)
    {
        CHECK(hits_on(*scene, *skipping, state.vehicles[8].entity) > 5);
        CHECK(hits_on(*scene, *skipping, state.vehicles[7].entity) == 0);
    }
    // Labelled as a car
    for (const beam_return& beam : seeing->returns())
    {
        if (beam.hit() && scene->instances()[beam.instance].entity == own)
        {
            CHECK(beam.label() == world_asset::avis_class_table().find("car")->id);
        }
    }
}

TEST_CASE_METHOD(lidar_fixture, "Intensity follows the model, and labels the classes", "[world][gpu]")
{
    const std::string parameters = GENERATE(
        std::string{ "{ preset: vlp16, azimuth_resolution_deg: 1 }" },
        std::string{ "{ preset: vlp16, azimuth_resolution_deg: 1, intensity: { gain: 20, range_exponent: 1.5, "
                     "ring_gains: [1, 0.5, 1, 0.5, 1, 0.5, 1, 0.5, 1, 0.5, 1, 0.5, 1, 0.5, 1, 0.5] } }" });
    const auto scene = gpu_->scene(bench_.wired());
    const auto model = lidar(parameters);
    const raycast_mesh_parameters values = resolved(parameters);
    const composed_state state = bench_.state(0, { at(0.0, 0.0, 0.2F) });
    const geo::rigid_transform pose = roof(state);
    sweep(*scene, *model, state, pose);

    const world_asset::class_info& truck = *world_asset::avis_class_table().find("truck");
    const geo::rigid_transform& actor_pose = state.actors.at(0).pose;
    const auto box = box_mesh(bench_.run().actors.actors()[0].extent);
    std::size_t on_tiles = 0;
    std::size_t on_actor = 0;
    for (std::size_t beam = 0; beam < values.beam_count(); ++beam)
    {
        const beam_return& hit = model->returns()[beam];
        if (!hit.hit())
        {
            continue;
        }
        const scene_instance& instance = scene->instances()[hit.instance];
        Eigen::Vector3d normal;
        double reflectivity = 0.0;
        if (instance.what == scene_instance::kind::tile)
        {
            const auto tile = std::ranges::find(
                state.active_tiles->tiles, instance.tile, [](const tile_handle& handle) { return handle->mesh.tile; });
            REQUIRE(tile != state.active_tiles->tiles.end());
            normal = (*tile)->bvh.normal(hit.face);
            reflectivity = (*tile)->mesh.faces.reflectivity_of(hit.face);
            CHECK(hit.label() == (*tile)->mesh.faces.classes[hit.face]);
            ++on_tiles;
        }
        else
        {
            normal = actor_pose.rotation * box->normal(hit.face);
            reflectivity = truck.default_reflectivity;
            CHECK(hit.label() == truck.id);
            ++on_actor;
        }
        const Eigen::Vector3d direction = pose.rotation * beam_direction(values, beam);
        const double intensity = 255.0 * values.gain * values.ring_gains[beam % values.elevations_deg.size()] *
                                 reflectivity * std::abs(normal.dot(direction)) /
                                 std::pow(static_cast<double>(hit.range), values.range_exponent);
        CHECK_THAT(static_cast<double>(hit.intensity()), WithinAbs(std::min(255.0, intensity), 0.6));
    }
    CHECK(on_tiles > 1'000);
    CHECK(on_actor > 20);
}

TEST_CASE_METHOD(lidar_fixture, "Noise and dropout are seeded per sensor, step and beam", "[world][gpu]")
{
    const auto scene = gpu_->scene(bench_.wired());
    const std::string plain = "preset: os1_64";
    const std::string noisy = "{ preset: os1_64, range_noise: 0.05, dropout: 0.25 }";
    const composed_state state = bench_.state(3, { at(0.0, 0.0) });
    const composed_state later = bench_.state(4, { at(0.0, 0.0) });
    const auto sweep_of = [&](const std::string& parameters, const std::uint64_t seed, const composed_state& at_state)
    {
        const auto model = lidar(parameters, true, seed);
        sweep(*scene, *model, at_state, roof(at_state));
        return std::vector<beam_return>{ model->returns().begin(), model->returns().end() };
    };
    const auto ranges = [](const std::vector<beam_return>& sweep)
    {
        std::vector<float> values;
        std::ranges::transform(sweep, std::back_inserter(values), &beam_return::range);
        return values;
    };
    const std::vector<beam_return> truth = sweep_of(plain, 1, state);
    const std::vector<beam_return> noise = sweep_of(noisy, 1, state);
    CHECK(ranges(truth) == ranges(sweep_of(plain, 2, later)));
    CHECK(ranges(noise) == ranges(sweep_of(noisy, 1, state)));
    CHECK(ranges(noise) != ranges(sweep_of(noisy, 2, state)));
    CHECK(ranges(noise) != ranges(sweep_of(noisy, 1, later)));

    double returned = 0.0;
    double kept = 0.0;
    double sum = 0.0;
    double squares = 0.0;
    for (std::size_t beam = 0; beam < truth.size(); ++beam)
    {
        if (!truth[beam].hit() || truth[beam].range > 115.0F)
        {
            continue;
        }
        returned += 1.0;
        if (noise[beam].hit())
        {
            const double difference = static_cast<double>(noise[beam].range) - static_cast<double>(truth[beam].range);
            kept += 1.0;
            sum += difference;
            squares += difference * difference;
            CHECK(noise[beam].intensity() == truth[beam].intensity());
        }
    }
    REQUIRE(returned > 20'000.0);
    CHECK_THAT(kept / returned, WithinAbs(0.75, 0.015));
    CHECK_THAT(sum / kept, WithinAbs(0.0, 0.002));
    CHECK_THAT(std::sqrt(squares / kept), WithinAbs(0.05, 0.002));
}

TEST_CASE_METHOD(lidar_fixture, "A sample is the sweep in the sensor frame", "[world][gpu]")
{
    const auto run_one = [&](const wh::lidar_kind_parameters& kind, std::string parameters)
    {
        wh::sensor_subscription request{ .name = "roof",
                                         .kind = wh::sensor_kind::lidar,
                                         .model = "raycast_mesh",
                                         .pose_binding = wh::pose_binding::vehicle,
                                         .kind_parameters = kind,
                                         .parameters = std::move(parameters) };
        request.mount.position = { 0.0, 0.0, 1.8 };
        (void)bench_.subscribe({ request });
        auto producer = bench_.producer();
        REQUIRE(producer.has_value());
        auto step = (*producer)->produce(bench_.state(0, { at(0.0, 0.0, 0.5F) }));
        REQUIRE(step.has_value());
        REQUIRE(step->samples.size() == 1);
        return decoded<wh::lidar_points>(step->samples[0]);
    };
    const wh::lidar_points sample = run_one({}, "preset: vlp16");
    CHECK(sample.header.status == wh::sample_status::ok);
    CHECK(sample.encoding == wh::lidar_encoding::quantized16);
    CHECK(sample.scale == wh::default_lidar_scale);
    REQUIRE(sample.point_count > 5'000);
    CHECK(sample.time_offsets == std::vector<std::int32_t>(sample.point_count, 0));
    const auto positions = wh::decode_positions(sample);
    REQUIRE(positions.has_value());

    // Every point is on a ring of its elevation; those straight down the road's side are on the road, 1.8 m below
    const raycast_mesh_parameters values = resolved("preset: vlp16");
    std::size_t on_road = 0;
    const world_asset::class_id road = world_asset::avis_class_table().find("road")->id;
    for (std::size_t i = 0; i < sample.point_count; ++i)
    {
        const Eigen::Vector3f& p = (*positions)[i];
        const double elevation = std::asin(static_cast<double>(p.z() / p.norm())) * 180.0 / std::numbers::pi;
        CHECK_THAT(elevation, WithinAbs(values.elevations_deg[sample.ring[i]], 0.3));
        if (sample.labels[i] == road && p.norm() < 12.0F)
        {
            CHECK_THAT(static_cast<double>(p.z()), WithinAbs(-1.8, 0.02));
            ++on_road;
        }
    }
    CHECK(on_road > 500);

    // float32, the wanted channels only, and a range quantized16 can't carry at 5 mm
    const wh::lidar_points floats =
        run_one({ .encoding = wh::lidar_encoding::float32, .channels = wh::lidar_channels::ring }, "preset: vlp16");
    CHECK(floats.point_count == sample.point_count);
    CHECK(floats.channels == wh::lidar_channels::ring);
    CHECK(floats.intensity.empty());
    for (std::size_t i = 0; i < floats.point_count; ++i)
    {
        CHECK((floats.positions[i] - (*positions)[i]).cwiseAbs().maxCoeff() <= 0.0026F);
    }
    const wh::lidar_points far_reaching = run_one({}, "{ preset: vlp16, max_range: 400 }");
    CHECK(far_reaching.scale > 0.012F);
    CHECK(far_reaching.point_count >= sample.point_count);

    // Nearer than min_range there's no return, and nothing behind it either
    const wh::lidar_points distant = run_one({}, "{ preset: vlp16, min_range: 30 }");
    CHECK(distant.point_count < sample.point_count);
    for (const Eigen::Vector3f& p : *wh::decode_positions(distant))
    {
        CHECK(p.norm() >= 29.98F);
    }
}

TEST_CASE_METHOD(lidar_fixture, "A world-bound lidar sees its host's vehicle", "[world][gpu]")
{
    wh::sensor_subscription request{ .name = "post",
                                     .kind = wh::sensor_kind::lidar,
                                     .model = "raycast_mesh",
                                     .pose_binding = wh::pose_binding::world,
                                     .kind_parameters = wh::lidar_kind_parameters{},
                                     .parameters = "preset: os1_64" };
    request.mount.position = bench_.road() + Eigen::Vector3d{ -5.0, -4.0, 2.0 };
    (void)bench_.subscribe({ request });
    auto producer = bench_.producer();
    REQUIRE(producer.has_value());
    auto step = (*producer)->produce(bench_.state(0, { at(0.0, -1.0) }));
    REQUIRE(step.has_value());
    const auto sample = decoded<wh::lidar_points>(step->samples.at(0));
    CHECK(std::ranges::count(sample.labels, world_asset::avis_class_table().find("car")->id) > 50);
}

TEST_CASE_METHOD(lidar_fixture, "Two runs give identical lidar samples", "[world][gpu]")
{
    const wh::sensor_subscription request{ .name = "roof",
                                           .kind = wh::sensor_kind::lidar,
                                           .model = "raycast_mesh",
                                           .pose_binding = wh::pose_binding::vehicle,
                                           .mount = { .position = { 0.0, 0.0, 1.8 } },
                                           .kind_parameters = wh::lidar_kind_parameters{},
                                           .parameters = "{ range_noise: 0.02, dropout: 0.05 }" };
    const auto run = [&]
    {
        std::vector<std::vector<std::byte>> bytes;
        (void)bench_.subscribe({ request });
        auto producer = bench_.producer();
        REQUIRE(producer.has_value());
        for (std::uint64_t k = 0; k < 11; ++k)
        {
            auto step = (*producer)->produce(bench_.state(k, { at(0.2 * static_cast<double>(k), 0.0) }));
            REQUIRE(step.has_value());
            for (const produced_sample& sample : step->samples)
            {
                bytes.emplace_back(sample.frame.span().begin(), sample.frame.span().end());
            }
        }
        return bytes;
    };
    const auto first = run();
    REQUIRE(first.size() == 3);
    CHECK(gpu_->tiles().size() == 4);
    // A restart keeps the tiles and their shapes
    CHECK(run() == first);
    CHECK(gpu_->tiles().size() == 4);

    // Everything from scratch: a new device, and the tiles loaded again
    bench_.active_tiles.reset();
    gpu_.reset();
    gpu_ = std::make_unique<avis::tests::gpu_sensors>();
    models_ = {};
    REQUIRE(add_built_in_models(models_, gpu_->raycast_mesh()).has_value());
    store_->close();
    open_world();
    CHECK(run() == first);
}

TEST_CASE_METHOD(lidar_fixture, "A tile's shape goes with the tile", "[world][gpu]")
{
    const auto scene = gpu_->scene(bench_.wired());
    const auto model = lidar("preset: vlp16");
    composed_state state = bench_.state(0, { at(0.0, 0.0) });
    sweep(*scene, *model, state, roof(state));
    CHECK(gpu_->tiles().size() == 4);
    const tile_handle kept = state.active_tiles->tiles[0];
    CHECK(gpu_->tiles().find(kept)->face_count == kept->mesh.face_count());

    // Without the other tiles, and with none at all
    const std::vector<tile_handle> one{ kept };
    composed_state empty = state;
    empty.active_tiles = std::make_shared<active_set>();
    empty.actors.clear();
    empty.vehicles[0].group = {};
    sweep(*scene, *model, empty, roof(empty));
    CHECK(std::ranges::count_if(model->returns(), &beam_return::hit) == 0);
    CHECK(gpu_->tiles().size() == 4); // the store still holds them

    bench_.active_tiles.reset();
    state.active_tiles.reset();
    store_->close();
    REQUIRE(gpu_->tiles().require(one).has_value());
    CHECK(gpu_->tiles().size() == 1);
}

TEST_CASE_METHOD(lidar_fixture, "A 64-beam sweep fits its period", "[world][gpu]")
{
    (void)bench_.subscribe(
        { { .name = "roof",
            .kind = wh::sensor_kind::lidar,
            .model = "raycast_mesh",
            .pose_binding = wh::pose_binding::vehicle,
            .mount = { .position = { 0.0, 0.0, 1.8 } },
            .kind_parameters = wh::lidar_kind_parameters{} } });
    auto producer = bench_.producer();
    REQUIRE(producer.has_value());
    using clock = std::chrono::steady_clock;
    std::vector<double> milliseconds;
    for (std::uint64_t k = 0; k <= 50; k += 5)
    {
        const composed_state state = bench_.state(k, { at(0.0, 0.0) });
        const auto before = clock::now();
        REQUIRE((*producer)->produce(state).has_value());
        milliseconds.push_back(std::chrono::duration<double, std::milli>(clock::now() - before).count());
    }
    const double first = milliseconds.front();
    std::ranges::sort(milliseconds);
    const double median = milliseconds[milliseconds.size() / 2];
    const std::string times = std::format(
        "a 64-beam sweep of 133,312 beams: {:.2f} ms (median), {:.2f} ms with the shapes' builds", median, first);
    log::get("world")->info(times);
    std::fputs((times + "\n").c_str(), stderr);
#ifdef NDEBUG
    // 10 Hz; a Debug build is logged only
    if (!gpu_->software())
    {
        CHECK(median < 100.0);
    }
#endif
}
