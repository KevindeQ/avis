// Loading and saving run files as YAML (docs/tasks/15-scenario.md §15.3, §15.6)

#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"

#include "avis/io/file_operations.h"
#include "avis/simulation/run_file_hash.h"
#include "avis/simulation/run_files_save.h"
#include "avis/simulation/run_files_yaml.h"
#include "avis/threading/parallel_helpers.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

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

// --- Canonical saving (15.6) ---

namespace
{
    // Runs parse(format(x)) == x and the byte-for-byte check format(parse(format(x))) == format(x)
    template<typename T, typename Format, typename Parse>
    void check_round_trip(const T& value, Format format, Parse parse)
    {
        const std::string text = format(value);
        INFO(text);
        const load_result<T> parsed = parse(text);
        INFO(all_messages(parsed.diagnostics));
        REQUIRE(parsed.ok());
        CHECK(*parsed.value == value);
        CHECK(format(*parsed.value) == text);
        CHECK_FALSE(parsed.had_comments);
    }

    void check_scenario(const scenario& value)
    {
        check_round_trip(
            value, &format_scenario, [](const std::string& t) { return parse_scenario(t, "s.avis.yaml"); });
    }

    void check_world_setup(const world_setup& value)
    {
        check_round_trip(
            value, &format_world_setup, [](const std::string& t) { return parse_world_setup(t, "w.yaml"); });
    }

    void check_host_setup(const host_setup& value)
    {
        check_round_trip(value, &format_host_setup, [](const std::string& t) { return parse_host_setup(t, "h.yaml"); });
    }

    // A parameter block as the loader keeps it
    std::string parameters_of(const std::string_view block)
    {
        const load_result<host_setup> host = parse_host_setup(
            std::format(
                "avis_host_setup: 1\nvehicle: {{ contact_mesh: {{ file: c.glb }} }}\nmodel: {{ name: m, "
                "parameters: {} }}\n",
                block),
            "h.yaml");
        REQUIRE(host.ok());
        return host.value->model.parameters;
    }

    // Random valid run files, for the round trip
    class generator
    {
    public:
        explicit generator(const std::uint64_t seed) : engine_{ seed }
        {
            for (const std::string_view block : { "{ target_speed: 8.0 }",
                                                  "{ preset: hdl64e, noise: { sigma: 0.02, dropout: 0.001 } }",
                                                  "{ gains: [1, 2.5, -3], name: \"with: colon\", flag: true }",
                                                  "{ nested: { list: [{ a: 1 }, { b: [x, y] }] }, empty: [] }" })
            {
                blocks_.push_back(parameters_of(block));
            }
        }

        bool coin()
        {
            return below(2) == 0;
        }

        std::size_t below(const std::size_t n)
        {
            return std::uniform_int_distribution<std::size_t>{ 0, n - 1 }(engine_);
        }

        std::uint64_t u64()
        {
            return engine_();
        }

        double real()
        {
            switch (below(4))
            {
            case 0:
                return static_cast<double>(static_cast<int>(below(2001)) - 1000);
            case 1:
                return std::uniform_real_distribution<double>{ -1e4, 1e4 }(engine_);
            case 2:
                return std::uniform_real_distribution<double>{ -1e-3, 1e-3 }(engine_);
            default:
                return 0.0;
            }
        }

        double non_negative()
        {
            return std::abs(real());
        }

        simulation_duration duration()
        {
            switch (below(3))
            {
            case 0:
                return std::chrono::milliseconds{ below(100'000) };
            case 1:
                return simulation_duration{ static_cast<std::int64_t>(below(1'000'000'000'000'000)) };
            default:
                return std::chrono::seconds{ below(1000) };
            }
        }

        angle angle_value()
        {
            return coin() ? angle::from_degrees(real()) : angle::from_radians(real());
        }

        // Names that must be quoted or escaped to read back, and plain ones
        std::string text()
        {
            static constexpr std::array<std::string_view, 30> tricky{
                "",      "null", "~",          "True",     "a: b",      " lead", "trail ", "é – ok",  "line\nbreak",
                "#hash", "x #y", "quote\"s",   "- dash",   "[x]",       "{y}",   "*star",  "&anchor", "!bang",
                "%pct",  "@at",  "`tick",      "'single'", "tab\there", "123",   "0x1F",   "1e5",     "-",
                "?",     "yes",  "back\\slash"
            };
            if (coin())
            {
                return std::string{ tricky[below(tricky.size())] };
            }
            return id();
        }

        std::string id()
        {
            static constexpr std::string_view alphabet = "abcdefghijklmnopqrstuvwxyz0123456789_-";
            std::string value(1 + below(10), 'a');
            for (char& c : value)
            {
                c = alphabet[below(alphabet.size())];
            }
            value.front() = 'a' + static_cast<char>(below(26));
            return value;
        }

        std::vector<std::string> texts(const std::size_t most)
        {
            std::vector<std::string> values(below(most + 1));
            for (std::string& v : values)
            {
                v = text();
            }
            return values;
        }

        std::string block()
        {
            return coin() ? std::string{} : blocks_[below(blocks_.size())];
        }

        template<typename T>
        std::optional<T> maybe(const T& value)
        {
            return coin() ? std::optional<T>{ value } : std::nullopt;
        }

        // Unknown keys at some of the paths given, in that (file) order
        std::vector<unknown_key> unknown_keys(const std::initializer_list<std::string_view> sections)
        {
            static constexpr std::array<std::string_view, 5> values{
                "42", "word", "[1, 2]", "{a: 1, b: [x, y]}", "a: 1\nb: 2"
            };
            std::vector<unknown_key> keys;
            for (const std::string_view section : sections)
            {
                if (coin())
                {
                    const std::string key = std::format("extra_{}", keys.size());
                    keys.push_back(
                        unknown_key{ section.empty() ? key : std::format("{}.{}", section, key),
                                     std::string{ values[below(values.size())] } });
                }
            }
            return keys;
        }

        setup_pose pose()
        {
            return setup_pose{ real(), real(), maybe(real()), coin() ? angle{} : angle_value() };
        }

        scenario random_scenario()
        {
            scenario s;
            s.name = coin() ? text() : "";
            s.description = coin() ? text() : "";
            s.simulation.timestep = duration();
            s.simulation.random_seed = u64();
            if (coin())
            {
                s.simulation.duration = duration();
            }
            s.simulation.time_scale = real();
            s.world = file_reference{ text(), maybe(u64()) };
            for (std::size_t i = below(4); i > 0; --i)
            {
                s.hosts.push_back(
                    host_entry{ text(), { text(), maybe(u64()) }, text(), maybe(text()), coin() ? "shared" : text() });
            }
            visualization_settings& v = s.visualization;
            if (coin())
            {
                v.lidar.color_mode = static_cast<lidar_color_mode>(below(5));
                v.lidar.point_size = coin() ? 0.05 : real();
                if (coin())
                {
                    v.environment.sun = sun_override{ angle_value(), angle_value(), real() };
                }
                v.environment.sky = coin() ? "procedural" : text();
                v.camera.mode = static_cast<camera_mode>(below(2));
                v.camera.follow.target = coin() ? "" : text();
                if (coin())
                {
                    v.camera.follow.offset = { real(), real(), real() };
                }
                v.camera.follow.lag = coin() ? simulation_duration{ std::chrono::milliseconds{ 300 } } : duration();
                for (std::size_t i = below(3); i > 0; --i)
                {
                    v.layers[text()] = texts(3);
                }
                for (std::size_t i = below(3); i > 0; --i)
                {
                    v.plots.push_back(plot_settings{ texts(3) });
                }
                if (coin())
                {
                    v.pause_on = texts(3);
                }
            }
            s.unknown_keys = unknown_keys(
                { "simulation",
                  "world",
                  s.hosts.empty() ? "world" : "hosts[0]",
                  "visualization.lidar",
                  "visualization.camera.follow",
                  "" });
            return s;
        }

        world_setup random_world_setup()
        {
            world_setup w;
            w.name = coin() ? text() : "";
            w.world = pinned_world{ text(), maybe(u64()) };
            if (coin())
            {
                w.window = frame_window{ u64(), u64() };
            }
            else
            {
                w.window = time_window{ duration(), duration() };
            }
            w.actors.recorded = coin();
            w.actors.stationary = static_cast<stationary_actors>(below(2));
            for (std::size_t i = below(3); i > 0; --i)
            {
                w.actors.added.push_back(added_actor{ text(), pose(), { real(), real(), real() } });
            }
            for (std::size_t i = below(4); i > 0; --i)
            {
                if (coin())
                {
                    w.routes.emplace_back(pack_route{ text() });
                    continue;
                }
                drawn_route drawn{ .name = text() };
                for (std::size_t p = below(4); p > 0; --p)
                {
                    drawn.points.push_back({ real(), real() });
                }
                for (std::size_t h = below(3); h > 0; --h)
                {
                    drawn.speed_hints.push_back(real());
                }
                w.routes.emplace_back(std::move(drawn));
            }
            for (std::size_t i = below(4); i > 0; --i)
            {
                if (coin())
                {
                    w.spawns.push_back(spawn_point{ text(), route_spawn{ text(), non_negative() } });
                }
                else
                {
                    w.spawns.push_back(spawn_point{ text(), pose_spawn{ pose() } });
                }
            }
            if (coin())
            {
                const auto level = static_cast<std::uint8_t>(below(maximum_cell_level + 1));
                const std::uint32_t side = std::uint32_t{ 1 } << level;
                w.run_anchor =
                    cell_xyz{ level, static_cast<std::uint32_t>(below(side)), static_cast<std::uint32_t>(below(side)) };
            }
            if (coin())
            {
                w.active_radius = non_negative();
            }
            w.unknown_keys = unknown_keys({ "world", "window", "actors", "" });
            return w;
        }

        host_setup random_host_setup()
        {
            host_setup h;
            h.name = coin() ? text() : "";
            h.vehicle.contact_mesh = file_reference{ text(), maybe(u64()) };
            if (coin())
            {
                h.vehicle.display_model = file_reference{ text(), maybe(u64()) };
            }
            for (std::size_t i = below(4); i > 0; --i)
            {
                sensor_entry sensor;
                sensor.name = text();
                sensor.kind = static_cast<sensor_kind>(below(3));
                sensor.model = text();
                sensor.binding = static_cast<pose_binding>(below(2));
                if (coin())
                {
                    sensor.mount.position = { real(), real(), real() };
                    sensor.mount.rotation = { angle_value(), angle_value(), angle_value() };
                }
                sensor.rate_hz = maybe(non_negative());
                sensor.phase = coin() ? simulation_duration{} : duration();
                if (sensor.kind == sensor_kind::camera && coin())
                {
                    camera_kind_settings camera;
                    camera.width = maybe(static_cast<std::uint32_t>(u64()));
                    camera.height = maybe(static_cast<std::uint32_t>(u64()));
                    camera.format = maybe(text());
                    camera.encoding = maybe(text());
                    if (std::string calibration = block(); !calibration.empty())
                    {
                        camera.calibration = calibration;
                    }
                    camera.max_distance = maybe(non_negative());
                    camera.see_own_vehicle = maybe(coin());
                    sensor.camera = camera;
                }
                if (sensor.kind == sensor_kind::lidar && coin())
                {
                    lidar_kind_settings lidar;
                    lidar.encoding = maybe(text());
                    lidar.channels = maybe(texts(3));
                    lidar.see_own_vehicle = maybe(coin());
                    sensor.lidar = lidar;
                }
                sensor.parameters = block();
                h.sensors.push_back(std::move(sensor));
            }
            h.model = model_settings{ text(), block() };
            h.privileged = privileged_settings{ coin(), coin() };
            h.actuation_delay = coin() ? 0 : static_cast<std::uint32_t>(u64());
            h.unknown_keys = unknown_keys({ "vehicle.contact_mesh", "vehicle", "model", "privileged", "" });
            return h;
        }

    private:
        std::mt19937_64 engine_;
        std::vector<std::string> blocks_;
    };
} // namespace

TEST_CASE("run files yaml: 04's examples save in canonical form and read back", "[simulation][unit]")
{
    const load_result<scenario> s = parse_scenario(scenario_example, "s.avis.yaml");
    REQUIRE(s.ok());
    check_scenario(*s.value);
    const load_result<world_setup> w = parse_world_setup(world_setup_example, "w.yaml");
    REQUIRE(w.ok());
    check_world_setup(*w.value);
    const load_result<host_setup> h = parse_host_setup(host_setup_example, "h.yaml");
    REQUIRE(h.ok());
    check_host_setup(*h.value);

    // Canonical key order, defaults left out, parameter blocks in block style
    CHECK(format_host_setup(*h.value) == R"(avis_host_setup: 1
name: Lane follower, roof lidar
vehicle:
  contact_mesh:
    file: ../vehicles/compact_car_contact.glb
    hash: 9b210000000000c4
  display_model:
    file: ../vehicles/compact_car.glb
    hash: 51ae000000000007
sensors:
  - name: roof_lidar
    kind: lidar
    model: raycast_mesh
    mount: [0.8, 0, 1.73, 0, 0, 0]
    parameters:
      preset: hdl64e
  - name: gnss
    kind: gnss_imu
    model: ideal_gnss_imu
    rate_hz: 50
model:
  name: example_lane_follower
  parameters:
    target_speed: 8.0
    objects: ideal_objects
)");
}

TEST_CASE("run files yaml: 100 random files of each kind read back as saved", "[simulation][unit]")
{
    generator g{ 0x15'06 };
    for (int i = 0; i < 100; ++i)
    {
        INFO("file " << i);
        check_scenario(g.random_scenario());
        check_world_setup(g.random_world_setup());
        check_host_setup(g.random_host_setup());
    }
}

TEST_CASE("run files yaml: unknown keys survive saving, where they were", "[simulation][unit]")
{
    std::string text =
        replace(std::string{ scenario_example }, "  sky: procedural", "  sky: procedural\n    fog: { density: 0.1 }");
    text = replace(text, "    route: recorded_drive", "    route: recorded_drive\n    colour: red");
    text += "future_section: [1, 2]\n";
    const load_result<scenario> loaded = parse_scenario(text, "s.avis.yaml");
    REQUIRE(loaded.ok());
    REQUIRE(loaded.value->unknown_keys.size() == 3);
    check_scenario(*loaded.value);

    // In a section that has nothing else left to write: the section is kept for it
    const load_result<scenario> lidar = parse_scenario(
        replace(std::string{ scenario_example }, "    point_size: 0.05", "    point_size: 0.05\n    glow: 2"),
        "s.avis.yaml");
    REQUIRE(lidar.ok());
    const std::string saved = format_scenario(*lidar.value);
    CHECK(saved.find("  lidar:\n    glow: 2\n") != std::string::npos);
    check_scenario(*lidar.value);
}

TEST_CASE("run files yaml: a file with comments saves without them", "[simulation][unit]")
{
    const load_result<scenario> loaded = parse_scenario(scenario_example, "s.avis.yaml");
    REQUIRE(loaded.ok());
    REQUIRE(loaded.had_comments);
    const std::string saved = format_scenario(*loaded.value);
    CHECK(saved.find('#') == std::string::npos);
    const load_result<scenario> again = parse_scenario(saved, "s.avis.yaml");
    CHECK_FALSE(again.had_comments);
    CHECK(again.value == loaded.value);

    // A '#' in a quoted scalar isn't a comment, even after a quote inside a plain scalar or an escaped one
    scenario no_comments = *loaded.value;
    no_comments.name = "quote\"s";
    no_comments.description = "a \"#\" and x #y";
    no_comments.visualization.plots = { plot_settings{ { "u0/a", "quote\"s", "x #y", "it's #1" } } };
    CHECK_FALSE(parse_scenario(format_scenario(no_comments), "s.avis.yaml").had_comments);
}

TEST_CASE("run files yaml: autosave_path is the file's .autosave", "[simulation][unit]")
{
    CHECK(autosave_path("runs/drive.avis.yaml") == std::filesystem::path{ "runs/drive.avis.yaml.autosave" });
}

namespace
{
    // A run from texts, as load_run would read it from dir
    run_files run_of(
        const std::filesystem::path& dir,
        const std::string_view scenario_text,
        const std::vector<std::pair<std::string, std::string>>& host_files)
    {
        run_files run;
        run.scenario_file.path = dir / "run.avis.yaml";
        run.scenario_file.read = true;
        run.scenario_file.text = scenario_text;
        run.scenario_file.parsed = parse_scenario(scenario_text, "run.avis.yaml");
        REQUIRE(run.scenario_file.parsed.ok());
        auto& world = run.world_file.emplace();
        world.path = dir / "world.yaml";
        world.read = true;
        world.text = "avis_world_setup: 1\nworld: { id: w }\nwindow: { start: 0s, end: 1s }\n";
        world.parsed = parse_world_setup(world.text, "world.yaml");
        REQUIRE(world.parsed.ok());
        for (const auto& [path, text] : host_files)
        {
            loaded_host& host = run.hosts.emplace_back();
            host.id = std::format("host-{}", run.hosts.size());
            host.setup.path = dir / path;
            host.setup.read = true;
            host.setup.text = text;
            host.setup.parsed = parse_host_setup(text, path, host.id);
            REQUIRE(host.setup.parsed.ok());
            host.contact_mesh = loaded_mesh{ dir / "contact.glb", true, {} };
        }
        return run;
    }

    constexpr std::string_view minimal_host = "avis_host_setup: 1\nvehicle: { contact_mesh: { file: contact.glb } }\n"
                                              "model: { name: m }\n";

    std::vector<std::string> written_names(const run_write_plan& plan)
    {
        std::vector<std::string> names;
        for (const planned_write& write : plan.writes)
        {
            names.push_back(write.path.filename().string());
        }
        return names;
    }
} // namespace

TEST_CASE("run files yaml: plan_save writes the changed files, setups first", "[simulation][unit]")
{
    constexpr std::string_view one_host = "avis_scenario: 2\nsimulation: {}\nworld: { setup: world.yaml }\n"
                                          "hosts:\n  - { id: host-1, setup: a.yaml, spawn: start }\n";
    run_files run = run_of("dir", one_host, { { "a.yaml", std::string{ minimal_host } } });

    SECTION("an unchanged run writes nothing")
    {
        const result<run_write_plan> plan = plan_save(run);
        REQUIRE(plan.has_value());
        CHECK(plan->writes.empty());
        CHECK(plan->result.scenario_file.text == run.scenario_file.text);
    }
    SECTION("an edited host setup, then the scenario that pins it")
    {
        run.hosts[0].setup.parsed.value->name = "edited";
        const result<run_write_plan> plan = plan_save(run);
        REQUIRE(plan.has_value());
        CHECK(written_names(*plan) == std::vector<std::string>{ "a.yaml", "run.avis.yaml" });
        const run_files& saved = plan->result;
        CHECK(saved.hosts[0].setup.text == format_host_setup(*run.hosts[0].setup.parsed.value));
        CHECK(saved.scenario_file.parsed.value->hosts[0].setup.hash == content_hash(saved.hosts[0].setup.text));
        CHECK(saved.scenario_file.text.find(content_hash_text(saved.hosts[0].setup.text)) != std::string::npos);
        CHECK(saved.world_file->text == run.world_file->text); // not touched

        // The saved run saves to nothing more
        REQUIRE(plan_save(saved).has_value());
        CHECK(plan_save(saved)->writes.empty());
    }
    SECTION("accepted pins change the scenario only")
    {
        REQUIRE(accept_changes(run) > 0);
        const result<run_write_plan> plan = plan_save(run);
        REQUIRE(plan.has_value());
        CHECK(written_names(*plan) == std::vector<std::string>{ "a.yaml", "run.avis.yaml" }); // the mesh pin
        for (const pin_status& pin : check_pins(plan->result))
        {
            INFO(pin.path);
            CHECK(pin.state == pin_state::matches);
        }
    }
    SECTION("a scenario with errors isn't saved")
    {
        run.scenario_file.parsed.value.reset();
        CHECK_FALSE(plan_save(run).has_value());
    }
}

TEST_CASE("run files yaml: a host setup shared by two hosts is written once", "[simulation][unit]")
{
    constexpr std::string_view two_hosts =
        "avis_scenario: 2\nsimulation: {}\nworld: { setup: world.yaml }\n"
        "hosts:\n  - { id: host-1, setup: a.yaml, spawn: start }\n  - { id: host-2, setup: a.yaml, spawn: start }\n";
    run_files run = run_of(
        "dir", two_hosts, { { "a.yaml", std::string{ minimal_host } }, { "a.yaml", std::string{ minimal_host } } });
    run.hosts[1].setup.parsed.value->name = "edited";

    result<run_write_plan> plan = plan_save(run);
    REQUIRE(plan.has_value());
    CHECK(written_names(*plan) == std::vector<std::string>{ "a.yaml", "run.avis.yaml" });
    CHECK(plan->result.hosts[0].setup.text == plan->result.hosts[1].setup.text);
    CHECK(
        plan->result.scenario_file.parsed.value->hosts[0].setup.hash ==
        plan->result.scenario_file.parsed.value->hosts[1].setup.hash);

    run.hosts[0].setup.parsed.value->name = "edited differently";
    CHECK_FALSE(plan_save(run).has_value());
}

TEST_CASE("run files yaml: plan_export gives every file a unique name in the folder", "[simulation][unit]")
{
    constexpr std::string_view two_hosts = "avis_scenario: 2\nsimulation: {}\nworld: { setup: world.yaml }\n"
                                           "hosts:\n  - { id: host-1, setup: x/a.yaml, spawn: start }\n  - { id: "
                                           "host-2, setup: y/A.yaml, spawn: start }\n";
    const run_files run = run_of(
        "dir", two_hosts, { { "x/a.yaml", std::string{ minimal_host } }, { "y/A.yaml", std::string{ minimal_host } } });

    const result<run_write_plan> plan = plan_export(run, "out");
    REQUIRE(plan.has_value());
    CHECK(
        written_names(*plan) ==
        std::vector<std::string>{ "contact.glb", "world.yaml", "a.yaml", "A-2.yaml", "run.avis.yaml" });
    const scenario& exported = *plan->result.scenario_file.parsed.value;
    CHECK(exported.world.path == "world.yaml");
    CHECK(exported.hosts[0].setup.path == "a.yaml");
    CHECK(exported.hosts[1].setup.path == "A-2.yaml");
    CHECK(plan->result.hosts[1].setup.path == std::filesystem::path{ "out" } / "A-2.yaml");
    // The host setups' text didn't change (contact.glb is already a bare name), so they keep their bytes
    CHECK(plan->result.hosts[0].setup.text == minimal_host);
}

namespace
{
    // A copy of tests/data/runs to save into
    void copy_runs(const std::filesystem::path& target)
    {
        std::filesystem::copy(runs_directory, target, std::filesystem::copy_options::recursive);
    }

    std::string file_text(const std::filesystem::path& path)
    {
        std::ifstream in{ path, std::ios::binary };
        return { std::istreambuf_iterator<char>{ in }, std::istreambuf_iterator<char>{} };
    }

    bool has_temporary_files(const std::filesystem::path& directory)
    {
        for (const auto& entry : std::filesystem::recursive_directory_iterator{ directory })
        {
            if (entry.path().extension() == ".tmp")
            {
                return true;
            }
        }
        return false;
    }

    void check_all_pins_match(const run_files& run)
    {
        for (const pin_status& pin : check_pins(run))
        {
            INFO(pin.path);
            CHECK(pin.state == pin_state::matches);
        }
    }

    // Turns the atomic replace's failure on for its lifetime
    struct injected_failure
    {
        injected_failure()
        {
            io::detail::inject_atomic_replace_failure(true);
        }

        ~injected_failure()
        {
            io::detail::inject_atomic_replace_failure(false);
        }

        injected_failure(const injected_failure&) = delete;
        injected_failure& operator=(const injected_failure&) = delete;
    };
} // namespace

TEST_CASE_METHOD(
    avis::tests::runtime_fixture, "run files yaml: save_run writes the setups, then the scenario", "[simulation]")
{
    const avis::tests::temporary_directory directory;
    copy_runs(directory.file("runs"));
    const std::filesystem::path scenario_path = directory.file("runs") / "scenarios" / "lane_follower.avis.yaml";
    const std::filesystem::path host_path = directory.file("runs") / "hosts" / "lane_follower.yaml";
    const std::filesystem::path world_path = directory.file("runs") / "worlds" / "small.yaml";

    result<run_files> loaded = threading::sync_wait_result(load_run(scenario_path));
    REQUIRE(loaded.has_value());
    REQUIRE_FALSE(has_errors(loaded->diagnostics));
    loaded->hosts[0].setup.parsed.value->name = "Edited host";
    REQUIRE(accept_changes(*loaded) > 0); // the fixture's placeholder pins

    const std::string scenario_before = file_text(scenario_path);
    const std::string host_before = file_text(host_path);
    const std::string world_before = file_text(world_path);

    SECTION("an atomic save that fails leaves the files as they were, and no partial file")
    {
        const injected_failure failure;
        const result<run_files> saved = threading::sync_wait_result(save_run(*loaded));
        REQUIRE_FALSE(saved.has_value());
        CHECK(file_text(host_path) == host_before);
        CHECK(file_text(scenario_path) == scenario_before);
        CHECK_FALSE(has_temporary_files(directory.path()));
    }
    SECTION("a save that succeeds reads back with every pin matching")
    {
        const result<run_files> saved = threading::sync_wait_result(save_run(*loaded));
        REQUIRE(saved.has_value());
        check_all_pins_match(*saved);
        CHECK(file_text(world_path) == world_before); // unchanged, so not rewritten
        CHECK(file_text(host_path) == saved->hosts[0].setup.text);
        CHECK(file_text(scenario_path).find('#') == std::string::npos); // rewritten without its comment
        CHECK_FALSE(has_temporary_files(directory.path()));

        const result<run_files> reloaded = threading::sync_wait_result(load_run(scenario_path));
        REQUIRE(reloaded.has_value());
        INFO(all_messages(reloaded->diagnostics));
        CHECK(reloaded->diagnostics.empty());
        check_all_pins_match(*reloaded);
        CHECK(reloaded->hosts[0].setup.parsed.value->name == "Edited host");
        CHECK(reloaded->scenario_file.parsed.value == saved->scenario_file.parsed.value);
    }
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture,
    "run files yaml: export_run produces a folder that loads with the same hashes",
    "[simulation]")
{
    const avis::tests::temporary_directory directory;
    copy_runs(directory.file("runs"));
    const std::filesystem::path scenario_path = directory.file("runs") / "scenarios" / "lane_follower.avis.yaml";
    result<run_files> loaded = threading::sync_wait_result(load_run(scenario_path));
    REQUIRE(loaded.has_value());
    accept_changes(*loaded);
    result<run_files> saved = threading::sync_wait_result(save_run(*loaded));
    REQUIRE(saved.has_value());

    const std::filesystem::path out = directory.file("export");
    const result<run_files> exported = threading::sync_wait_result(export_run(*saved, out));
    REQUIRE(exported.has_value());

    std::set<std::string> names;
    for (const auto& entry : std::filesystem::directory_iterator{ out })
    {
        names.insert(entry.path().filename().string());
    }
    CHECK(
        names == std::set<std::string>{
                     "lane_follower.avis.yaml", "small.yaml", "lane_follower.yaml", "contact.glb", "display.glb" });

    const result<run_files> reloaded = threading::sync_wait_result(load_run(out / "lane_follower.avis.yaml"));
    REQUIRE(reloaded.has_value());
    INFO(all_messages(reloaded->diagnostics));
    CHECK(reloaded->diagnostics.empty());
    check_all_pins_match(*reloaded);

    // The same files' hashes: the world setup and the meshes are copied as they were
    const scenario& before = *saved->scenario_file.parsed.value;
    const scenario& after = *reloaded->scenario_file.parsed.value;
    CHECK(after.world.hash == before.world.hash);
    const host_setup& host_before = *saved->hosts[0].setup.parsed.value;
    const host_setup& host_after = *reloaded->hosts[0].setup.parsed.value;
    CHECK(host_after.vehicle.contact_mesh.hash == host_before.vehicle.contact_mesh.hash);
    CHECK(host_after.vehicle.display_model->hash == host_before.vehicle.display_model->hash);
    CHECK(host_after.vehicle.contact_mesh.path == "contact.glb");
    CHECK(content_hash(reloaded->hosts[0].contact_mesh.bytes) == content_hash(saved->hosts[0].contact_mesh.bytes));
    CHECK(reloaded->hosts[0].setup.parsed.value->model == host_before.model);
}
