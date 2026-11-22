// The run document (docs/tasks/15-scenario.md §15.10)

#include "avis/simulation/run_document.h"
#include "avis/simulation/run_files_yaml.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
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
    // 04 §2.2's scenario with three hosts: host-a and host-b share a host setup, host-c has its own
    constexpr std::string_view scenario_example = R"(avis_scenario: 2
name: "Drive 0000 – lane follower"
simulation:
  timestep: 20ms
  random_seed: 42
  duration: recorded
  time_scale: 1.0
world: { setup: ../worlds/kitti360_0000.yaml, hash: 3f9c0000000000a1 }
hosts:
  - { id: host-a, setup: ../hosts/lane_follower.yaml, hash: 77d000000000005e, spawn: start, route: recorded_drive }
  - { id: host-b, setup: ../hosts/lane_follower.yaml, hash: 77d000000000005e, spawn: junction }
  - { id: host-c, setup: ../hosts/other.yaml, hash: 77d000000000005f, spawn: start }
visualization:
  camera:
    mode: follow
    follow: { target: host-a, offset: [-8.0, 0.0, 3.0], lag: 0.3s }
  layers: { host-a: [planner/candidates, perception/clusters] }
  plots:  [ { signals: [host-a/control.steering] } ]
  pause_on: [contact_start]
)";

    constexpr std::string_view world_example = R"(avis_world_setup: 1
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

    constexpr std::string_view host_example = R"(avis_host_setup: 1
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

    run_files make_run()
    {
        run_files run;
        run.scenario_file.path = "scenarios/drive.avis.yaml";
        run.scenario_file.read = true;
        run.scenario_file.text = scenario_example;
        run.scenario_file.parsed = parse_scenario(scenario_example, "drive.avis.yaml");
        REQUIRE(run.scenario_file.parsed.ok());

        auto& w = run.world_file.emplace();
        w.path = "worlds/kitti360_0000.yaml";
        w.read = true;
        w.text = world_example;
        w.parsed = parse_world_setup(world_example, "kitti360_0000.yaml");
        REQUIRE(w.parsed.ok());

        for (const host_entry& entry : run.scenario_file.parsed.value->hosts)
        {
            loaded_host& h = run.hosts.emplace_back();
            h.id = entry.id;
            h.setup.path = entry.id == "host-c" ? "hosts/other.yaml" : "hosts/lane_follower.yaml";
            h.setup.read = true;
            h.setup.text = host_example;
            h.setup.parsed = parse_host_setup(host_example, "lane_follower.yaml", entry.id);
            REQUIRE(h.setup.parsed.ok());
            h.contact_mesh = loaded_mesh{ "vehicles/compact_car_contact.glb", true, {} };
            h.display_model = loaded_mesh{ "vehicles/compact_car.glb", true, {} };
        }
        return run;
    }

    run_document locked_document()
    {
        run_document document = run_document::from_load(make_run());
        document.set_editing_allowed([] { return false; });
        return document;
    }

    const scenario& scenario_of(const run_files& run)
    {
        return *run.scenario_file.parsed.value;
    }

    const world_setup& world_of(const run_files& run)
    {
        return *run.world_file->parsed.value;
    }

    const host_setup& host_of(const run_files& run, const std::size_t host)
    {
        return *run.hosts[host].setup.parsed.value;
    }

    // Every file's value, to check that a refused edit changed nothing
    struct values
    {
        scenario s;
        world_setup w;
        std::vector<host_setup> hosts;

        bool operator==(const values&) const = default;
    };

    values values_of(const run_document& document)
    {
        values out{ scenario_of(document.files()), world_of(document.files()), {} };
        for (std::size_t i = 0; i < document.files().hosts.size(); ++i)
        {
            out.hosts.push_back(host_of(document.files(), i));
        }
        return out;
    }

    // Whether a tab is the file an edit of kind (through host 0 for a host setup) touches
    bool edited(const document_tab& tab, const run_file_kind kind)
    {
        return tab.file.kind == kind && (kind != run_file_kind::host_setup || tab.file.host == 0);
    }

    enum class edit_kind
    {
        model,
        presentation
    };

    // set(document, value) changes the field get(files) reads, returns the old value, bumps the revision and dirties
    // only its own file; setting the old value back restores it; with editing disallowed it fails and changes nothing,
    // except a presentation edit.
    template<typename V, typename Set, typename Get>
    void check_setter(
        const std::string_view what,
        const run_file_kind kind,
        const V& value,
        Set set,
        Get get,
        const edit_kind edit = edit_kind::model)
    {
        INFO(what);
        run_document document = run_document::from_load(make_run());
        const V before = get(document.files());
        REQUIRE_FALSE(before == value);
        const std::vector<document_tab> tabs_before = document.tabs();

        auto previous = set(document, value);
        REQUIRE(previous.has_value());
        CHECK(*previous == before);
        CHECK(get(document.files()) == value);
        CHECK(document.revision() == 1);

        const std::vector<document_tab> tabs = document.tabs();
        REQUIRE(tabs.size() == tabs_before.size());
        for (std::size_t i = 0; i < tabs.size(); ++i)
        {
            INFO("tab " << i);
            if (edited(tabs[i], kind))
            {
                CHECK(tabs[i].state.dirty);
                CHECK(tabs[i].state.revision == tabs_before[i].state.revision + 1);
            }
            else
            {
                CHECK(tabs[i].state == tabs_before[i].state);
            }
        }

        auto undone = set(document, before);
        REQUIRE(undone.has_value());
        CHECK(*undone == value);
        CHECK(get(document.files()) == before);

        run_document locked = locked_document();
        const values unchanged = values_of(locked);
        auto refused = set(locked, value);
        if (edit == edit_kind::presentation)
        {
            CHECK(refused.has_value());
            CHECK(get(locked.files()) == value);
        }
        else
        {
            REQUIRE_FALSE(refused.has_value());
            CHECK(refused.error().code == static_cast<std::int32_t>(generic_error_kind::logic_error));
            CHECK(values_of(locked) == unchanged);
            CHECK(locked.revision() == 0);
            for (const document_tab& tab : locked.tabs())
            {
                CHECK_FALSE(tab.state.dirty);
            }
        }
    }

    constexpr auto scenario_kind = run_file_kind::scenario;
    constexpr auto world_kind = run_file_kind::world_setup;
    constexpr auto host_kind = run_file_kind::host_setup;
} // namespace

TEST_CASE("run_document: tabs of a loaded run", "[simulation][unit]")
{
    const run_document document = run_document::from_load(make_run());
    const std::vector<document_tab> tabs = document.tabs();
    REQUIRE(tabs.size() == 4);
    CHECK(tabs[0].file == document_file{ run_file_kind::scenario });
    CHECK(tabs[0].path == "scenarios/drive.avis.yaml");
    CHECK(tabs[1].file == document_file{ run_file_kind::world_setup });
    CHECK(tabs[1].path == "worlds/kitti360_0000.yaml");
    CHECK(tabs[2].file == document_file{ run_file_kind::host_setup, 0 });
    CHECK(tabs[2].path == "hosts/lane_follower.yaml");
    CHECK(tabs[2].hosts == std::vector<std::size_t>{ 0, 1 });
    CHECK(tabs[3].file == document_file{ run_file_kind::host_setup, 2 });
    CHECK(tabs[3].hosts == std::vector<std::size_t>{ 2 });
    for (const document_tab& tab : tabs)
    {
        CHECK(tab.state == file_state{});
    }
    CHECK(document.revision() == 0);
    CHECK(document.editing_allowed());
}

TEST_CASE("run_document: a new run", "[simulation][unit]")
{
    run_document document = run_document::new_run();
    std::vector<document_tab> tabs = document.tabs();
    REQUIRE(tabs.size() == 2);
    CHECK(tabs[0].state.dirty);
    CHECK(tabs[1].state.dirty);
    CHECK(scenario_of(document.files()) == scenario{});
    CHECK(world_of(document.files()) == world_setup{});

    REQUIRE(document.set_scenario_name("new").has_value());
    REQUIRE(document.add_host(0, host_entry{ .id = "host-a", .setup = { "hosts/new.yaml" }, .spawn = "start" }));
    tabs = document.tabs();
    REQUIRE(tabs.size() == 3);
    CHECK(tabs[2].file == document_file{ run_file_kind::host_setup, 0 });
    CHECK(tabs[2].path == "hosts/new.yaml");
    CHECK(tabs[2].state.dirty);
    CHECK(host_of(document.files(), 0) == host_setup{});
    CHECK(document.files().hosts[0].id == "host-a");
    CHECK_FALSE(document.files().hosts[0].setup.read);

    REQUIRE(document.set_model_name(0, "example_lane_follower").has_value());
    CHECK(host_of(document.files(), 0).model.name == "example_lane_follower");
}

TEST_CASE("run_document: scenario setters", "[simulation][unit]")
{
    check_setter(
        "name",
        scenario_kind,
        std::string{ "renamed" },
        [](run_document& d, std::string v) { return d.set_scenario_name(std::move(v)); },
        [](const run_files& r) { return scenario_of(r).name; });
    check_setter(
        "description",
        scenario_kind,
        std::string{ "a description" },
        [](run_document& d, std::string v) { return d.set_scenario_description(std::move(v)); },
        [](const run_files& r) { return scenario_of(r).description; });
    check_setter(
        "timestep",
        scenario_kind,
        simulation_duration{ 10ms },
        [](run_document& d, simulation_duration v) { return d.set_timestep(v); },
        [](const run_files& r) { return scenario_of(r).simulation.timestep; });
    check_setter(
        "random_seed",
        scenario_kind,
        std::uint64_t{ 7 },
        [](run_document& d, std::uint64_t v) { return d.set_random_seed(v); },
        [](const run_files& r) { return scenario_of(r).simulation.random_seed; });
    using duration_value = std::variant<recorded_duration, simulation_duration>;
    check_setter(
        "duration",
        scenario_kind,
        duration_value{ simulation_duration{ 30s } },
        [](run_document& d, duration_value v) { return d.set_duration(std::move(v)); },
        [](const run_files& r) { return scenario_of(r).simulation.duration; });
    check_setter(
        "time_scale",
        scenario_kind,
        2.0,
        [](run_document& d, double v) { return d.set_time_scale(v); },
        [](const run_files& r) { return scenario_of(r).simulation.time_scale; });
    check_setter(
        "spawn",
        scenario_kind,
        std::string{ "junction" },
        [](run_document& d, std::string v) { return d.set_host_spawn(0, std::move(v)); },
        [](const run_files& r) { return scenario_of(r).hosts[0].spawn; });
    check_setter(
        "route",
        scenario_kind,
        std::optional<std::string>{},
        [](run_document& d, std::optional<std::string> v) { return d.set_host_route(0, std::move(v)); },
        [](const run_files& r) { return scenario_of(r).hosts[0].route; });
    check_setter(
        "visibility_group",
        scenario_kind,
        std::string{ "solo" },
        [](run_document& d, std::string v) { return d.set_host_visibility_group(0, std::move(v)); },
        [](const run_files& r) { return scenario_of(r).hosts[0].visibility_group; });
}

TEST_CASE("run_document: world setup setters", "[simulation][unit]")
{
    check_setter(
        "name",
        world_kind,
        std::string{ "renamed" },
        [](run_document& d, std::string v) { return d.set_world_setup_name(std::move(v)); },
        [](const run_files& r) { return world_of(r).name; });
    check_setter(
        "world",
        world_kind,
        pinned_world{ "other_world", std::nullopt },
        [](run_document& d, pinned_world v) { return d.set_pinned_world(std::move(v)); },
        [](const run_files& r) { return world_of(r).world; });
    using window_value = std::variant<frame_window, time_window>;
    check_setter(
        "window",
        world_kind,
        window_value{ time_window{ 1s, 5s } },
        [](run_document& d, window_value v) { return d.set_window(std::move(v)); },
        [](const run_files& r) { return world_of(r).window; });
    check_setter(
        "actors.recorded",
        world_kind,
        false,
        [](run_document& d, bool v) { return d.set_recorded_actors(v); },
        [](const run_files& r) { return world_of(r).actors.recorded; });
    check_setter(
        "actors.stationary",
        world_kind,
        stationary_actors::remove,
        [](run_document& d, stationary_actors v) { return d.set_stationary_actors(v); },
        [](const run_files& r) { return world_of(r).actors.stationary; });
    check_setter(
        "actors.added[0]",
        world_kind,
        added_actor{ .class_name = "truck", .extent = { 8.0, 2.5, 3.0 } },
        [](run_document& d, added_actor v) { return d.set_actor(0, std::move(v)); },
        [](const run_files& r) { return world_of(r).actors.added[0]; });
    check_setter(
        "routes[1]",
        world_kind,
        route_definition{ pack_route{ "other" } },
        [](run_document& d, route_definition v) { return d.set_route(1, std::move(v)); },
        [](const run_files& r) { return world_of(r).routes[1]; });
    check_setter(
        "spawns[1].name",
        world_kind,
        std::string{ "crossing" },
        [](run_document& d, std::string v) { return d.set_spawn_name(1, std::move(v)); },
        [](const run_files& r) { return world_of(r).spawns[1].name; });
    using placement = std::variant<route_spawn, pose_spawn>;
    check_setter(
        "spawns[0].placement",
        world_kind,
        placement{ route_spawn{ "detour", 12.5 } },
        [](run_document& d, placement v) { return d.set_spawn_placement(0, std::move(v)); },
        [](const run_files& r) { return world_of(r).spawns[0].placement; });
    using anchor = std::variant<automatic, cell_xyz>;
    check_setter(
        "run_anchor",
        world_kind,
        anchor{ cell_xyz{ 16, 34311, 22477 } },
        [](run_document& d, anchor v) { return d.set_run_anchor(std::move(v)); },
        [](const run_files& r) { return world_of(r).run_anchor; });
    using radius = std::variant<automatic, double>;
    check_setter(
        "active_radius",
        world_kind,
        radius{ 250.0 },
        [](run_document& d, radius v) { return d.set_active_radius(std::move(v)); },
        [](const run_files& r) { return world_of(r).active_radius; });
}

TEST_CASE("run_document: a spawn picked on the mesh becomes a pose spawn", "[simulation][unit]")
{
    run_document document = run_document::from_load(make_run());
    const setup_pose picked{ .x = 4.0, .y = -2.0, .yaw = angle::from_degrees(45.0) };
    auto previous = document.set_spawn_pose(0, picked);
    REQUIRE(previous.has_value());
    CHECK(std::holds_alternative<route_spawn>(*previous));
    CHECK(
        world_of(document.files()).spawns[0].placement ==
        std::variant<route_spawn, pose_spawn>{ pose_spawn{ picked } });
    CHECK(document.state({ world_kind })->dirty);
    REQUIRE(document.set_spawn_placement(0, *previous).has_value());
    CHECK(world_of(document.files()).spawns[0].placement == *previous);
    CHECK_FALSE(locked_document().set_spawn_pose(0, picked).has_value());
}

TEST_CASE("run_document: host setup setters", "[simulation][unit]")
{
    check_setter(
        "name",
        host_kind,
        std::string{ "renamed" },
        [](run_document& d, std::string v) { return d.set_host_setup_name(0, std::move(v)); },
        [](const run_files& r) { return host_of(r, 0).name; });
    check_setter(
        "model.name",
        host_kind,
        std::string{ "other_model" },
        [](run_document& d, std::string v) { return d.set_model_name(0, std::move(v)); },
        [](const run_files& r) { return host_of(r, 0).model.name; });
    check_setter(
        "model.parameters",
        host_kind,
        std::string{ "target_speed: 5.0" },
        [](run_document& d, std::string v) { return d.set_model_parameters(0, std::move(v)); },
        [](const run_files& r) { return host_of(r, 0).model.parameters; });
    check_setter(
        "privileged.ideal_objects",
        host_kind,
        false,
        [](run_document& d, bool v) { return d.set_ideal_objects_allowed(0, v); },
        [](const run_files& r) { return host_of(r, 0).privileged.ideal_objects; });
    check_setter(
        "privileged.world_geometry",
        host_kind,
        false,
        [](run_document& d, bool v) { return d.set_world_geometry_allowed(0, v); },
        [](const run_files& r) { return host_of(r, 0).privileged.world_geometry; });
    check_setter(
        "actuation_delay",
        host_kind,
        std::uint32_t{ 2 },
        [](run_document& d, std::uint32_t v) { return d.set_actuation_delay(0, v); },
        [](const run_files& r) { return host_of(r, 0).actuation_delay; });

    const sensor_entry camera{ .name = "front", .kind = sensor_kind::camera, .model = "pinhole_raster" };
    check_setter(
        "sensors[0]",
        host_kind,
        camera,
        [](run_document& d, sensor_entry v) { return d.set_sensor(0, 0, std::move(v)); },
        [](const run_files& r) { return host_of(r, 0).sensors[0]; });
    check_setter(
        "sensors[0].name",
        host_kind,
        std::string{ "top_lidar" },
        [](run_document& d, std::string v) { return d.set_sensor_name(0, 0, std::move(v)); },
        [](const run_files& r) { return host_of(r, 0).sensors[0].name; });
    check_setter(
        "sensors[0].kind",
        host_kind,
        sensor_kind::camera,
        [](run_document& d, sensor_kind v) { return d.set_sensor_kind(0, 0, v); },
        [](const run_files& r) { return host_of(r, 0).sensors[0].kind; });
    check_setter(
        "sensors[0].model",
        host_kind,
        std::string{ "other_lidar" },
        [](run_document& d, std::string v) { return d.set_sensor_model(0, 0, std::move(v)); },
        [](const run_files& r) { return host_of(r, 0).sensors[0].model; });
    check_setter(
        "sensors[0].pose_binding",
        host_kind,
        pose_binding::world,
        [](run_document& d, pose_binding v) { return d.set_sensor_binding(0, 0, v); },
        [](const run_files& r) { return host_of(r, 0).sensors[0].binding; });
    check_setter(
        "sensors[0].mount",
        host_kind,
        mount_pose{ .position = { 1.0, 0.5, 2.0 } },
        [](run_document& d, mount_pose v) { return d.set_sensor_mount(0, 0, v); },
        [](const run_files& r) { return host_of(r, 0).sensors[0].mount; });
    check_setter(
        "sensors[0].rate_hz",
        host_kind,
        std::optional<double>{ 10.0 },
        [](run_document& d, std::optional<double> v) { return d.set_sensor_rate(0, 0, v); },
        [](const run_files& r) { return host_of(r, 0).sensors[0].rate_hz; });
    check_setter(
        "sensors[0].phase",
        host_kind,
        simulation_duration{ 5ms },
        [](run_document& d, simulation_duration v) { return d.set_sensor_phase(0, 0, v); },
        [](const run_files& r) { return host_of(r, 0).sensors[0].phase; });
    check_setter(
        "sensors[0].camera",
        host_kind,
        std::optional<camera_kind_settings>{ camera_kind_settings{ .width = 640 } },
        [](run_document& d, std::optional<camera_kind_settings> v) { return d.set_sensor_camera(0, 0, std::move(v)); },
        [](const run_files& r) { return host_of(r, 0).sensors[0].camera; });
    check_setter(
        "sensors[0].lidar",
        host_kind,
        std::optional<lidar_kind_settings>{ lidar_kind_settings{ .encoding = "quantized16" } },
        [](run_document& d, std::optional<lidar_kind_settings> v) { return d.set_sensor_lidar(0, 0, std::move(v)); },
        [](const run_files& r) { return host_of(r, 0).sensors[0].lidar; });
    check_setter(
        "sensors[0].parameters",
        host_kind,
        std::string{ "preset: vlp16" },
        [](run_document& d, std::string v) { return d.set_sensor_parameters(0, 0, std::move(v)); },
        [](const run_files& r) { return host_of(r, 0).sensors[0].parameters; });
}

TEST_CASE("run_document: a shared host setup changes for all its hosts", "[simulation][unit]")
{
    run_document document = run_document::from_load(make_run());
    REQUIRE(document.set_model_name(1, "other_model").has_value());
    CHECK(host_of(document.files(), 0).model.name == "other_model");
    CHECK(host_of(document.files(), 1).model.name == "other_model");
    CHECK(host_of(document.files(), 2).model.name == "example_lane_follower");
    CHECK(document.state({ host_kind, 0 }) == file_state{ true, 1 });
    CHECK(document.state({ host_kind, 1 }) == file_state{ true, 1 });
    CHECK(document.state({ host_kind, 2 }) == file_state{});

    REQUIRE(document.add_sensor(0, 2, sensor_entry{ .name = "front", .model = "pinhole_raster" }));
    CHECK(host_of(document.files(), 1).sensors.size() == 3);
    CHECK(host_of(document.files(), 2).sensors.size() == 2);
    auto removed = document.remove_sensor(1, 2);
    REQUIRE(removed.has_value());
    CHECK(removed->name == "front");
    CHECK(host_of(document.files(), 0).sensors.size() == 2);

    document.mark_saved({ host_kind, 1 });
    CHECK_FALSE(document.state({ host_kind, 0 })->dirty);
    CHECK_FALSE(document.state({ host_kind, 1 })->dirty);
}

TEST_CASE("run_document: vehicle files", "[simulation][unit]")
{
    run_document document = run_document::from_load(make_run());
    const document_vehicle vehicle{
        .files = { .contact_mesh = { "../vehicles/box.glb", 0x1234 } },
        .contact_mesh = { "vehicles/box.glb", true, { std::byte{ 1 } } },
    };
    auto previous = document.set_vehicle(2, vehicle);
    REQUIRE(previous.has_value());
    CHECK(previous->files.contact_mesh.path == "../vehicles/compact_car_contact.glb");
    CHECK(previous->files.display_model.has_value());
    CHECK(previous->contact_mesh.path == "vehicles/compact_car_contact.glb");
    CHECK(host_of(document.files(), 2).vehicle == vehicle.files);
    CHECK(document.files().hosts[2].contact_mesh.path == "vehicles/box.glb");
    CHECK_FALSE(document.files().hosts[2].display_model.has_value());
    CHECK(document.state({ host_kind, 2 }) == file_state{ true, 1 });
    CHECK(document.state({ host_kind, 0 }) == file_state{});
    CHECK(document.state({ scenario_kind }) == file_state{});

    REQUIRE(document.set_vehicle(2, std::move(*previous)).has_value());
    CHECK(host_of(document.files(), 2).vehicle == host_of(document.files(), 0).vehicle);
    CHECK_FALSE(locked_document().set_vehicle(2, vehicle).has_value());
}

TEST_CASE("run_document: visualization setters work in every state", "[simulation][unit]")
{
    const auto presentation = edit_kind::presentation;
    check_setter(
        "lidar.color_mode",
        scenario_kind,
        lidar_color_mode::height,
        [](run_document& d, lidar_color_mode v) { return d.set_lidar_color_mode(v); },
        [](const run_files& r) { return scenario_of(r).visualization.lidar.color_mode; },
        presentation);
    check_setter(
        "lidar.point_size",
        scenario_kind,
        0.1,
        [](run_document& d, double v) { return d.set_lidar_point_size(v); },
        [](const run_files& r) { return scenario_of(r).visualization.lidar.point_size; },
        presentation);
    using sun_value = std::variant<world_sun, sun_override>;
    check_setter(
        "environment.sun",
        scenario_kind,
        sun_value{ sun_override{ angle::from_degrees(120.0), angle::from_degrees(30.0), 90000.0 } },
        [](run_document& d, sun_value v) { return d.set_sun(std::move(v)); },
        [](const run_files& r) { return scenario_of(r).visualization.environment.sun; },
        presentation);
    check_setter(
        "environment.sky",
        scenario_kind,
        std::string{ "uniform" },
        [](run_document& d, std::string v) { return d.set_sky(std::move(v)); },
        [](const run_files& r) { return scenario_of(r).visualization.environment.sky; },
        presentation);
    check_setter(
        "camera.mode",
        scenario_kind,
        camera_mode::free_fly,
        [](run_document& d, camera_mode v) { return d.set_camera_mode(v); },
        [](const run_files& r) { return scenario_of(r).visualization.camera.mode; },
        presentation);
    check_setter(
        "camera.follow",
        scenario_kind,
        follow_camera{ .target = "host-b" },
        [](run_document& d, follow_camera v) { return d.set_follow_camera(std::move(v)); },
        [](const run_files& r) { return scenario_of(r).visualization.camera.follow; },
        presentation);
    using layers_value = std::optional<std::vector<std::string>>;
    const auto layers_of = [](const std::string id)
    {
        return [id](const run_files& r) -> layers_value
        {
            const auto& layers = scenario_of(r).visualization.layers;
            const auto found = layers.find(id);
            return found == layers.end() ? layers_value{} : layers_value{ found->second };
        };
    };
    check_setter(
        "layers.host-a",
        scenario_kind,
        layers_value{},
        [](run_document& d, layers_value v) { return d.set_layers("host-a", std::move(v)); },
        layers_of("host-a"),
        presentation);
    check_setter(
        "layers.host-b",
        scenario_kind,
        layers_value{ std::vector<std::string>{ "planner/path" } },
        [](run_document& d, layers_value v) { return d.set_layers("host-b", std::move(v)); },
        layers_of("host-b"),
        presentation);
    check_setter(
        "plots",
        scenario_kind,
        std::vector<plot_settings>{},
        [](run_document& d, std::vector<plot_settings> v) { return d.set_plots(std::move(v)); },
        [](const run_files& r) { return scenario_of(r).visualization.plots; },
        presentation);
    check_setter(
        "pause_on",
        scenario_kind,
        layers_value{},
        [](run_document& d, layers_value v) { return d.set_pause_on(std::move(v)); },
        [](const run_files& r) { return scenario_of(r).visualization.pause_on; },
        presentation);
}

TEST_CASE("run_document: adding and removing list entries", "[simulation][unit]")
{
    run_document document = run_document::from_load(make_run());
    const values original = values_of(document);

    REQUIRE(document.add_actor(1, added_actor{ .class_name = "truck" }));
    REQUIRE(document.add_route(0, drawn_route{ .name = "loop", .points = { { 0.0, 0.0 }, { 5.0, 0.0 } } }));
    REQUIRE(document.add_spawn(2, spawn_point{ .name = "end", .placement = route_spawn{ "loop", 5.0 } }));
    CHECK(world_of(document.files()).actors.added.size() == 2);
    CHECK(route_name(world_of(document.files()).routes[0]) == "loop");
    CHECK(world_of(document.files()).spawns[2].name == "end");
    CHECK(document.state({ world_kind }) == file_state{ true, 3 });
    CHECK(document.state({ scenario_kind }) == file_state{});

    auto spawn = document.remove_spawn(2);
    auto route = document.remove_route(0);
    auto actor = document.remove_actor(1);
    REQUIRE(spawn.has_value());
    REQUIRE(route.has_value());
    REQUIRE(actor.has_value());
    CHECK(spawn->name == "end");
    CHECK(route_name(*route) == "loop");
    CHECK(actor->class_name == "truck");
    CHECK(values_of(document) == original);
    CHECK(document.revision() == 6);

    // Out of range is refused and changes nothing
    CHECK_FALSE(document.add_actor(5, added_actor{}).has_value());
    CHECK_FALSE(document.remove_route(9).has_value());
    CHECK_FALSE(document.set_spawn_name(9, "x").has_value());
    CHECK_FALSE(document.set_sensor_name(0, 9, "x").has_value());
    CHECK_FALSE(document.set_host_spawn(9, "x").has_value());
    CHECK_FALSE(document.set_model_name(9, "x").has_value());
    CHECK(document.revision() == 6);

    run_document locked = locked_document();
    CHECK_FALSE(locked.add_actor(0, added_actor{}).has_value());
    CHECK_FALSE(locked.remove_route(0).has_value());
    CHECK_FALSE(locked.add_spawn(0, spawn_point{}).has_value());
    CHECK_FALSE(locked.add_sensor(0, 0, sensor_entry{}).has_value());
    CHECK_FALSE(locked.remove_sensor(0, 0).has_value());
    CHECK_FALSE(locked.add_host(0, host_entry{ .id = "host-d" }).has_value());
    CHECK_FALSE(locked.remove_host(0).has_value());
    CHECK(values_of(locked) == values_of(run_document::from_load(make_run())));
    CHECK(locked.revision() == 0);
}

TEST_CASE("run_document: adding and removing hosts", "[simulation][unit]")
{
    run_document document = run_document::from_load(make_run());
    REQUIRE(document.set_model_name(2, "edited").has_value());

    auto removed = document.remove_host(2);
    REQUIRE(removed.has_value());
    CHECK(removed->entry.id == "host-c");
    CHECK(removed->files.setup.path == "hosts/other.yaml");
    CHECK(removed->state == file_state{ true, 1 });
    CHECK(document.tabs().size() == 3);
    CHECK(scenario_of(document.files()).hosts.size() == 2);
    CHECK(document.state({ scenario_kind }) == file_state{ true, 1 });

    REQUIRE(document.add_host(2, std::move(*removed)));
    CHECK(document.tabs().size() == 4);
    CHECK(scenario_of(document.files()).hosts[2].id == "host-c");
    CHECK(host_of(document.files(), 2).model.name == "edited");
    CHECK(document.state({ host_kind, 2 }) == file_state{ true, 1 });

    // A new host naming a host setup of the run shares it
    REQUIRE(document.add_host(0, host_entry{ .id = "host-d", .setup = { "../hosts/other.yaml" }, .spawn = "start" }));
    CHECK(document.files().hosts[0].id == "host-d");
    CHECK(document.files().hosts[0].setup.path == "hosts/other.yaml");
    CHECK(host_of(document.files(), 0).model.name == "edited");
    const std::vector<document_tab> tabs = document.tabs();
    REQUIRE(tabs.size() == 4);
    CHECK(tabs[2].file == document_file{ host_kind, 0 });
    CHECK(tabs[2].hosts == std::vector<std::size_t>{ 0, 3 });
    CHECK(tabs[3].hosts == std::vector<std::size_t>{ 1, 2 });
}

TEST_CASE("run_document: renaming a host reports the slot change", "[simulation][unit]")
{
    run_document document = run_document::from_load(make_run());
    auto renamed = document.set_host_id(0, "host-x");
    REQUIRE(renamed.has_value());
    CHECK(renamed->previous == "host-a");
    CHECK(renamed->binding_changed);
    CHECK(scenario_of(document.files()).hosts[0].id == "host-x");
    CHECK(document.files().hosts[0].id == "host-x");
    CHECK(document.state({ scenario_kind }) == file_state{ true, 1 });
    CHECK(document.state({ host_kind, 0 }) == file_state{});
    // Only the id: the visualization still names host-a
    CHECK(scenario_of(document.files()).visualization.layers.contains("host-a"));

    auto same = document.set_host_id(0, "host-x");
    REQUIRE(same.has_value());
    CHECK_FALSE(same->binding_changed);

    auto back = document.set_host_id(0, renamed->previous);
    REQUIRE(back.has_value());
    CHECK(back->previous == "host-x");
    CHECK(document.files().hosts[0].id == "host-a");

    run_document locked = locked_document();
    REQUIRE_FALSE(locked.set_host_id(0, "host-x").has_value());
    CHECK(locked.files().hosts[0].id == "host-a");
}

TEST_CASE("run_document: replacing the world setup", "[simulation][unit]")
{
    run_document document = run_document::from_load(make_run());
    document_world other{ .reference = { "../worlds/other.yaml", std::nullopt } };
    other.file.emplace().path = "worlds/other.yaml";
    other.file->parsed.value = world_setup{ .name = "other" };
    other.state.dirty = true;

    auto previous = document.set_world(std::move(other));
    REQUIRE(previous.has_value());
    CHECK(previous->reference.path == "../worlds/kitti360_0000.yaml");
    CHECK(previous->file->path == "worlds/kitti360_0000.yaml");
    CHECK(previous->state == file_state{});
    CHECK(world_of(document.files()).name == "other");
    CHECK(scenario_of(document.files()).world.path == "../worlds/other.yaml");
    CHECK(document.state({ world_kind })->dirty);
    CHECK(document.state({ scenario_kind }) == file_state{ true, 1 });

    REQUIRE(document.set_world(std::move(*previous)).has_value());
    CHECK(world_of(document.files()) == world_of(make_run()));
    CHECK(document.state({ world_kind }) == file_state{});

    run_document locked = locked_document();
    CHECK_FALSE(locked.set_world(document_world{}).has_value());
    CHECK(world_of(locked.files()) == world_of(make_run()));
}

TEST_CASE("run_document: saving", "[simulation][unit]")
{
    run_document document = run_document::from_load(make_run());
    REQUIRE(document.set_scenario_name("renamed").has_value());
    REQUIRE(document.set_world_setup_name("renamed").has_value());
    REQUIRE(document.set_model_name(2, "renamed").has_value());

    document.mark_saved({ world_kind });
    CHECK_FALSE(document.state({ world_kind })->dirty);
    CHECK(document.state({ world_kind })->revision == 1);
    CHECK(document.state({ scenario_kind })->dirty);

    // What save_run completes with (15.6): here the run as it is
    const std::uint64_t at = document.revision();
    run_files saved = document.files();
    REQUIRE(document.apply_save(saved, at));
    for (const document_tab& tab : document.tabs())
    {
        CHECK_FALSE(tab.state.dirty);
    }
    CHECK(scenario_of(document.files()).name == "renamed");

    // Edited while saving: refused
    const std::uint64_t before_edit = document.revision();
    run_files stale = document.files();
    REQUIRE(document.set_scenario_name("again").has_value());
    auto refused = document.apply_save(stale, before_edit);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == static_cast<std::int32_t>(generic_error_kind::logic_error));
    CHECK(scenario_of(document.files()).name == "again");
    CHECK(document.state({ scenario_kind })->dirty);

    run_files fewer = document.files();
    fewer.hosts.pop_back();
    CHECK_FALSE(document.apply_save(std::move(fewer), document.revision()).has_value());
}

TEST_CASE("run_document: a file that didn't parse can't be edited", "[simulation][unit]")
{
    run_files run = make_run();
    run.hosts[2].setup.parsed.value.reset();
    run.world_file->parsed.value.reset();
    run_document document = run_document::from_load(std::move(run));
    CHECK(document.tabs().size() == 4);
    CHECK_FALSE(document.set_model_name(2, "x").has_value());
    CHECK_FALSE(document.set_world_setup_name("x").has_value());
    CHECK(document.set_model_name(0, "x").has_value());
    CHECK(document.set_scenario_name("x").has_value());
}
