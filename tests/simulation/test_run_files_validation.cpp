// Local validation of a run (docs/tasks/15-scenario.md §15.5)

#include "helpers/runtime_fixture.h"

#include "avis/network/key_expressions.h"
#include "avis/simulation/run_files_validation.h"
#include "avis/simulation/run_files_yaml.h"
#include "avis/threading/parallel_helpers.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using namespace avis;
using namespace avis::simulation;

namespace
{
    constexpr std::string_view scenario_text = R"(avis_scenario: 2
name: valid
simulation: { timestep: 20ms, random_seed: 42, duration: 30s, time_scale: 0.25 }
world: { setup: world.yaml }
hosts:
  - { id: host-a, setup: host.yaml, spawn: start, route: recorded_drive }
visualization:
  environment: { sun: { azimuth: 90deg, elevation: 30deg, illuminance: 80000 } }
  camera: { follow: { target: host-a } }
  layers: { host-a: [planner/candidates] }
  plots: [ { signals: [host-a/control.steering] } ]
  pause_on: [contact_start, model_event:lane_lost]
)";

    constexpr std::string_view world_text = R"(avis_world_setup: 1
world: { id: synthetic_small }
window: { start: 0s, end: 30s }
actors:
  added:
    - { class: car, pose: { position: [12, -3.5], yaw: 0deg }, extent: [4.4, 1.8, 1.5] }
routes:
  - { name: recorded_drive }
  - { name: detour, points: [[0, 0], [40, 0]] }
spawns:
  - { name: start, on_route: recorded_drive, at: 0m }
  - { name: junction, pose: { position: [85, 14], yaw: 0deg } }
active_radius: 250m
)";

    constexpr std::string_view host_text = R"(avis_host_setup: 1
vehicle:
  contact_mesh: { file: contact.glb }
  display_model: { file: display.glb }
sensors:
  - { name: roof_lidar, kind: lidar, model: raycast_mesh, mount: [0.8, 0, 1.73, 0, 0, 0] }
  - { name: gnss, kind: gnss_imu, model: ideal_gnss_imu, rate_hz: 50 }
model: { name: example_lane_follower }
)";

    std::vector<std::byte> bytes(const std::size_t size)
    {
        return std::vector<std::byte>(size, std::byte{ 0x2A });
    }

    void add_host(run_files& run, const std::string& id, const std::string_view text = host_text)
    {
        loaded_host& h = run.hosts.emplace_back();
        h.id = id;
        h.setup.path = "host.yaml";
        h.setup.read = true;
        h.setup.text = text;
        h.setup.parsed = parse_host_setup(text, "host.yaml", id);
        REQUIRE(h.setup.parsed.ok());
        h.contact_mesh = loaded_mesh{ "contact.glb", true, bytes(100) };
        h.display_model = loaded_mesh{ "display.glb", true, bytes(200) };
    }

    // A run as load_run would read it, from texts; one host per entry of the scenario
    run_files make_run(const std::string_view scenario = scenario_text, const std::string_view world = world_text)
    {
        run_files run;
        run.scenario_file.path = "run.avis.yaml";
        run.scenario_file.read = true;
        run.scenario_file.text = scenario;
        run.scenario_file.parsed = parse_scenario(scenario, "run.avis.yaml");
        REQUIRE(run.scenario_file.parsed.ok());

        auto& w = run.world_file.emplace();
        w.path = "world.yaml";
        w.read = true;
        w.text = world;
        w.parsed = parse_world_setup(world, "world.yaml");
        REQUIRE(w.parsed.ok());

        for (const host_entry& entry : run.scenario_file.parsed.value->hosts)
        {
            add_host(run, entry.id);
        }
        return run;
    }

    scenario& scenario_of(run_files& run)
    {
        return *run.scenario_file.parsed.value;
    }

    world_setup& world_of(run_files& run)
    {
        return *run.world_file->parsed.value;
    }

    host_setup& host_of(run_files& run, const std::size_t i = 0)
    {
        return *run.hosts[i].setup.parsed.value;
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

    // The only diagnostic, which must be at path
    diagnostic only(const std::vector<diagnostic>& diagnostics, const std::string_view path)
    {
        INFO(all_messages(diagnostics));
        REQUIRE(diagnostics.size() == 1);
        CHECK(diagnostics[0].path == path);
        return diagnostics[0];
    }

    // The paths of the diagnostics, in order
    std::vector<std::string> paths(const std::vector<diagnostic>& diagnostics)
    {
        std::vector<std::string> out;
        for (const diagnostic& d : diagnostics)
        {
            out.push_back(d.path);
        }
        return out;
    }

    const std::filesystem::path runs_directory{ AVIS_TEST_RUNS_DIRECTORY };
} // namespace

TEST_CASE("run files validation: a valid run gives no diagnostics", "[simulation][unit]")
{
    const run_files run = make_run();
    const std::vector<diagnostic> diagnostics = validate_local(run);
    INFO(all_messages(diagnostics));
    CHECK(diagnostics.empty());
}

TEST_CASE("run files validation: the simulation settings", "[simulation][unit]")
{
    SECTION("timestep outside 1ms to 100ms")
    {
        run_files run = make_run();
        scenario_of(run).simulation.timestep = std::chrono::milliseconds{ 200 };
        const diagnostic d = only(validate_local(run), "simulation.timestep");
        CHECK(d.severity == diagnostic_severity::error);
        CHECK(d.message == "200ms is outside 1ms to 100ms");
        REQUIRE(d.location.has_value());
        CHECK(d.location->file == "run.avis.yaml");
        CHECK(d.location->line == 3);

        scenario_of(run).simulation.timestep = std::chrono::microseconds{ 500 };
        only(validate_local(run), "simulation.timestep");
        scenario_of(run).simulation.timestep = std::chrono::milliseconds{ 100 };
        CHECK(validate_local(run).empty());
    }
    SECTION("time_scale not an offered scale")
    {
        run_files run = make_run();
        scenario_of(run).simulation.time_scale = 0.3;
        const diagnostic d = only(validate_local(run), "simulation.time_scale");
        CHECK(d.message == "0.3 isn't an offered scale (0.1, 0.25, 0.5, 1, 2, 4, 10)");
        scenario_of(run).simulation.time_scale = 10.0;
        CHECK(validate_local(run).empty());
    }
    SECTION("duration not greater than 0")
    {
        run_files run = make_run();
        scenario_of(run).simulation.duration = simulation_duration{ 0 };
        only(validate_local(run), "simulation.duration");
        scenario_of(run).simulation.duration = recorded_duration{};
        CHECK(validate_local(run).empty());
    }
}

TEST_CASE("run files validation: host ids", "[simulation][unit]")
{
    SECTION("an invalid id")
    {
        run_files run = make_run();
        scenario_of(run).hosts[0].id = "host a";
        scenario_of(run).visualization = visualization_settings{}; // which names host-a
        const diagnostic d = only(validate_local(run), "hosts[0].id");
        CHECK(d.message == "'host a' isn't a valid host id: use only A-Z, a-z, 0-9, _ and -");
        REQUIRE(d.location.has_value());
        CHECK(d.location->line == 6);
    }
    SECTION("a repeated id, and a second host is a warning")
    {
        run_files run = make_run();
        scenario_of(run).hosts.push_back(scenario_of(run).hosts[0]);
        add_host(run, "host-a");

        const std::vector<diagnostic> diagnostics = validate_local(run);
        INFO(all_messages(diagnostics));
        REQUIRE(diagnostics.size() == 2);
        CHECK(diagnostics[0].path == "hosts[1].id");
        CHECK(diagnostics[0].severity == diagnostic_severity::error);
        CHECK(diagnostics[0].message == "'host-a' is also the id of hosts[0]");
        CHECK(diagnostics[1].path == "hosts[1]");
        CHECK(diagnostics[1].severity == diagnostic_severity::warning);
        CHECK_FALSE(has_errors(std::span{ diagnostics }.subspan(1)));

        scenario_of(run).hosts[1].id = "host-b";
        const std::vector<diagnostic> two_hosts = validate_local(run);
        CHECK(only(two_hosts, "hosts[1]").severity == diagnostic_severity::warning);
    }
    SECTION("is_valid_run_id agrees with the network's ids")
    {
        for (const std::string_view id : { "host-a", "Host_7", "", "host a", "host/a", "host.a", "h*", "é" })
        {
            INFO(id);
            CHECK(is_valid_run_id(id) == network::keys::is_valid_id(id));
        }
    }
}

TEST_CASE("run files validation: spawn, route and visibility-group names", "[simulation][unit]")
{
    SECTION("a spawn the world setup doesn't have")
    {
        run_files run = make_run();
        scenario_of(run).hosts[0].spawn = "nowhere";
        const diagnostic d = only(validate_local(run), "hosts[0].spawn");
        CHECK(d.message == "'nowhere' isn't a spawn of the world setup (junction, start)");
    }
    SECTION("a route the world setup doesn't have")
    {
        run_files run = make_run();
        scenario_of(run).hosts[0].route = "highway";
        const diagnostic d = only(validate_local(run), "hosts[0].route");
        CHECK(d.message == "'highway' isn't a route of the world setup (detour, recorded_drive)");
        scenario_of(run).hosts[0].route.reset();
        CHECK(validate_local(run).empty());
    }
    SECTION("visibility groups: shared, any valid id, not an invalid one")
    {
        run_files run = make_run();
        scenario_of(run).hosts[0].visibility_group = "ghosts";
        CHECK(validate_local(run).empty());
        scenario_of(run).hosts[0].visibility_group = "";
        only(validate_local(run), "hosts[0].visibility_group");
    }
    SECTION("names aren't checked against a world setup that didn't parse")
    {
        run_files run = make_run();
        scenario_of(run).hosts[0].spawn = "nowhere";
        run.world_file->parsed = parse_world_setup("avis_world_setup: 1\n", "world.yaml");
        REQUIRE_FALSE(run.world_file->parsed.ok());
        CHECK(validate_local(run).empty());
    }
}

TEST_CASE("run files validation: referenced files that couldn't be read", "[simulation][unit]")
{
    run_files run = make_run();
    run.world_file->read = false;
    run.hosts[0].setup.read = false;
    run.hosts[0].display_model->read = false;

    const std::vector<diagnostic> diagnostics = validate_local(run);
    CHECK(
        paths(diagnostics) ==
        std::vector<std::string>{ "world.setup", "hosts[0].setup", "host-a.vehicle.display_model.file" });
    CHECK(diagnostics[0].message == "'world.yaml' can't be read");
    REQUIRE(diagnostics[0].location.has_value());
    CHECK(diagnostics[0].location->line == 4);
    REQUIRE(diagnostics[2].location.has_value());
    CHECK(diagnostics[2].location->file == "host.yaml");
    CHECK(diagnostics[2].location->line == 4);

    // Not again when the loader already reported them
    run.diagnostics = diagnostics;
    CHECK(validate_local(run).empty());
}

TEST_CASE("run files validation: the world setup", "[simulation][unit]")
{
    SECTION("a window that isn't ordered")
    {
        run_files run = make_run();
        world_of(run).window = time_window{ std::chrono::seconds{ 30 }, std::chrono::seconds{ 30 } };
        const diagnostic d = only(validate_local(run), "world.window");
        CHECK(d.message == "ends at 30s, not after its start 30s");
        REQUIRE(d.location.has_value());
        CHECK(d.location->file == "world.yaml");
        CHECK(d.location->line == 3);

        world_of(run).window = frame_window{ 1450, 250 };
        only(validate_local(run), "world.window.frames");
        world_of(run).window = frame_window{ 250, 1450 };
        CHECK(validate_local(run).empty());
    }
    SECTION("active_radius not greater than 0")
    {
        run_files run = make_run();
        world_of(run).active_radius = 0.0;
        CHECK(only(validate_local(run), "world.active_radius").location->line == 13);
        world_of(run).active_radius = automatic{};
        CHECK(validate_local(run).empty());
    }
    SECTION("an added actor's extent")
    {
        run_files run = make_run();
        world_of(run).actors.added[0].extent[2] = 0.0;
        const diagnostic d = only(validate_local(run), "world.actors.added[0].extent");
        CHECK(d.location->line == 6);
    }
    SECTION("repeated names, and a spawn on a route the setup doesn't have")
    {
        run_files run = make_run();
        world_of(run).routes.push_back(pack_route{ "detour" });
        world_of(run).spawns.push_back(spawn_point{ "start", pose_spawn{} });
        world_of(run).spawns[1].placement = route_spawn{ "highway", 10.0 };
        const std::vector<diagnostic> diagnostics = validate_local(run);
        CHECK(
            paths(diagnostics) ==
            std::vector<std::string>{ "world.routes[2].name", "world.spawns[1].on_route", "world.spawns[2].name" });
    }
}

TEST_CASE("run files validation: the host setup", "[simulation][unit]")
{
    SECTION("sensor names are unique per host")
    {
        run_files run = make_run();
        host_of(run).sensors[1].name = "roof_lidar";
        const diagnostic d = only(validate_local(run), "host-a.sensors[1].name");
        CHECK(d.message == "'roof_lidar' names another sensor of this host too");
        REQUIRE(d.location.has_value());
        CHECK(d.location->line == 7);
    }
    SECTION("mounts are six finite numbers")
    {
        run_files run = make_run();
        host_of(run).sensors[0].mount.position[1] = std::numeric_limits<double>::infinity();
        only(validate_local(run), "host-a.sensors[0].mount");
        host_of(run).sensors[0].mount.position[1] = 0.0;
        host_of(run).sensors[0].mount.rotation[2] = angle::from_degrees(std::nan(""));
        only(validate_local(run), "host-a.sensors[0].mount");
    }
    SECTION("rate_hz greater than 0")
    {
        run_files run = make_run();
        host_of(run).sensors[1].rate_hz = 0.0;
        CHECK(only(validate_local(run), "host-a.sensors[1].rate_hz").message == "0 must be greater than 0");
        host_of(run).sensors[1].rate_hz.reset();
        CHECK(validate_local(run).empty());
    }
    SECTION("kind parameters of another kind")
    {
        run_files run = make_run();
        host_of(run).sensors[0].camera = camera_kind_settings{};
        CHECK(
            only(validate_local(run), "host-a.sensors[0].kind_parameters").message ==
            "camera parameters on a lidar sensor");
    }
    SECTION("the meshes fit 32 MiB together")
    {
        run_files run = make_run();
        run.hosts[0].contact_mesh.bytes = bytes(vehicle_mesh_limit - 200);
        CHECK(validate_local(run).empty());
        run.hosts[0].contact_mesh.bytes.push_back(std::byte{ 0 });
        const diagnostic d = only(validate_local(run), "host-a.vehicle");
        CHECK(
            d.message == std::format(
                             "the contact mesh and display model are {} bytes together, over the 32 MiB limit",
                             vehicle_mesh_limit + 1));
        REQUIRE(d.location.has_value());
        CHECK(d.location->line == 3); // a block map is located at its first key
    }
}

TEST_CASE("run files validation: the visualization", "[simulation][unit]")
{
    SECTION("point_size greater than 0")
    {
        run_files run = make_run();
        scenario_of(run).visualization.lidar.point_size = 0.0;
        only(validate_local(run), "visualization.lidar.point_size");
    }
    SECTION("the sun override")
    {
        run_files run = make_run();
        auto& sun = std::get<sun_override>(scenario_of(run).visualization.environment.sun);
        sun.elevation = angle::from_degrees(95.0);
        sun.illuminance = -1.0;
        const std::vector<diagnostic> diagnostics = validate_local(run);
        CHECK(
            paths(diagnostics) == std::vector<std::string>{ "visualization.environment.sun.elevation",
                                                            "visualization.environment.sun.illuminance" });
        CHECK(diagnostics[0].message == "95deg is outside -90deg to 90deg");
        REQUIRE(diagnostics[0].location.has_value());
        CHECK(diagnostics[0].location->line == 8);
    }
    SECTION("the follow target names a host")
    {
        run_files run = make_run();
        scenario_of(run).visualization.camera.follow.target = "host-b";
        CHECK(
            only(validate_local(run), "visualization.camera.follow.target").message ==
            "'host-b' isn't a host of the scenario (host-a)");
        scenario_of(run).visualization.camera.follow.target.clear();
        CHECK(validate_local(run).empty());
    }
    SECTION("layers and plots name hosts of the scenario")
    {
        run_files run = make_run();
        scenario_of(run).visualization.layers["host-b"] = { "planner/candidates" };
        scenario_of(run).visualization.plots[0].signals.push_back("host-b/control.throttle");
        scenario_of(run).visualization.plots[0].signals.push_back("no_host");
        const std::vector<diagnostic> diagnostics = validate_local(run);
        CHECK(
            paths(diagnostics) == std::vector<std::string>{ "visualization.layers.host-b",
                                                            "visualization.plots[0].signals[1]",
                                                            "visualization.plots[0].signals[2]" });
        CHECK(diagnostics[2].message == "'no_host' isn't a signal: <host>/<signal>");
    }
    SECTION("pause_on kinds are known")
    {
        run_files run = make_run();
        scenario_of(run).visualization.pause_on->push_back("no_such_kind");
        scenario_of(run).visualization.pause_on->push_back("model_event:");
        const std::vector<diagnostic> diagnostics = validate_local(run);
        CHECK(
            paths(diagnostics) == std::vector<std::string>{ "visualization.pause_on[2]", "visualization.pause_on[3]" });
        REQUIRE(diagnostics[0].location.has_value());
        CHECK(diagnostics[0].location->line == 12);

        scenario_of(run).visualization.pause_on = std::vector<std::string>{};
        CHECK(validate_local(run).empty());
    }
}

TEST_CASE("run files validation: a scenario that didn't parse gives nothing more", "[simulation][unit]")
{
    run_files run;
    run.scenario_file.parsed = parse_scenario("not: a scenario\n", "s.avis.yaml");
    REQUIRE_FALSE(run.scenario_file.parsed.ok());
    CHECK(validate_local(run).empty());
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture, "run files validation: locations point at the fixture's lines", "[simulation]")
{
    const std::filesystem::path scenario_path = runs_directory / "scenarios" / "local_problems.avis.yaml";
    const result<run_files> loaded = threading::sync_wait_result(load_run(scenario_path));
    REQUIRE(loaded.has_value());
    INFO(all_messages(loaded->diagnostics));
    REQUIRE_FALSE(has_errors(loaded->diagnostics));

    const std::vector<diagnostic> diagnostics = validate_local(*loaded);
    INFO(all_messages(diagnostics));
    REQUIRE(
        paths(diagnostics) ==
        std::vector<std::string>{ "simulation.timestep", "hosts[0].spawn", "visualization.pause_on[1]" });
    for (const diagnostic& d : diagnostics)
    {
        REQUIRE(d.location.has_value());
        CHECK(std::filesystem::path{ d.location->file }.filename() == "local_problems.avis.yaml");
    }
    CHECK(diagnostics[0].location->line == 4);
    CHECK(diagnostics[1].location->line == 9);
    CHECK(diagnostics[2].location->line == 11);
}
