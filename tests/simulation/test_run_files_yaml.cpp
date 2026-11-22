// Loading run files from YAML (docs/tasks/15-scenario.md §15.3)

#include "helpers/runtime_fixture.h"

#include "avis/simulation/run_files_yaml.h"
#include "avis/threading/parallel_helpers.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <variant>

using namespace avis;
using namespace avis::simulation;
using namespace std::chrono_literals;

namespace
{
    // 04 §2.2's example, with real hashes
    constexpr std::string_view scenario_example =
        R"(avis_scenario: 2                         # schema version (required)
name: "Drive 0000 – lane follower"
description: >
  Lane follower on the recorded route, objects from ideal_objects.

simulation:
  timestep: 20ms
  random_seed: 42
  duration: recorded
  time_scale: 1.0

world: { setup: ../worlds/kitti360_0000.yaml, hash: 3f9c0000000000a1 }

hosts:
  - id: host-a
    setup: ../hosts/lane_follower.yaml
    hash: 77d000000000005e
    spawn: start
    route: recorded_drive
    visibility_group: shared

visualization:
  lidar:
    color_mode: intensity
    point_size: 0.05
  environment:
    sun: world
    sky: procedural
  camera:
    mode: follow
    follow: { target: host-a, offset: [-8.0, 0.0, 3.0], lag: 0.3s }
  layers: { host-a: [planner/candidates, perception/clusters] }
  plots:  [ { signals: [host-a/control.steering, host-a/planner.cost] } ]
  pause_on: [contact_start, left_drivable, host_fault]
)";

    // 04 §2.3's example
    constexpr std::string_view world_setup_example = R"(avis_world_setup: 1
name: "KITTI-360 drive 0000, frames 250–1450"
world: { id: kitti360_2013_05_28_drive_0000, manifest_hash: 5b1e00000000009d }
window: { frames: { start: 250, end: 1450 } }
actors:
  recorded: true
  stationary: keep
  added:
    - { class: car, pose: { position: [12.0, -3.5, 0.0], yaw: 90deg }, extent: [4.4, 1.8, 1.5] }
routes:
  - { name: recorded_drive }
  - { name: detour, points: [[0, 0], [40, 0], [40, 30]], speed_hints: [8, 5, 5] }
spawns:
  - { name: start, on_route: recorded_drive, at: 0m }
  - { name: junction, pose: { position: [85.2, 14.0], yaw: 180deg } }
run_anchor: auto
active_radius: auto
)";

    // 04 §2.4's example
    constexpr std::string_view host_setup_example = R"(avis_host_setup: 1
name: "Lane follower, roof lidar"
vehicle:
  contact_mesh:  { file: ../vehicles/compact_car_contact.glb, hash: 9b210000000000c4 }
  display_model: { file: ../vehicles/compact_car.glb, hash: 51ae000000000007 }
sensors:
  - { name: roof_lidar, kind: lidar,    model: raycast_mesh,   mount: [0.8, 0, 1.73, 0, 0, 0],
      parameters: { preset: hdl64e } }
  - { name: gnss,       kind: gnss_imu, model: ideal_gnss_imu, rate_hz: 50 }
model:
  name: example_lane_follower
  parameters: { target_speed: 8.0, objects: ideal_objects }
privileged: { ideal_objects: true, world_geometry: true }
actuation_delay: 0
)";

    std::string replace(std::string text, const std::string_view from, const std::string_view to)
    {
        const std::size_t at = text.find(from);
        REQUIRE(at != std::string::npos);
        text.replace(at, from.size(), to);
        return text;
    }

    const diagnostic* find_path(const std::vector<diagnostic>& diagnostics, const std::string_view path)
    {
        const auto found = std::ranges::find_if(diagnostics, [&](const diagnostic& d) { return d.path == path; });
        return found == diagnostics.end() ? nullptr : &*found;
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

    const std::filesystem::path runs_directory{ AVIS_TEST_RUNS_DIRECTORY };
} // namespace

TEST_CASE("run files yaml: 04's scenario example parses field by field", "[simulation][unit]")
{
    const load_result<scenario> loaded = parse_scenario(scenario_example, "drive.avis.yaml");
    INFO(all_messages(loaded.diagnostics));
    REQUIRE(loaded.ok());
    CHECK(loaded.diagnostics.empty());
    CHECK(loaded.had_comments);

    const scenario& s = *loaded.value;
    CHECK(s.name == "Drive 0000 – lane follower");
    CHECK(s.description == "Lane follower on the recorded route, objects from ideal_objects.\n");
    CHECK(s.simulation.timestep == 20ms);
    CHECK(s.simulation.random_seed == 42);
    CHECK(std::holds_alternative<recorded_duration>(s.simulation.duration));
    CHECK(s.simulation.time_scale == 1.0);
    CHECK(s.world == file_reference{ "../worlds/kitti360_0000.yaml", 0x3f9c0000000000a1ULL });

    REQUIRE(s.hosts.size() == 1);
    const host_entry& host = s.hosts[0];
    CHECK(host.id == "host-a");
    CHECK(host.setup == file_reference{ "../hosts/lane_follower.yaml", 0x77d000000000005eULL });
    CHECK(host.spawn == "start");
    CHECK(host.route == "recorded_drive");
    CHECK(host.visibility_group == "shared");

    const visualization_settings& v = s.visualization;
    CHECK(v.lidar.color_mode == lidar_color_mode::intensity);
    CHECK(v.lidar.point_size == 0.05);
    CHECK(std::holds_alternative<world_sun>(v.environment.sun));
    CHECK(v.environment.sky == "procedural");
    CHECK(v.camera.mode == camera_mode::follow);
    CHECK(v.camera.follow.target == "host-a");
    CHECK(v.camera.follow.offset == std::array{ -8.0, 0.0, 3.0 });
    CHECK(v.camera.follow.lag == 300ms);
    REQUIRE(v.layers.contains("host-a"));
    CHECK(v.layers.at("host-a") == std::vector<std::string>{ "planner/candidates", "perception/clusters" });
    REQUIRE(v.plots.size() == 1);
    CHECK(v.plots[0].signals == std::vector<std::string>{ "host-a/control.steering", "host-a/planner.cost" });
    CHECK(v.pause_on == std::vector<std::string>{ "contact_start", "left_drivable", "host_fault" });

    // Locations are recorded per path, counted from 1
    const std::optional<source_location> spawn = locate(loaded.locations, "hosts[0].spawn");
    REQUIRE(spawn.has_value());
    CHECK(*spawn == source_location{ "drive.avis.yaml", 18, 12 });
}

TEST_CASE("run files yaml: the scenario's variant forms", "[simulation][unit]")
{
    std::string text = replace(std::string{ scenario_example }, "duration: recorded", "duration: 120s");
    text = replace(std::move(text), "sun: world", "sun: { azimuth: 135deg, elevation: 0.5rad, illuminance: 80000 }");
    const load_result<scenario> loaded = parse_scenario(text, "drive.avis.yaml");
    INFO(all_messages(loaded.diagnostics));
    REQUIRE(loaded.ok());
    CHECK(std::get<simulation_duration>(loaded.value->simulation.duration) == 120s);
    const auto& sun = std::get<sun_override>(loaded.value->visualization.environment.sun);
    CHECK(sun.azimuth == angle::from_degrees(135.0));
    CHECK(sun.elevation == angle::from_radians(0.5));
    CHECK(sun.illuminance == 80000.0);

    // A missing visualization gives the defaults; an empty pause_on replaces the configured list
    const std::string minimal = R"(avis_scenario: 2
simulation: {}
world: { setup: w.yaml }
hosts: []
)";
    const load_result<scenario> bare = parse_scenario(minimal, "minimal.avis.yaml");
    INFO(all_messages(bare.diagnostics));
    REQUIRE(bare.ok());
    CHECK(bare.value->visualization == visualization_settings{});
    CHECK_FALSE(bare.value->world.hash.has_value());
    CHECK_FALSE(bare.had_comments);

    const load_result<scenario> empty_pause = parse_scenario(minimal + "visualization: { pause_on: [] }\n", "m");
    REQUIRE(empty_pause.ok());
    CHECK(empty_pause.value->visualization.pause_on == std::vector<std::string>{});
}

TEST_CASE("run files yaml: 04's world setup example parses field by field", "[simulation][unit]")
{
    const load_result<world_setup> loaded = parse_world_setup(world_setup_example, "worlds/kitti360_0000.yaml");
    INFO(all_messages(loaded.diagnostics));
    REQUIRE(loaded.ok());
    CHECK(loaded.diagnostics.empty());

    const world_setup& w = *loaded.value;
    CHECK(w.name == "KITTI-360 drive 0000, frames 250–1450");
    CHECK(w.world.id == "kitti360_2013_05_28_drive_0000");
    CHECK(w.world.manifest_hash == 0x5b1e00000000009dULL);
    CHECK(std::get<frame_window>(w.window) == frame_window{ 250, 1450 });
    CHECK(w.actors.recorded);
    CHECK(w.actors.stationary == stationary_actors::keep);
    REQUIRE(w.actors.added.size() == 1);
    CHECK(
        w.actors.added[0] ==
        added_actor{ "car", setup_pose{ 12.0, -3.5, 0.0, angle::from_degrees(90.0) }, { 4.4, 1.8, 1.5 } });

    REQUIRE(w.routes.size() == 2);
    CHECK(std::get<pack_route>(w.routes[0]).name == "recorded_drive");
    const auto& detour = std::get<drawn_route>(w.routes[1]);
    CHECK(detour.name == "detour");
    CHECK(detour.points == std::vector<std::array<double, 2>>{ { 0, 0 }, { 40, 0 }, { 40, 30 } });
    CHECK(detour.speed_hints == std::vector<double>{ 8, 5, 5 });

    REQUIRE(w.spawns.size() == 2);
    CHECK(w.spawns[0].name == "start");
    CHECK(std::get<route_spawn>(w.spawns[0].placement) == route_spawn{ "recorded_drive", 0.0 });
    CHECK(w.spawns[1].name == "junction");
    const setup_pose& junction = std::get<pose_spawn>(w.spawns[1].placement).pose;
    CHECK(junction == setup_pose{ 85.2, 14.0, std::nullopt, angle::from_degrees(180.0) });

    CHECK(std::holds_alternative<automatic>(w.run_anchor));
    CHECK(std::holds_alternative<automatic>(w.active_radius));
}

TEST_CASE("run files yaml: the world setup's variant forms", "[simulation][unit]")
{
    std::string text = replace(
        std::string{ world_setup_example },
        "window: { frames: { start: 250, end: 1450 } }",
        "window: { start: 25s, end: 145s }");
    text = replace(std::move(text), "run_anchor: auto", "run_anchor: 16/34311/22477");
    text = replace(std::move(text), "active_radius: auto", "active_radius: 250m");
    const load_result<world_setup> loaded = parse_world_setup(text, "w.yaml");
    INFO(all_messages(loaded.diagnostics));
    REQUIRE(loaded.ok());
    CHECK(std::get<time_window>(loaded.value->window) == time_window{ 25s, 145s });
    CHECK(std::get<cell_xyz>(loaded.value->run_anchor) == cell_xyz{ 16, 34311, 22477 });
    CHECK(std::get<double>(loaded.value->active_radius) == 250.0);
}

TEST_CASE("run files yaml: 04's host setup example parses field by field", "[simulation][unit]")
{
    const load_result<host_setup> loaded = parse_host_setup(host_setup_example, "hosts/lane_follower.yaml", "host-a");
    INFO(all_messages(loaded.diagnostics));
    REQUIRE(loaded.ok());
    CHECK(loaded.diagnostics.empty());

    const host_setup& h = *loaded.value;
    CHECK(h.name == "Lane follower, roof lidar");
    CHECK(h.vehicle.contact_mesh == file_reference{ "../vehicles/compact_car_contact.glb", 0x9b210000000000c4ULL });
    CHECK(h.vehicle.display_model == file_reference{ "../vehicles/compact_car.glb", 0x51ae000000000007ULL });

    REQUIRE(h.sensors.size() == 2);
    const sensor_entry& lidar = h.sensors[0];
    CHECK(lidar.name == "roof_lidar");
    CHECK(lidar.kind == sensor_kind::lidar);
    CHECK(lidar.model == "raycast_mesh");
    CHECK(lidar.binding == pose_binding::vehicle);
    CHECK(lidar.mount.position == std::array{ 0.8, 0.0, 1.73 });
    CHECK(lidar.mount.rotation == std::array<angle, 3>{});
    CHECK_FALSE(lidar.rate_hz.has_value());
    CHECK(lidar.parameters.find("preset: hdl64e") != std::string::npos);

    const sensor_entry& gnss = h.sensors[1];
    CHECK(gnss.kind == sensor_kind::gnss_imu);
    CHECK(gnss.rate_hz == 50.0);
    CHECK(gnss.parameters.empty());

    CHECK(h.model.name == "example_lane_follower");
    CHECK(h.model.parameters.find("target_speed: 8.0") != std::string::npos);
    CHECK(h.model.parameters.find("objects: ideal_objects") != std::string::npos);
    CHECK(h.privileged == privileged_settings{ true, true });
    CHECK(h.actuation_delay == 0);
}

TEST_CASE("run files yaml: sensors' kind parameters, binding and phase", "[simulation][unit]")
{
    const std::string text = R"(avis_host_setup: 1
vehicle: { contact_mesh: { file: c.glb } }
model: { name: m }
sensors:
  - name: front
    kind: camera
    model: rasterized_camera
    pose_binding: world
    mount: [1m, -0.5m, 2, 0, 5deg, -90deg]
    phase_ns: 10000000
    kind_parameters: { width: 1408, height: 376, encoding: qoi, max_distance: 300m, see_own_vehicle: true,
                       calibration: { model: pinhole, fx: 552.5 } }
  - name: roof
    kind: lidar
    model: raycast_mesh
    kind_parameters: { encoding: float32, channels: [intensity, ring] }
)";
    const load_result<host_setup> loaded = parse_host_setup(text, "h.yaml");
    INFO(all_messages(loaded.diagnostics));
    REQUIRE(loaded.ok());

    const sensor_entry& camera = loaded.value->sensors[0];
    CHECK(camera.binding == pose_binding::world);
    CHECK(camera.mount.position == std::array{ 1.0, -0.5, 2.0 });
    CHECK(
        camera.mount.rotation ==
        std::array{ angle::from_radians(0.0), angle::from_degrees(5.0), angle::from_degrees(-90.0) });
    CHECK(camera.phase == 10ms);
    REQUIRE(camera.camera.has_value());
    CHECK_FALSE(camera.lidar.has_value());
    CHECK(camera.camera->width == 1408u);
    CHECK(camera.camera->height == 376u);
    CHECK(camera.camera->encoding == "qoi");
    CHECK_FALSE(camera.camera->format.has_value());
    CHECK(camera.camera->max_distance == 300.0);
    CHECK(camera.camera->see_own_vehicle == true);
    REQUIRE(camera.camera->calibration.has_value());
    CHECK(camera.camera->calibration->find("fx: 552.5") != std::string::npos);

    const sensor_entry& lidar = loaded.value->sensors[1];
    REQUIRE(lidar.lidar.has_value());
    CHECK(lidar.lidar->encoding == "float32");
    CHECK(lidar.lidar->channels == std::vector<std::string>{ "intensity", "ring" });
    CHECK_FALSE(lidar.lidar->see_own_vehicle.has_value());

    // A gnss_imu sensor has none
    const std::string gnss = replace(text, "kind: lidar", "kind: gnss_imu");
    const load_result<host_setup> refused = parse_host_setup(gnss, "h.yaml", "host-a");
    CHECK_FALSE(refused.ok());
    CHECK(find_path(refused.diagnostics, "host-a.sensors[1].kind_parameters") != nullptr);
}

TEST_CASE("run files yaml: type keys and versions", "[simulation][unit]")
{
    SECTION("another file's type key")
    {
        const load_result<scenario> loaded = parse_scenario(world_setup_example, "w.yaml");
        CHECK_FALSE(loaded.ok());
        REQUIRE(loaded.diagnostics.size() == 1);
        const diagnostic& d = loaded.diagnostics[0];
        CHECK(d.severity == diagnostic_severity::error);
        CHECK(d.path == "avis_world_setup");
        CHECK(d.message.find("this is a world setup") != std::string::npos);
        CHECK(d.location == source_location{ "w.yaml", 1, 1 });
    }
    SECTION("an iteration-1 scenario is refused")
    {
        const load_result<scenario> loaded = parse_scenario("name: old\navis_scenario: 1\n", "old.avis.yaml");
        CHECK_FALSE(loaded.ok());
        REQUIRE(loaded.diagnostics.size() == 1);
        CHECK(loaded.diagnostics[0].path == "avis_scenario");
        CHECK(loaded.diagnostics[0].message.find("iteration-1 scenarios aren't converted") != std::string::npos);
        CHECK(loaded.diagnostics[0].location == source_location{ "old.avis.yaml", 2, 16 });
    }
    SECTION("an unknown version")
    {
        const load_result<host_setup> loaded = parse_host_setup("avis_host_setup: 7\n", "h.yaml");
        CHECK_FALSE(loaded.ok());
        REQUIRE(loaded.diagnostics.size() == 1);
        CHECK(loaded.diagnostics[0].path == "host.avis_host_setup");
        CHECK(loaded.diagnostics[0].message.find("version 7 isn't known") != std::string::npos);
    }
    SECTION("no type key, an empty file, not a map")
    {
        CHECK_FALSE(parse_world_setup("name: x\n", "w.yaml").ok());
        const load_result<world_setup> empty = parse_world_setup("", "w.yaml");
        REQUIRE(empty.diagnostics.size() == 1);
        CHECK(empty.diagnostics[0].message.find("the file is empty") != std::string::npos);
        CHECK_FALSE(parse_world_setup("- a\n- b\n", "w.yaml").ok());
    }
}

TEST_CASE("run files yaml: errors have a path, a line and a column", "[simulation][unit]")
{
    SECTION("a missing section")
    {
        const std::string text = "avis_scenario: 2\nworld: { setup: w.yaml }\nhosts: []\n";
        const load_result<scenario> loaded = parse_scenario(text, "s.avis.yaml");
        CHECK_FALSE(loaded.ok());
        const diagnostic* d = find_path(loaded.diagnostics, "simulation");
        REQUIRE(d != nullptr);
        CHECK(d->message == "is missing");
        CHECK(d->location == source_location{ "s.avis.yaml", 1, 1 });
    }
    SECTION("a wrong type")
    {
        const std::string text = replace(std::string{ scenario_example }, "random_seed: 42", "random_seed: [4, 2]");
        const load_result<scenario> loaded = parse_scenario(text, "s.avis.yaml");
        CHECK_FALSE(loaded.ok());
        const diagnostic* d = find_path(loaded.diagnostics, "simulation.random_seed");
        REQUIRE(d != nullptr);
        CHECK(d->severity == diagnostic_severity::error);
        CHECK(d->location == source_location{ "s.avis.yaml", 8, 16 });
        CHECK(format_diagnostic(*d).starts_with("s.avis.yaml:8:16: simulation.random_seed: "));
    }
    SECTION("a bad literal names the text")
    {
        const std::string text = replace(std::string{ world_setup_example }, "at: 0m", "at: 3km");
        const load_result<world_setup> loaded = parse_world_setup(text, "w.yaml");
        CHECK_FALSE(loaded.ok());
        const diagnostic* d = find_path(loaded.diagnostics, "world.spawns[0].at");
        REQUIRE(d != nullptr);
        CHECK(d->message.find("'3km'") != std::string::npos);
        CHECK(d->location.has_value());
    }
    SECTION("a YAML syntax error stops the file")
    {
        const load_result<host_setup> loaded =
            parse_host_setup("avis_host_setup: 1\nmodel: { name: m\nvehicle: x\n", "h.yaml");
        CHECK_FALSE(loaded.ok());
        REQUIRE(loaded.diagnostics.size() == 1);
        CHECK(loaded.diagnostics[0].message.starts_with("YAML syntax error"));
        REQUIRE(loaded.diagnostics[0].location.has_value());
        CHECK(loaded.diagnostics[0].location->line >= 2);
    }
    SECTION("several problems in one file are all reported")
    {
        std::string text = replace(std::string{ host_setup_example }, "kind: lidar", "kind: radar");
        text = replace(std::move(text), "actuation_delay: 0", "actuation_delay: -1");
        text = replace(std::move(text), "world_geometry: true", "world_geometry: maybe");
        const load_result<host_setup> loaded = parse_host_setup(text, "h.yaml", "host-a");
        CHECK_FALSE(loaded.ok());
        CHECK(count(loaded.diagnostics, diagnostic_severity::error) == 3);
        CHECK(find_path(loaded.diagnostics, "host-a.sensors[0].kind") != nullptr);
        CHECK(find_path(loaded.diagnostics, "host-a.actuation_delay") != nullptr);
        CHECK(find_path(loaded.diagnostics, "host-a.privileged.world_geometry") != nullptr);
        CHECK(
            find_path(loaded.diagnostics, "host-a.sensors[0].kind")->message.find("camera, lidar, gnss_imu") !=
            std::string::npos);
    }
    SECTION("spawns need one placement")
    {
        const std::string text = replace(
            std::string{ world_setup_example }, "{ name: start, on_route: recorded_drive, at: 0m }", "{ name: start }");
        const load_result<world_setup> loaded = parse_world_setup(text, "w.yaml");
        CHECK_FALSE(loaded.ok());
        CHECK(find_path(loaded.diagnostics, "world.spawns[0]") != nullptr);
    }
}

TEST_CASE("run files yaml: unknown keys are warnings and are kept", "[simulation][unit]")
{
    std::string text =
        replace(std::string{ scenario_example }, "  sky: procedural", "  sky: procedural\n    fog: { density: 0.1 }");
    text += "future_section: [1, 2]\n";
    const load_result<scenario> loaded = parse_scenario(text, "s.avis.yaml");
    INFO(all_messages(loaded.diagnostics));
    REQUIRE(loaded.ok());
    CHECK(count(loaded.diagnostics, diagnostic_severity::warning) == 2);
    const diagnostic* fog = find_path(loaded.diagnostics, "visualization.environment.fog");
    REQUIRE(fog != nullptr);
    CHECK(fog->severity == diagnostic_severity::warning);
    CHECK(fog->location.has_value());

    const std::vector<unknown_key>& kept = loaded.value->unknown_keys;
    REQUIRE(kept.size() == 2);
    CHECK(kept[0].path == "visualization.environment.fog");
    CHECK(kept[0].yaml.find("density: 0.1") != std::string::npos);
    CHECK(kept[1].path == "future_section");

    // In a setup, the kept path has no role prefix
    const load_result<host_setup> host =
        parse_host_setup(std::string{ host_setup_example } + "dynamics: none\n", "h.yaml", "host-a");
    REQUIRE(host.ok());
    REQUIRE(host.value->unknown_keys.size() == 1);
    CHECK(host.value->unknown_keys[0].path == "dynamics");
    CHECK(find_path(host.diagnostics, "host-a.dynamics") != nullptr);
}

TEST_CASE("run files yaml: a bare angle is radians with a warning", "[simulation][unit]")
{
    const std::string text = replace(std::string{ world_setup_example }, "yaw: 180deg", "yaw: 3.14");
    const load_result<world_setup> loaded = parse_world_setup(text, "w.yaml");
    REQUIRE(loaded.ok());
    const diagnostic* d = find_path(loaded.diagnostics, "world.spawns[1].pose.yaw");
    REQUIRE(d != nullptr);
    CHECK(d->severity == diagnostic_severity::warning);
    CHECK(std::get<pose_spawn>(loaded.value->spawns[1].placement).pose.yaw == angle::from_radians(3.14));
}

TEST_CASE("run files yaml: detect_run_file_kind reads the type key", "[simulation][unit]")
{
    CHECK(detect_run_file_kind(scenario_example) == run_file_header{ run_file_kind::scenario, 2 });
    CHECK(detect_run_file_kind(world_setup_example) == run_file_header{ run_file_kind::world_setup, 1 });
    CHECK(
        detect_run_file_kind("# comment\n\n---\navis_host_setup: 1   # v1\n") ==
        run_file_header{ run_file_kind::host_setup, 1 });
    CHECK(detect_run_file_kind("avis_scenario: 1\n") == run_file_header{ run_file_kind::scenario, 1 });
    CHECK_FALSE(detect_run_file_kind("name: x\navis_scenario: 2\n").has_value());
    CHECK_FALSE(detect_run_file_kind("avis_scenario: two\n").has_value());
    CHECK_FALSE(detect_run_file_kind("").has_value());
}

TEST_CASE("run files yaml: locate falls back to the nearest parent", "[simulation][unit]")
{
    const path_locations locations{ { "hosts[0]", source_location{ "s", 5, 3 } },
                                    { "hosts", source_location{ "s", 4, 1 } } };
    CHECK(locate(locations, "hosts[0]") == source_location{ "s", 5, 3 });
    CHECK(locate(locations, "hosts[0].spawn") == source_location{ "s", 5, 3 });
    CHECK(locate(locations, "hosts[1].setup") == source_location{ "s", 4, 1 });
    CHECK_FALSE(locate(locations, "world.setup").has_value());
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture, "run files yaml: load_run reads a run with relative paths", "[simulation]")
{
    const std::filesystem::path scenario_path = runs_directory / "scenarios" / "lane_follower.avis.yaml";
    const result<run_files> loaded = threading::sync_wait_result(load_run(scenario_path));
    REQUIRE(loaded.has_value());
    INFO(all_messages(loaded->diagnostics));
    CHECK_FALSE(has_errors(loaded->diagnostics));

    CHECK(loaded->scenario_file.read);
    REQUIRE(loaded->scenario_file.parsed.ok());
    CHECK(loaded->scenario_file.parsed.had_comments);
    CHECK(loaded->scenario_file.parsed.value->name == "Fixture: lane follower");

    REQUIRE(loaded->world_file.has_value());
    CHECK(loaded->world_file->path == (runs_directory / "worlds" / "small.yaml").lexically_normal());
    REQUIRE(loaded->world_file->parsed.ok());
    CHECK(loaded->world_file->parsed.value->world.id == "synthetic_small");

    REQUIRE(loaded->hosts.size() == 1);
    const loaded_host& host = loaded->hosts[0];
    CHECK(host.id == "host-a");
    REQUIRE(host.setup.parsed.ok());
    CHECK(host.setup.parsed.value->model.name == "example_lane_follower");
    CHECK(host.contact_mesh.read);
    CHECK(host.contact_mesh.path == (runs_directory / "vehicles" / "contact.glb").lexically_normal());
    CHECK(
        std::string(reinterpret_cast<const char*>(host.contact_mesh.bytes.data()), host.contact_mesh.bytes.size()) ==
        "contact mesh bytes");
    REQUIRE(host.display_model.has_value());
    CHECK(host.display_model->read);
    CHECK(host.display_model->bytes.size() == std::string_view{ "display model bytes" }.size());
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture,
    "run files yaml: load_run reports a missing host setup at its reference",
    "[simulation]")
{
    const std::filesystem::path scenario_path = runs_directory / "scenarios" / "missing_host.avis.yaml";
    const result<run_files> loaded = threading::sync_wait_result(load_run(scenario_path));
    REQUIRE(loaded.has_value());

    const diagnostic* d = find_path(loaded->diagnostics, "hosts[0].setup");
    REQUIRE(d != nullptr);
    CHECK(d->severity == diagnostic_severity::error);
    CHECK(d->message.find("no_such_host.yaml") != std::string::npos);
    REQUIRE(d->location.has_value());
    CHECK(d->location->line == 6);

    // The rest of the run still loads
    REQUIRE(loaded->world_file.has_value());
    CHECK(loaded->world_file->parsed.ok());
    REQUIRE(loaded->hosts.size() == 1);
    CHECK_FALSE(loaded->hosts[0].setup.read);
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture, "run files yaml: load_run fails when the scenario can't be read", "[simulation]")
{
    const result<run_files> loaded = threading::sync_wait_result(load_run(runs_directory / "no_such.avis.yaml"));
    REQUIRE_FALSE(loaded.has_value());
    CHECK(loaded.error().domain == error_domain::io);
}
