// The mapping between run files and the protocol (docs/tasks/15-scenario.md §15.9)

#include "helpers/fake_host.h"
#include "helpers/fake_support.h"
#include "helpers/fake_world.h"
#include "helpers/network_fixture.h"

#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/simulation/random.h"
#include "avis/simulation/run_files_protocol.h"
#include "avis/simulation/run_files_validation.h"
#include "avis/simulation/run_files_yaml.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::simulation;
using namespace std::chrono_literals;

namespace keys = avis::network::keys;
namespace protocol = avis::network::protocol;
namespace pw = avis::network::protocol::world;
namespace ph = avis::network::protocol::host;
namespace wh = avis::network::protocol::world_host;

namespace
{
    // 04 §2.2–§2.4's example run
    constexpr std::string_view scenario_example = R"(avis_scenario: 2
name: "Drive 0000 – lane follower"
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

    constexpr std::string_view lidar_schema = R"(avis_parameters: 1
fields:
  preset: { type: enum, values: [hdl64e, vlp16], default: hdl64e }
)";

    constexpr std::string_view model_schema = R"(avis_parameters: 1
fields:
  target_speed: { type: number, default: 8.0, minimum: 0.0, maximum: 40.0, unit: m/s }
  objects: { type: enum, values: [ideal_objects, none], default: ideal_objects }
)";

    std::vector<std::byte> bytes(const std::size_t size, const std::uint8_t seed)
    {
        std::vector<std::byte> out(size);
        for (std::size_t i = 0; i < size; ++i)
        {
            out[i] = std::byte(static_cast<std::uint8_t>(seed + i));
        }
        return out;
    }

    run_files make_run(const std::string_view scenario = scenario_example)
    {
        run_files run;
        run.scenario_file.path = "scenarios/drive.avis.yaml";
        run.scenario_file.read = true;
        run.scenario_file.text = scenario;
        run.scenario_file.parsed = parse_scenario(scenario, "drive.avis.yaml");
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
            h.setup.path = "hosts/lane_follower.yaml";
            h.setup.read = true;
            h.setup.text = host_example;
            h.setup.parsed = parse_host_setup(host_example, "lane_follower.yaml", entry.id);
            REQUIRE(h.setup.parsed.ok());
            h.contact_mesh = loaded_mesh{ "vehicles/compact_car_contact.glb", true, bytes(300, 1) };
            h.display_model = loaded_mesh{ "vehicles/compact_car.glb", true, bytes(500, 7) };
        }
        return run;
    }

    std::string with(std::string text, const std::string_view from, const std::string_view to)
    {
        const std::size_t at = text.find(from);
        REQUIRE(at != std::string::npos);
        text.replace(at, from.size(), to);
        return text;
    }

    // The wire bytes of a message, to compare requests whole
    template<typename T>
    std::vector<std::byte> wire(const T& message)
    {
        auto encoded = network::encode_message(0, message);
        REQUIRE(encoded.has_value());
        const auto view = std::as_const(*encoded).span();
        return { view.begin(), view.end() };
    }

    template<typename T>
    T through_the_wire(const T& message)
    {
        auto encoded = network::encode_message(0, message);
        REQUIRE(encoded.has_value());
        auto decoded = network::decode_message<T>(std::as_const(*encoded).span());
        REQUIRE(decoded.has_value());
        return std::move(decoded->second);
    }

    // What the example run's World offers, as a describe reply
    pw::describe_reply example_world_describe()
    {
        pw::describe_reply reply;
        reply.worlds.push_back(
            pw::world_entry{
                .world_id = "kitti360_2013_05_28_drive_0000",
                .name = "KITTI-360 drive 0000",
                .manifest_hash = "5b1e00000000009d",
                .capabilities = { pw::world_capability::recorded_actors,
                                  pw::world_capability::stationary_actors,
                                  pw::world_capability::semantics,
                                  pw::world_capability::reflectivity },
                .routes = { "recorded_drive" },
                .spawns = {},
                .recorded_time = { 1'369'730'762'783'950'352, 1'369'730'762'783'950'352 + 1'200'000'000'000 },
                .main_drive = "2013_05_28_drive_0000",
            });
        reply.sensor_models.push_back(
            wh::sensor_model_info{
                .name = "raycast_mesh",
                .version = "1.0",
                .kind = wh::sensor_kind::lidar,
                .pose_bindings = { wh::pose_binding::vehicle, wh::pose_binding::world },
                .world_content = { wh::world_content::mesh },
                .parameters_schema = std::string{ lidar_schema },
                .default_rate_hz = 10.0f,
            });
        reply.sensor_models.push_back(
            wh::sensor_model_info{
                .name = "ideal_gnss_imu",
                .version = "1.0",
                .kind = wh::sensor_kind::gnss_imu,
                .pose_bindings = { wh::pose_binding::vehicle },
                .default_rate_hz = 100.0f,
            });
        return reply;
    }

    ph::describe_reply example_host_describe()
    {
        ph::describe_reply reply;
        reply.models.push_back(
            ph::model_info{
                .name = "example_lane_follower",
                .version = "1.0",
                .description = "Follows the lane of its route",
                .parameters_schema = std::string{ model_schema },
            });
        reply.models.push_back(ph::model_info{ .name = "recorded_trajectory", .version = "1.0" });
        return reply;
    }

    // A World's load reply for the example run
    pw::load_reply example_load_reply()
    {
        pw::load_reply reply;
        reply.run_frame.anchor_cell = 0x1234;
        reply.step_count = 6'001;
        pw::loaded_host host;
        host.host_id = "host-a";
        host.vehicle_entity = protocol::make_entity_id(protocol::entity_source::world, 0, 17);
        host.initial_state.pose.position = Eigen::Vector3d{ 1.0, 2.0, 0.5 };
        reply.hosts.push_back(host);
        return reply;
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
} // namespace

TEST_CASE("run files protocol: the World's load request", "[simulation][unit]")
{
    const run_files run = make_run();
    const std::vector<std::uint8_t> debug_modes{ 1 };
    const auto request = to_world_load_request(run, debug_modes);
    REQUIRE(request.has_value());

    CHECK(request->scenario_name == "Drive 0000 – lane follower");
    CHECK(request->world_setup == world_example);
    CHECK(request->timestep_ns == 20'000'000);
    CHECK(request->random_seed == 42);
    CHECK_FALSE(request->duration_ns.has_value());
    CHECK_FALSE(request->sun_override.has_value());
    REQUIRE(request->hosts.size() == 1);
    CHECK(request->hosts[0].host_id == "host-a");
    CHECK(request->hosts[0].host_index == 0);
    CHECK(request->hosts[0].spawn == "start");
    CHECK(request->hosts[0].route == std::optional<std::string>{ "recorded_drive" });
    CHECK(request->hosts[0].visibility_group == "shared");
    CHECK(request->hosts[0].debug_mode == 1);
    CHECK(to_world_load_request(run)->hosts[0].debug_mode == 0);

    SECTION("a fixed duration, a sun override and more hosts")
    {
        std::string text = with(std::string{ scenario_example }, "duration: recorded", "duration: 120s");
        text = with(text, "sun: world", "sun: { azimuth: 90deg, elevation: 30deg, illuminance: 80000 }");
        text = with(
            text,
            "visualization:",
            "  - { id: host-b, setup: ../hosts/lane_follower.yaml, spawn: junction, visibility_group: blue }\n"
            "visualization:");
        const run_files changed = make_run(text);
        const auto other = to_world_load_request(changed, debug_modes);
        REQUIRE(other.has_value());
        CHECK(other->duration_ns == std::optional<std::int64_t>{ 120'000'000'000 });
        REQUIRE(other->sun_override.has_value());
        CHECK(other->sun_override->azimuth == static_cast<float>(std::numbers::pi / 2));
        CHECK(other->sun_override->elevation == static_cast<float>(std::numbers::pi / 6));
        CHECK(other->sun_override->illuminance == 80'000.0f);
        REQUIRE(other->hosts.size() == 2);
        CHECK(other->hosts[1].host_id == "host-b");
        CHECK(other->hosts[1].host_index == 1);
        CHECK(other->hosts[1].spawn == "junction");
        CHECK_FALSE(other->hosts[1].route.has_value());
        CHECK(other->hosts[1].visibility_group == "blue");
        CHECK(other->hosts[1].debug_mode == 0);
    }
    SECTION("nothing else of visualization reaches it")
    {
        std::string text = with(std::string{ scenario_example }, "color_mode: intensity", "color_mode: height");
        text = with(text, "point_size: 0.05", "point_size: 0.2");
        text = with(text, "sky: procedural", "sky: overcast");
        text = with(text, "mode: follow", "mode: free_fly");
        text = with(text, "lag: 0.3s", "lag: 1s");
        text = with(text, "layers: { host-a: [planner/candidates, perception/clusters] }", "layers: {}");
        text = with(text, "host-a/planner.cost", "host-a/other");
        text = with(text, "pause_on: [contact_start, left_drivable, host_fault]", "pause_on: []");
        CHECK(wire(*to_world_load_request(make_run(text), debug_modes)) == wire(*request));
    }
    SECTION("a run that didn't parse is refused")
    {
        run_files broken = run;
        broken.world_file->parsed.value.reset();
        CHECK_FALSE(to_world_load_request(broken).has_value());
        broken.scenario_file.parsed.value.reset();
        CHECK_FALSE(to_world_load_request(broken).has_value());
    }
}

TEST_CASE("run files protocol: a host's load request", "[simulation][unit]")
{
    const run_files run = make_run();
    const pw::load_reply reply = example_load_reply();
    const auto request = to_host_load_request(run, 0, reply, "world-0");
    REQUIRE(request.has_value());

    CHECK(request->host_setup == host_example);
    REQUIRE(request->contact_mesh.size() == 300);
    CHECK(request->contact_mesh[0] == 1);
    CHECK(request->contact_mesh[299] == static_cast<std::uint8_t>(300));
    REQUIRE(request->display_model.has_value());
    CHECK(request->display_model->size() == 500);
    CHECK(request->display_model->front() == 7);
    CHECK(request->world_id == "world-0");
    CHECK(request->host_index == 0);
    CHECK(request->random_seed == host_seed(42, "host-a"));
    CHECK(request->timestep_ns == 20'000'000);
    CHECK(request->step_count == 6'001);
    CHECK(request->run_frame.anchor_cell == 0x1234);
    CHECK(request->vehicle_entity == reply.hosts[0].vehicle_entity);
    CHECK(request->initial_state.pose.position == reply.hosts[0].initial_state.pose.position);
    CHECK(request->route == std::optional<std::string>{ "recorded_drive" });
    CHECK(request->enabled_layers == std::vector<std::string>{ "planner/candidates", "perception/clusters" });

    SECTION("of visualization only the host's layers reach it")
    {
        std::string text = with(std::string{ scenario_example }, "color_mode: intensity", "color_mode: ring");
        text = with(text, "sun: world", "sun: { azimuth: 0deg, elevation: 10deg, illuminance: 100 }");
        text = with(text, "mode: follow", "mode: free_fly");
        text = with(text, "host-a/planner.cost", "host-a/other");
        text = with(text, "pause_on: [contact_start, left_drivable, host_fault]", "pause_on: [host_fault]");
        CHECK(wire(*to_host_load_request(make_run(text), 0, reply, "world-0")) == wire(*request));

        text = with(text, "layers: { host-a: [planner/candidates, perception/clusters] }", "layers: {}");
        const auto without = to_host_load_request(make_run(text), 0, reply, "world-0");
        REQUIRE(without.has_value());
        CHECK(without->enabled_layers.empty());
    }
    SECTION("refusals")
    {
        CHECK_FALSE(to_host_load_request(run, 1, reply, "world-0").has_value());

        pw::load_reply other = reply;
        other.hosts[0].host_id = "host-b";
        CHECK_FALSE(to_host_load_request(run, 0, other, "world-0").has_value());

        run_files unread = run;
        unread.hosts[0].contact_mesh.read = false;
        CHECK_FALSE(to_host_load_request(unread, 0, reply, "world-0").has_value());

        run_files unparsed = run;
        unparsed.hosts[0].setup.parsed.value.reset();
        CHECK_FALSE(to_host_load_request(unparsed, 0, reply, "world-0").has_value());
    }
}

TEST_CASE("run files protocol: catalogues from describe replies", "[simulation][unit]")
{
    const world_catalogue world = to_world_catalogue(through_the_wire(example_world_describe()));
    REQUIRE(world.worlds.size() == 1);
    const catalogue_world& entry = world.worlds[0];
    CHECK(entry.id == "kitti360_2013_05_28_drive_0000");
    CHECK(entry.name == "KITTI-360 drive 0000");
    CHECK(entry.manifest_hash == std::optional<std::uint64_t>{ 0x5b1e00000000009dULL });
    CHECK(
        entry.capabilities == std::vector<world_capability>{ world_capability::recorded_actors,
                                                             world_capability::stationary_actors,
                                                             world_capability::semantics,
                                                             world_capability::reflectivity });
    CHECK(entry.routes == std::vector<std::string>{ "recorded_drive" });
    CHECK(entry.recorded_time.length() == 1'200s);
    CHECK(entry.main_drive == "2013_05_28_drive_0000");
    CHECK_FALSE(entry.frame_count.has_value());

    REQUIRE(world.sensor_models.size() == 2);
    const catalogue_sensor_model& lidar = world.sensor_models[0];
    CHECK(lidar.kind == sensor_kind::lidar);
    CHECK(lidar.pose_bindings == std::vector<pose_binding>{ pose_binding::vehicle, pose_binding::world });
    CHECK(lidar.world_content == std::vector<world_content>{ world_content::mesh });
    CHECK(lidar.schema_error.empty());
    REQUIRE(lidar.schema.field("preset") != nullptr);
    CHECK(lidar.default_rate_hz == 10.0);
    const catalogue_sensor_model& gnss = world.sensor_models[1];
    CHECK(gnss.kind == sensor_kind::gnss_imu);
    CHECK(gnss.schema_error.empty()); // an empty schema: no parameters
    CHECK(gnss.schema.fields.empty());

    const host_catalogue host = to_host_catalogue(through_the_wire(example_host_describe()));
    REQUIRE(host.models.size() == 2);
    CHECK(host.models[0].name == "example_lane_follower");
    CHECK(host.models[0].description == "Follows the lane of its route");
    REQUIRE(host.models[0].schema.field("target_speed") != nullptr);
    CHECK(host.models[1].schema.fields.empty());

    SECTION("a broken schema becomes schema_error")
    {
        pw::describe_reply describe = example_world_describe();
        describe.sensor_models[0].parameters_schema = "avis_parameters: 1\nfields:\n  preset: { type: colour }\n";
        const world_catalogue broken = to_world_catalogue(describe);
        CHECK(broken.sensor_models[0].schema.fields.empty());
        CHECK(broken.sensor_models[0].schema_error.find("preset") != std::string::npos);

        ph::describe_reply models = example_host_describe();
        models.models[0].parameters_schema = "fields: [";
        CHECK_FALSE(to_host_catalogue(models).models[0].schema_error.empty());
    }
    SECTION("a manifest hash that isn't 16 hex digits is absent")
    {
        for (const std::string_view hash : { "", "5b1e", "5b1e00000000009dx", "zb1e00000000009d", "+b1e00000000009d" })
        {
            pw::describe_reply describe = example_world_describe();
            describe.worlds[0].manifest_hash = hash;
            CHECK_FALSE(to_world_catalogue(describe).worlds[0].manifest_hash.has_value());
        }
        pw::describe_reply upper = example_world_describe();
        upper.worlds[0].manifest_hash = "5B1E00000000009D";
        CHECK(
            to_world_catalogue(upper).worlds[0].manifest_hash == std::optional<std::uint64_t>{ 0x5b1e00000000009dULL });
    }
}

TEST_CASE("run files protocol: diagnostics", "[simulation][unit]")
{
    SECTION("round trip")
    {
        for (const diagnostic& d :
             { diagnostic{ diagnostic_severity::error, "world.spawns[0].at", "past the route's end", std::nullopt },
               diagnostic{
                   diagnostic_severity::warning, "host-a.sensors[0].parameters", "effective: vlp16", std::nullopt } })
        {
            CHECK(
                from_protocol(through_the_wire(pw::load_reply{ .diagnostics = { to_protocol(d) } }).diagnostics[0]) ==
                d);
        }
        CHECK(
            from_protocol(protocol::diagnostic{ protocol::severity::info, "world", "note" }).severity ==
            diagnostic_severity::warning);
    }

    const run_files run = make_run();

    SECTION("the World's are located in their file")
    {
        const std::vector<protocol::diagnostic> world_diagnostics{
            { protocol::severity::error, "world.spawns[0].at", "past the route's end" },
            { protocol::severity::warning, "host-a.sensors[0].parameters", "effective: vlp16" },
            { protocol::severity::error, "hosts[0].spawn", "not on the ground" },
        };
        const std::vector<diagnostic> out = from_world_diagnostics(world_diagnostics, run);
        INFO(all_messages(out));
        REQUIRE(out.size() == 3);
        CHECK(out[0].path == "world.spawns[0].at");
        REQUIRE(out[0].location.has_value());
        CHECK(out[0].location->file == "kitti360_0000.yaml");
        CHECK(out[0].location->line == 14);
        REQUIRE(out[1].location.has_value());
        CHECK(out[1].location->file == "lane_follower.yaml");
        CHECK(out[1].location->line == 8);
        REQUIRE(out[2].location.has_value());
        CHECK(out[2].location->file == "drive.avis.yaml");
        CHECK(out[2].location->line == 13);
    }
    SECTION("a host's take the scenario's id")
    {
        const std::vector<protocol::diagnostic> host_diagnostics{
            { protocol::severity::error, "host.model.parameters.target_speed", "50 is above the maximum 40" },
            { protocol::severity::warning, "host", "model rebuilt" },
            { protocol::severity::warning, "hostile.thing", "kept as it is" },
        };
        const std::vector<diagnostic> out = from_host_diagnostics(host_diagnostics, run, 0);
        INFO(all_messages(out));
        REQUIRE(out.size() == 3);
        CHECK(out[0].path == "host-a.model.parameters.target_speed");
        CHECK(out[0].severity == diagnostic_severity::error);
        REQUIRE(out[0].location.has_value());
        CHECK(out[0].location->file == "lane_follower.yaml");
        CHECK(out[0].location->line == 12);
        CHECK(out[1].path == "host-a");
        CHECK(out[2].path == "hostile.thing");
    }
}

namespace
{
    // The Workbench's side of the loopback, just what this test needs
    class probe
    {
    public:
        explicit probe(network::session& session) :
            session_{ session },
            session_id_{ keys::generate_session_id() },
            presence_{ tests::make_liveliness(session, tests::checked_key(keys::workbench_liveliness(session_id_))) }
        {}

        pw::describe_reply describe_world(const std::string& id)
        {
            return tests::call<pw::describe_reply>(
                session_,
                tests::checked_key(keys::world_rpc(id, keys::discovery_method::describe)),
                pw::describe_request{ 1, 0 },
                10s);
        }

        ph::describe_reply describe_host(const std::string& id)
        {
            return tests::call<ph::describe_reply>(
                session_,
                tests::checked_key(keys::host_rpc(id, keys::discovery_method::describe)),
                ph::describe_request{ 1, 0 },
                10s);
        }

        void connect(const std::string& world_id, const std::string& host_id, const std::string& as_host_id)
        {
            REQUIRE(
                tests::call<pw::connect_reply>(
                    session_,
                    tests::checked_key(keys::world_rpc(world_id, keys::discovery_method::connect)),
                    pw::connect_request{ .protocol_major = 1, .session_id = session_id_ },
                    10s)
                    .status == protocol::connect_status::ok);
            REQUIRE(
                tests::call<ph::connect_reply>(
                    session_,
                    tests::checked_key(keys::host_rpc(host_id, keys::discovery_method::connect)),
                    ph::connect_request{ .protocol_major = 1, .session_id = session_id_, .as_host_id = as_host_id },
                    10s)
                    .status == protocol::connect_status::ok);
        }

        pw::load_reply load_world(const std::string& world_id, const pw::load_request& request)
        {
            return tests::call<pw::load_reply>(
                session_,
                tests::checked_key(keys::session_world_rpc(session_id_, world_id, keys::world_method::load)),
                request,
                30s);
        }

        ph::load_reply load_host(const std::string& as_host_id, const ph::load_request& request)
        {
            return tests::call<ph::load_reply>(
                session_,
                tests::checked_key(keys::session_host_rpc(session_id_, as_host_id, keys::host_method::load)),
                request,
                30s);
        }

    private:
        network::session& session_;
        std::string session_id_;
        network::liveliness_token presence_;
    };
} // namespace

TEST_CASE_METHOD(
    tests::network_fixture, "run files protocol: the example run against a fake World and a fake host", "[simulation]")
{
    open_sessions(1, 1);
    tests::fake_world the_world{ world(), tests::fake_world_options{ .catalogue = example_world_describe() } };
    tests::fake_host the_host{ host(),
                               tests::fake_host_options{ .host_id = "dh-1", .catalogue = example_host_describe() } };
    settle();
    probe workbench_side{ workbench() };

    const run_files run = make_run();
    const world_catalogue world_view = to_world_catalogue(workbench_side.describe_world("world-0"));
    const std::vector<host_catalogue> host_views{ to_host_catalogue(workbench_side.describe_host("dh-1")) };
    CHECK(host_views[0].host_id == "dh-1");

    std::vector<diagnostic> diagnostics = validate_local(run);
    const std::vector<diagnostic> catalogue_diagnostics = validate_against_catalogues(run, world_view, host_views);
    diagnostics.insert(diagnostics.end(), catalogue_diagnostics.begin(), catalogue_diagnostics.end());
    INFO(all_messages(diagnostics));
    CHECK(diagnostics.empty());

    // The mapped requests are what the fakes accept
    workbench_side.connect("world-0", "dh-1", "host-a");
    const auto world_request = to_world_load_request(run);
    REQUIRE(world_request.has_value());
    const pw::load_reply world_reply = workbench_side.load_world("world-0", *world_request);
    REQUIRE(world_reply.status == pw::load_status::ok);
    REQUIRE(world_reply.hosts.size() == 1);

    const auto host_request = to_host_load_request(run, 0, world_reply, "world-0");
    REQUIRE(host_request.has_value());
    const ph::load_reply host_reply = workbench_side.load_host("host-a", *host_request);
    CHECK(host_reply.status == ph::load_status::ok);
    CHECK(from_host_diagnostics(host_reply.diagnostics, run, 0).empty());
}
