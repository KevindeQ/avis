// Catalogue validation of a run (docs/tasks/15-scenario.md §15.8)

#include "avis/simulation/catalogue.h"
#include "avis/simulation/run_files_validation.h"
#include "avis/simulation/run_files_yaml.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <vector>

using namespace avis;
using namespace avis::simulation;
using namespace std::chrono_literals;

namespace
{
    constexpr std::string_view scenario_text = R"(avis_scenario: 2
name: catalogue
simulation: { timestep: 20ms, random_seed: 42, duration: recorded, time_scale: 1.0 }
world: { setup: world.yaml }
hosts:
  - { id: host-a, setup: host.yaml, spawn: start, route: recorded_drive }
)";

    constexpr std::string_view world_text = R"(avis_world_setup: 1
world: { id: kitti360_0000, manifest_hash: 5b1e00000000009d }
window: { frames: { start: 250, end: 1450 } }
routes:
  - { name: recorded_drive }
  - { name: detour, points: [[0, 0], [40, 0]] }
spawns:
  - { name: start, on_route: recorded_drive, at: 0m }
)";

    constexpr std::string_view host_text = R"(avis_host_setup: 1
vehicle:
  contact_mesh: { file: contact.glb }
sensors:
  - name: roof_lidar
    kind: lidar
    model: raycast_mesh
    mount: [0.8, 0, 1.73, 0, 0, 0]
    kind_parameters: { channels: [intensity, ring] }
    parameters: { preset: hdl64e }
  - { name: gnss, kind: gnss_imu, model: ideal_gnss_imu, rate_hz: 50 }
model:
  name: example_lane_follower
  parameters:
    target_speed: 8.0
    objects: ideal_objects
)";

    constexpr std::string_view lidar_schema = R"(avis_parameters: 1
fields:
  preset: { type: enum, values: [hdl64e, vlp16], default: hdl64e }
  max_range: { type: number, default: 120.0, minimum: 1.0, maximum: 300.0, unit: m }
)";

    constexpr std::string_view camera_schema = R"(avis_parameters: 1
fields:
  exposure: { type: number, default: 0.01, minimum: 0.0 }
)";

    constexpr std::string_view model_schema = R"(avis_parameters: 1
fields:
  target_speed: { type: number, default: 8.0, minimum: 0.0, maximum: 40.0, unit: m/s }
  objects: { type: enum, values: [ideal_objects, none], default: ideal_objects }
)";

    parameter_schema schema(const std::string_view text)
    {
        result<parameter_schema> parsed = parse_parameter_schema(text);
        REQUIRE(parsed.has_value());
        return std::move(*parsed);
    }

    // A run as load_run would read it, from texts
    run_files make_run(const std::string_view world = world_text, const std::string_view host = host_text)
    {
        run_files run;
        run.scenario_file.path = "run.avis.yaml";
        run.scenario_file.read = true;
        run.scenario_file.text = scenario_text;
        run.scenario_file.parsed = parse_scenario(scenario_text, "run.avis.yaml");
        REQUIRE(run.scenario_file.parsed.ok());

        auto& w = run.world_file.emplace();
        w.path = "world.yaml";
        w.read = true;
        w.text = world;
        w.parsed = parse_world_setup(world, "world.yaml");
        REQUIRE(w.parsed.ok());

        loaded_host& h = run.hosts.emplace_back();
        h.id = "host-a";
        h.setup.path = "host.yaml";
        h.setup.read = true;
        h.setup.text = host;
        h.setup.parsed = parse_host_setup(host, "host.yaml", "host-a");
        REQUIRE(h.setup.parsed.ok());
        h.contact_mesh = loaded_mesh{ "contact.glb", true, std::vector<std::byte>(64) };
        return run;
    }

    world_catalogue make_world_catalogue()
    {
        world_catalogue catalogue;
        catalogue_world& world = catalogue.worlds.emplace_back();
        world.id = "kitti360_0000";
        world.name = "KITTI-360 drive 0000";
        world.manifest_hash = 0x5b1e00000000009dULL;
        world.capabilities = { world_capability::recorded_actors,
                               world_capability::semantics,
                               world_capability::textures,
                               world_capability::reflectivity };
        world.routes = { "recorded_drive" };
        world.spawns = { "start" };
        world.recorded_time = { 1'000s, 1'000s + 1'200s };
        world.main_drive = "2013_05_28_drive_0000";
        world.frame_count = 11'518;

        catalogue.worlds.push_back(catalogue_world{ .id = "synthetic_small", .manifest_hash = 0xfedcba9876543210ULL });

        catalogue.sensor_models.push_back(
            catalogue_sensor_model{
                .name = "raycast_mesh",
                .version = "1.0",
                .kind = sensor_kind::lidar,
                .pose_bindings = { pose_binding::vehicle, pose_binding::world },
                .world_content = { world_content::mesh },
                .schema = schema(lidar_schema),
                .default_rate_hz = 10.0,
            });
        catalogue.sensor_models.push_back(
            catalogue_sensor_model{
                .name = "ideal_gnss_imu",
                .version = "1.0",
                .kind = sensor_kind::gnss_imu,
                .pose_bindings = { pose_binding::vehicle },
                .default_rate_hz = 100.0,
            });
        catalogue.sensor_models.push_back(
            catalogue_sensor_model{
                .name = "rasterized_camera",
                .version = "1.0",
                .kind = sensor_kind::camera,
                .pose_bindings = { pose_binding::vehicle, pose_binding::world },
                .world_content = { world_content::mesh, world_content::textures },
                .schema = schema(camera_schema),
                .default_rate_hz = 10.0,
            });
        return catalogue;
    }

    std::vector<host_catalogue> make_host_catalogues()
    {
        host_catalogue host{ .host_id = "driver-1" };
        host.models.push_back(
            catalogue_model{
                .name = "example_lane_follower",
                .version = "1.0",
                .description = "Follows the route's lane",
                .schema = schema(model_schema),
            });
        host.models.push_back(catalogue_model{ .name = "recorded_trajectory", .version = "1.0" });
        return { host };
    }

    world_setup& world_of(run_files& run)
    {
        return *run.world_file->parsed.value;
    }

    host_setup& host_of(run_files& run)
    {
        return *run.hosts[0].setup.parsed.value;
    }

    std::string all_messages(const std::vector<diagnostic>& diagnostics)
    {
        std::string text;
        for (const diagnostic& d : diagnostics)
        {
            text += std::format("{}: {}\n", to_string(d.severity), format_diagnostic(d));
        }
        return text;
    }

    std::vector<diagnostic> validate(
        const run_files& run,
        const world_catalogue& world = make_world_catalogue(),
        const std::vector<host_catalogue>& hosts = make_host_catalogues())
    {
        return validate_against_catalogues(run, world, hosts);
    }

    // The only diagnostic, which must be at path
    diagnostic only(const std::vector<diagnostic>& diagnostics, const std::string_view path)
    {
        INFO(all_messages(diagnostics));
        REQUIRE(diagnostics.size() == 1);
        CHECK(diagnostics[0].path == path);
        return diagnostics[0];
    }
} // namespace

TEST_CASE("run files catalogue: a valid run gives no diagnostics", "[simulation][unit]")
{
    run_files run = make_run();
    INFO(all_messages(validate_local(run)));
    CHECK(validate_local(run).empty());
    const std::vector<diagnostic> diagnostics = validate(run);
    INFO(all_messages(diagnostics));
    CHECK(diagnostics.empty());

    SECTION("without a host catalogue the driving model isn't checked")
    {
        host_of(run).model.name = "unknown_model";
        CHECK(validate_against_catalogues(run, make_world_catalogue(), {}).empty());
    }
}

TEST_CASE("run files catalogue: the world", "[simulation][unit]")
{
    run_files run = make_run();

    SECTION("an unknown world")
    {
        world_of(run).world.id = "kitti360_0003";
        const diagnostic d = only(validate(run), "world.world.id");
        CHECK(d.severity == diagnostic_severity::error);
        CHECK(d.message == "'kitti360_0003' isn't a world of the World (kitti360_0000, synthetic_small)");
        REQUIRE(d.location.has_value());
        CHECK(d.location->file == "world.yaml");
        CHECK(d.location->line == 2);
    }
    SECTION("a different manifest hash")
    {
        world_of(run).world.manifest_hash = 0x5b1e00000000009eULL;
        const diagnostic d = only(validate(run), "world.world.manifest_hash");
        CHECK(d.severity == diagnostic_severity::error);
        CHECK(
            d.message ==
            "5b1e00000000009e isn't the World's pack 5b1e00000000009d: the pack changed, or this is another one");
    }
    SECTION("an unpinned world is a warning")
    {
        world_of(run).world.manifest_hash.reset();
        const diagnostic d = only(validate(run), "world.world.manifest_hash");
        CHECK(d.severity == diagnostic_severity::warning);
        CHECK(d.message == "isn't pinned; the World's pack is 5b1e00000000009d");
    }
    SECTION("a frame window past the last frame")
    {
        std::get<frame_window>(world_of(run).window).end = 11'518;
        const diagnostic d = only(validate(run), "world.window.frames.end");
        CHECK(d.message == "frame 11518 is past the main drive's last frame 11517");
        std::get<frame_window>(world_of(run).window).end = 11'517;
        CHECK(validate(run).empty());

        // Without a frame count, a frame window isn't checked
        std::get<frame_window>(world_of(run).window).end = 20'000;
        world_catalogue catalogue = make_world_catalogue();
        catalogue.worlds[0].frame_count.reset();
        CHECK(validate(run, catalogue).empty());
    }
    SECTION("a time window past the recorded time")
    {
        world_of(run).window = time_window{ 25s, 1'201s };
        const diagnostic d = only(validate(run), "world.window.end");
        CHECK(d.message == "1201s is past the end of the recorded time (1200s)");
        world_of(run).window = time_window{ 25s, 1'200s };
        CHECK(validate(run).empty());
    }
    SECTION("an unknown pack route")
    {
        world_of(run).routes[0] = pack_route{ "night_drive" };
        world_of(run).spawns[0].placement = route_spawn{ "night_drive", 0.0 };
        const diagnostic d = only(validate(run), "world.routes[0].name");
        CHECK(d.message == "'night_drive' isn't a route of the world (recorded_drive)");
        CHECK(d.location->line == 5);
    }
    SECTION("drawn routes aren't the pack's")
    {
        CHECK(std::holds_alternative<drawn_route>(world_of(run).routes[1]));
        CHECK(validate(run).empty());
    }
}

TEST_CASE("run files catalogue: sensors", "[simulation][unit]")
{
    run_files run = make_run();

    SECTION("an unknown sensor model")
    {
        host_of(run).sensors[0].model = "solid_state";
        const diagnostic d = only(validate(run), "host-a.sensors[0].model");
        CHECK(d.severity == diagnostic_severity::error);
        CHECK(d.message == "'solid_state' isn't a sensor model of the World (raycast_mesh)");
        REQUIRE(d.location.has_value());
        CHECK(d.location->file == "host.yaml");
        CHECK(d.location->line == 7);
    }
    SECTION("a model of another kind")
    {
        host_of(run).sensors[1].model = "raycast_mesh";
        host_of(run).sensors[1].parameters.clear();
        const diagnostic d = only(validate(run), "host-a.sensors[1].model");
        CHECK(d.message == "'raycast_mesh' is a lidar model, not a gnss_imu one");
    }
    SECTION("a pose binding the model doesn't serve")
    {
        host_of(run).sensors[1].binding = pose_binding::world;
        const diagnostic d = only(validate(run), "host-a.sensors[1].pose_binding");
        CHECK(d.message == "'ideal_gnss_imu' doesn't serve the world binding (vehicle)");
    }
    SECTION("a camera on a world without textures")
    {
        sensor_entry camera;
        camera.name = "front";
        camera.kind = sensor_kind::camera;
        camera.model = "rasterized_camera";
        host_of(run).sensors.push_back(camera);
        CHECK(validate(run).empty());

        world_catalogue catalogue = make_world_catalogue();
        std::erase(catalogue.worlds[0].capabilities, world_capability::textures);
        const diagnostic d = only(validate(run, catalogue), "host-a.sensors[2].model");
        CHECK(d.severity == diagnostic_severity::error);
        CHECK(d.message == "'rasterized_camera' needs textures and the world 'kitti360_0000' has none");
    }
    SECTION("lidar intensity on a world without reflectivity is a warning")
    {
        world_catalogue catalogue = make_world_catalogue();
        std::erase(catalogue.worlds[0].capabilities, world_capability::reflectivity);
        const diagnostic d = only(validate(run, catalogue), "host-a.sensors[0].kind_parameters.channels");
        CHECK(d.severity == diagnostic_severity::warning);
        CHECK(d.message == "the world 'kitti360_0000' has no reflectivity: the intensity channel won't be delivered");

        host_of(run).sensors[0].lidar->channels = std::vector<std::string>{ "ring" };
        CHECK(validate(run, catalogue).empty());
    }
    SECTION("a parameter against the model's schema")
    {
        host_of(run).sensors[0].parameters = "preset: hdl32e\nmax_range: 500\nbeams: 64\n";
        const std::vector<diagnostic> diagnostics = validate(run);
        INFO(all_messages(diagnostics));
        REQUIRE(diagnostics.size() == 3);
        CHECK(diagnostics[0].path == "host-a.sensors[0].parameters.preset");
        CHECK(diagnostics[0].severity == diagnostic_severity::error);
        CHECK(diagnostics[1].path == "host-a.sensors[0].parameters.max_range");
        CHECK(diagnostics[1].severity == diagnostic_severity::error);
        CHECK(diagnostics[2].path == "host-a.sensors[0].parameters.beams");
        CHECK(diagnostics[2].severity == diagnostic_severity::warning);
        for (const diagnostic& d : diagnostics)
        {
            REQUIRE(d.location.has_value());
            CHECK(d.location->file == "host.yaml");
        }
    }
    SECTION("a schema that didn't parse")
    {
        world_catalogue catalogue = make_world_catalogue();
        catalogue.sensor_models[0].schema = {};
        catalogue.sensor_models[0].schema_error = "preset.default: 'x' isn't one of the values";
        const diagnostic d = only(validate(run, catalogue), "host-a.sensors[0].parameters");
        CHECK(d.severity == diagnostic_severity::warning);
        CHECK(
            d.message ==
            "aren't checked: the schema of 'raycast_mesh' doesn't parse (preset.default: 'x' isn't one of the values)");
    }
    SECTION("an unknown world still checks the models, not the content")
    {
        world_of(run).world.id = "elsewhere";
        world_catalogue catalogue = make_world_catalogue();
        std::erase(catalogue.worlds[0].capabilities, world_capability::reflectivity);
        host_of(run).sensors[1].model = "ideal_gnss";
        const std::vector<diagnostic> diagnostics = validate(run, catalogue);
        INFO(all_messages(diagnostics));
        REQUIRE(diagnostics.size() == 2);
        CHECK(diagnostics[0].path == "world.world.id");
        CHECK(diagnostics[1].path == "host-a.sensors[1].model");
    }
}

TEST_CASE("run files catalogue: the driving model", "[simulation][unit]")
{
    run_files run = make_run();

    SECTION("an unknown driving model")
    {
        host_of(run).model.name = "lane_keeper";
        const diagnostic d = only(validate(run), "host-a.model.name");
        CHECK(d.severity == diagnostic_severity::error);
        CHECK(
            d.message ==
            "'lane_keeper' isn't a model of the host 'driver-1' (example_lane_follower, recorded_trajectory)");
        REQUIRE(d.location.has_value());
        CHECK(d.location->line == 13);
    }
    SECTION("a parameter out of range")
    {
        host_of(run).model.parameters = "target_speed: 45\nobjects: ideal_objects\n";
        const diagnostic d = only(validate(run), "host-a.model.parameters.target_speed");
        CHECK(d.severity == diagnostic_severity::error);
        CHECK(d.message.find("45") != std::string::npos);
        REQUIRE(d.location.has_value());
        CHECK(d.location->file == "host.yaml");
        CHECK(d.location->line >= 13);
    }
    SECTION("a model without a schema takes no parameters")
    {
        host_of(run).model.name = "recorded_trajectory";
        const std::vector<diagnostic> diagnostics = validate(run);
        INFO(all_messages(diagnostics));
        REQUIRE(diagnostics.size() == 2);
        CHECK(diagnostics[0].path == "host-a.model.parameters.target_speed");
        CHECK(diagnostics[0].severity == diagnostic_severity::warning);
        CHECK(diagnostics[1].path == "host-a.model.parameters.objects");
    }
    SECTION("a schema that didn't parse")
    {
        std::vector<host_catalogue> hosts = make_host_catalogues();
        hosts[0].models[0].schema = {};
        hosts[0].models[0].schema_error = "avis_parameters: missing";
        const diagnostic d = only(validate(run, make_world_catalogue(), hosts), "host-a.model.parameters");
        CHECK(d.severity == diagnostic_severity::warning);
    }
}

TEST_CASE("run files catalogue: a file that didn't parse isn't checked", "[simulation][unit]")
{
    run_files run = make_run();
    world_of(run).world.id = "elsewhere";
    host_of(run).model.name = "lane_keeper";

    run_files no_world = run;
    no_world.world_file->parsed.value.reset();
    CHECK(only(validate(no_world), "host-a.model.name").severity == diagnostic_severity::error);

    run_files no_host = run;
    no_host.hosts[0].setup.parsed.value.reset();
    only(validate(no_host), "world.world.id");

    run_files no_scenario = run;
    no_scenario.scenario_file.parsed.value.reset();
    CHECK(validate(no_scenario).empty());
}

TEST_CASE("run files catalogue: frame and time helpers invert each other", "[simulation][unit]")
{
    const recorded_time_range recorded{ 1'369'730'762'783'950'352ns, 1'369'730'762'783'950'352ns + 1'200s };
    constexpr std::uint64_t frame_count = 11'518;
    const auto interval = recorded.length() / (frame_count - 1);

    CHECK(approximate_time_of_frame(recorded, frame_count, 0) == 0ns);
    CHECK(approximate_time_of_frame(recorded, frame_count, frame_count - 1) == 1'200s);
    CHECK(nearest_frame_for_time(recorded, frame_count, 0ns) == 0);
    CHECK(nearest_frame_for_time(recorded, frame_count, 1'200s) == frame_count - 1);

    for (std::uint64_t frame = 0; frame < frame_count; frame += 37)
    {
        const simulation_duration time = approximate_time_of_frame(recorded, frame_count, frame);
        CHECK(nearest_frame_for_time(recorded, frame_count, time) == frame);
        // Times within half a frame map to that frame
        CHECK(nearest_frame_for_time(recorded, frame_count, time + interval / 3) == frame);
        if (frame > 0)
        {
            CHECK(nearest_frame_for_time(recorded, frame_count, time - interval / 3) == frame);
        }
    }
    for (simulation_duration time = 0s; time <= 1'200s; time += 7'919ms)
    {
        const std::uint64_t frame = nearest_frame_for_time(recorded, frame_count, time);
        const simulation_duration back = approximate_time_of_frame(recorded, frame_count, frame);
        CHECK(std::chrono::abs(back - time) <= interval / 2 + 1ns);
    }

    // Clamped to the timeline, and degenerate timelines
    CHECK(nearest_frame_for_time(recorded, frame_count, -5s) == 0);
    CHECK(nearest_frame_for_time(recorded, frame_count, 5'000s) == frame_count - 1);
    CHECK(approximate_time_of_frame(recorded, 1, 0) == 0ns);
    CHECK(nearest_frame_for_time(recorded, 1, 10s) == 0);
    CHECK(nearest_frame_for_time(recorded, 0, 10s) == 0);
}
