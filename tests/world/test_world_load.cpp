// The World's load (docs/tasks/19-world.md §19.6, docs/design/05-world.md §4, 02 §5.5, 02a §3.1, §4.5): on the
// synthetic test world with hosts that are only their requests, a valid load replies with the run frame, the step
// count and initial states on the ground; a wrong manifest hash, an unknown world, spawn or route, a window in frames
// and a World without DXR 1.1 give their statuses; register_vehicle refuses an oversized and an open contact mesh and
// an unlisted host; subscribe clamps a rate above the step rate with a warning and refuses an unknown model; every
// host subscribed fixes R; registrations after step 0 are refused; and unload then load of the same world reuses its
// resident tiles. Also the pieces on their own: capture schedules, closed meshes, the subscription checks.

#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"
#include "world/geometry/ground_rule.h"
#include "world/run_loader.h"
#include "world/sensors/capture_schedule.h"
#include "world/sensors/sensor_model_registry.h"
#include "world/step_executor.h"
#include "world/subscriptions.h"
#include "world/vehicle_registration.h"
#include "world/world_store.h"

#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/runtime.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/simulation/random.h"
#include "avis/world_asset/routes.h"
#include "avis/world_asset/world_asset_pack.h"

#include <Eigen/Geometry>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;
using Catch::Matchers::ContainsSubstring;

namespace
{
    namespace protocol = network::protocol;
    namespace control = network::protocol::world;
    namespace wh = network::protocol::world_host;

    constexpr std::int64_t step_20ms = 20'000'000;
    constexpr std::string_view session = "0123456789abcdef";

    std::filesystem::path synthetic_directory()
    {
        return std::filesystem::path{ AVIS_TEST_WORLDS_DIRECTORY } / "synthetic";
    }

    world_asset::manifest synthetic_manifest()
    {
        auto pack = world_asset::world_asset_pack::open(synthetic_directory());
        REQUIRE(pack.has_value());
        return pack->manifest();
    }

    world_asset::route synthetic_drive()
    {
        auto pack = world_asset::world_asset_pack::open(synthetic_directory());
        REQUIRE(pack.has_value());
        auto routes = pack->read_routes();
        REQUIRE(routes.has_value());
        const world_asset::route* route = routes->find_route("recorded_drive");
        REQUIRE(route != nullptr);
        return *route;
    }

    // ---- glTF files written here, so each mesh is exactly what a test needs

    struct test_mesh
    {
        std::vector<std::array<float, 3>> positions; // glTF axes (y up)
        std::vector<std::uint32_t> indices;
    };

    // A tetrahedron with outward faces, its corner at origin and its edges `size` long
    test_mesh tetrahedron(const float size = 1.0f, const std::array<float, 3> origin = { 0, 0, 0 })
    {
        test_mesh mesh;
        for (const std::array<float, 3>& corner :
             { std::array<float, 3>{ 0, 0, 0 }, { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } })
        {
            mesh.positions.push_back(
                { origin[0] + size * corner[0], origin[1] + size * corner[1], origin[2] + size * corner[2] });
        }
        mesh.indices = { 0, 2, 1, 0, 1, 3, 0, 3, 2, 1, 2, 3 };
        return mesh;
    }

    test_mesh joined(const std::vector<test_mesh>& meshes)
    {
        test_mesh all;
        for (const test_mesh& mesh : meshes)
        {
            const auto base = static_cast<std::uint32_t>(all.positions.size());
            all.positions.insert(all.positions.end(), mesh.positions.begin(), mesh.positions.end());
            for (const std::uint32_t index : mesh.indices)
            {
                all.indices.push_back(base + index);
            }
        }
        return all;
    }

    // A .glb with one node, one mesh and one indexed primitive
    std::vector<std::uint8_t> glb(const test_mesh& mesh)
    {
        std::array<float, 3> low{ 1e30f, 1e30f, 1e30f };
        std::array<float, 3> high{ -1e30f, -1e30f, -1e30f };
        for (const auto& p : mesh.positions)
        {
            for (std::size_t axis = 0; axis < 3; ++axis)
            {
                low[axis] = std::min(low[axis], p[axis]);
                high[axis] = std::max(high[axis], p[axis]);
            }
        }
        const std::size_t position_bytes = mesh.positions.size() * 12;
        const std::size_t index_bytes = mesh.indices.size() * 4;
        std::string json = std::format(
            R"({{"asset":{{"version":"2.0"}},"scene":0,"scenes":[{{"nodes":[0]}}],"nodes":[{{"mesh":0}}],)"
            R"("meshes":[{{"primitives":[{{"attributes":{{"POSITION":0}},"indices":1}}]}}],)"
            R"("buffers":[{{"byteLength":{}}}],)"
            R"("bufferViews":[{{"buffer":0,"byteOffset":0,"byteLength":{},"target":34962}},)"
            R"({{"buffer":0,"byteOffset":{},"byteLength":{},"target":34963}}],)"
            R"("accessors":[{{"bufferView":0,"componentType":5126,"count":{},"type":"VEC3",)"
            R"("min":[{},{},{}],"max":[{},{},{}]}},)"
            R"({{"bufferView":1,"componentType":5125,"count":{},"type":"SCALAR"}}]}})",
            position_bytes + index_bytes,
            position_bytes,
            position_bytes,
            index_bytes,
            mesh.positions.size(),
            low[0],
            low[1],
            low[2],
            high[0],
            high[1],
            high[2],
            mesh.indices.size());
        while (json.size() % 4 != 0)
        {
            json += ' ';
        }
        std::vector<std::uint8_t> binary(position_bytes + index_bytes);
        std::memcpy(binary.data(), mesh.positions.data(), position_bytes);
        std::memcpy(binary.data() + position_bytes, mesh.indices.data(), index_bytes);

        std::vector<std::uint8_t> file;
        const auto put32 = [&](const std::uint32_t value)
        {
            for (int shift = 0; shift < 32; shift += 8)
            {
                file.push_back(static_cast<std::uint8_t>(value >> shift));
            }
        };
        put32(0x46546C67); // "glTF"
        put32(2);
        put32(static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + binary.size()));
        put32(static_cast<std::uint32_t>(json.size()));
        put32(0x4E4F534A); // "JSON"
        file.insert(file.end(), json.begin(), json.end());
        put32(static_cast<std::uint32_t>(binary.size()));
        put32(0x004E4942); // "BIN\0"
        file.insert(file.end(), binary.begin(), binary.end());
        return file;
    }

    std::vector<std::uint8_t> file_bytes(const std::filesystem::path& path)
    {
        std::ifstream file{ path, std::ios::binary };
        REQUIRE(file.good());
        return { std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
    }

    // A vehicle-sized closed contact mesh: a 4 m tetrahedron
    std::vector<std::uint8_t> contact_mesh()
    {
        return glb(tetrahedron(4.0f));
    }

    // ---- Sensor models for the tests: a lidar whose range sizes R, a gnss_imu, and a camera needing textures

    constexpr std::string_view lidar_schema = R"(avis_parameters: 1
fields:
  range: { type: number, default: 100, minimum: 1, maximum: 400, unit: m }
  channels: { type: integer, default: 32, minimum: 1, maximum: 128 }
)";

    std::optional<double> range_of(const std::string_view parameters)
    {
        const std::size_t at = parameters.find("range: ");
        if (at == std::string_view::npos)
        {
            return std::nullopt;
        }
        return std::stod(std::string{ parameters.substr(at + 7) });
    }

    sensors::sensor_model_registry test_models()
    {
        sensors::sensor_model_registry registry;
        REQUIRE(registry
                    .add(
                        { .info = { .name = "test_lidar",
                                    .version = "1",
                                    .kind = wh::sensor_kind::lidar,
                                    .pose_bindings = { wh::pose_binding::vehicle },
                                    .world_content = { wh::world_content::mesh, wh::world_content::semantics },
                                    .parameters_schema = std::string{ lidar_schema },
                                    .default_rate_hz = 10.0f },
                          .tile_radius = range_of })
                    .has_value());
        REQUIRE(registry
                    .add(
                        { .info = { .name = "test_gnss",
                                    .version = "1",
                                    .kind = wh::sensor_kind::gnss_imu,
                                    .pose_bindings = { wh::pose_binding::vehicle, wh::pose_binding::world },
                                    .default_rate_hz = 100.0f } })
                    .has_value());
        REQUIRE(registry
                    .add(
                        { .info = { .name = "test_camera",
                                    .version = "1",
                                    .kind = wh::sensor_kind::camera,
                                    .pose_bindings = { wh::pose_binding::vehicle },
                                    .world_content = { wh::world_content::mesh, wh::world_content::textures },
                                    .default_rate_hz = 10.0f } })
                    .has_value());
        return registry;
    }

    wh::sensor_subscription
        lidar(std::string name, std::optional<float> rate = std::nullopt, std::string parameters = {})
    {
        return { .name = std::move(name),
                 .kind = wh::sensor_kind::lidar,
                 .model = "test_lidar",
                 .rate_hz = rate,
                 .kind_parameters = wh::lidar_kind_parameters{},
                 .parameters = std::move(parameters) };
    }

    wh::sensor_subscription gnss(std::string name, std::optional<float> rate = std::nullopt)
    {
        return { .name = std::move(name),
                 .kind = wh::sensor_kind::gnss_imu,
                 .model = "test_gnss",
                 .rate_hz = rate,
                 .kind_parameters = protocol::no_fields{} };
    }

    std::string messages(const std::vector<protocol::diagnostic>& diagnostics)
    {
        std::string text;
        for (const protocol::diagnostic& d : diagnostics)
        {
            text += std::format("{}: {}\n", d.path, d.message);
        }
        return text;
    }

    // ---- World setups on the synthetic world

    std::string
        setup_text(const std::string_view extra_spawns = "", const std::string_view window = "{ start: 0s, end: 6s }")
    {
        return std::format(
            R"(avis_world_setup: 1
name: "Synthetic"
world: {{ id: synthetic, manifest_hash: {:016x} }}
window: {}
routes:
  - {{ name: recorded_drive }}
  - {{ name: drawn, points: [[172, -176.8], [195, -176.8]] }}
spawns:
  - {{ name: start, on_route: recorded_drive, at: 20m }}
  - {{ name: deck, pose: {{ position: [162.8, -176.8], yaw: 90deg }} }}
  - {{ name: road_under_deck, pose: {{ position: [162.8, -176.8, 162.2], yaw: 0deg }} }}
  - {{ name: on_drawn, on_route: drawn, at: 5m }}
{})",
            synthetic_manifest().manifest_hash,
            window,
            extra_spawns);
    }

    control::load_request load_request(
        std::vector<control::load_host> hosts,
        std::string setup = setup_text(),
        std::optional<std::int64_t> duration_ns = std::nullopt)
    {
        return { .scenario_name = "test",
                 .world_setup = std::move(setup),
                 .timestep_ns = step_20ms,
                 .random_seed = 42,
                 .duration_ns = duration_ns,
                 .hosts = std::move(hosts) };
    }

    control::load_host host(std::string id, const std::uint8_t index, std::string spawn = "start")
    {
        return {
            .host_id = std::move(id), .host_index = index, .spawn = std::move(spawn), .visibility_group = "shared"
        };
    }

    runtime_configuration load_runtime_configuration()
    {
        runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 4; // the store's two loaders, the executor, and one to spare
        return configuration;
    }

    // A World's run without the service or the network: the store, the asset cache, the models and the executor
    class load_fixture
    {
    protected:
        explicit load_fixture(const bool gpu_supported = true) :
            runtime_{ load_runtime_configuration() },
            models_{ test_models() }
        {
            auto store = world_store::create(avis::runtime::io_context(), avis::runtime::thread_pool());
            REQUIRE(store.has_value());
            store_ = std::move(*store);
            cache_ = std::make_unique<scene::asset_cache>(avis::runtime::io_context());
            worlds_ = { { .world_id = "synthetic", .directory = synthetic_directory() } };
            auto executor = step_executor::create(
                avis::runtime::thread_pool(),
                *store_,
                *store_,
                models_,
                *cache_,
                { .world_id = "world-0",
                  .worlds = worlds_,
                  .gpu_supported = gpu_supported,
                  .gpu_missing = "the adapter's ray tracing tier is 1.0, not 1.1",
                  .mesh_directory = meshes_.path() / "vehicles" });
            REQUIRE(executor.has_value());
            executor_ = std::move(*executor);
        }

        ~load_fixture()
        {
            executor_.reset();
            store_.reset();
            cache_.reset();
        }

        control::load_reply load(control::load_request request)
        {
            std::promise<control::load_reply> replied;
            executor_->load(
                std::string{ session },
                std::move(request),
                [&replied](control::load_reply reply) { replied.set_value(std::move(reply)); });
            return replied.get_future().get();
        }

        wh::register_vehicle_reply register_host(
            std::string id,
            std::vector<std::uint8_t> mesh = contact_mesh(),
            std::uint16_t major = network::world_host_api.major)
        {
            return executor_->register_vehicle(
                { .host_id = std::move(id),
                  .world_host_api_major = major,
                  .world_host_api_minor = network::world_host_api.minor,
                  .contact_mesh = std::move(mesh),
                  .privileged = { .world_geometry = false, .ideal_objects = true } });
        }

        wh::subscribe_reply subscribe(std::string id, std::vector<wh::sensor_subscription> sensors)
        {
            return executor_->subscribe({ .host_id = std::move(id), .sensors = std::move(sensors) });
        }

        control::step_result step0()
        {
            std::promise<control::step_result> stepped;
            executor_->step(
                { .step_index = 0, .delta_time_ns = step_20ms },
                [&stepped](control::step_result result) { stepped.set_value(std::move(result)); });
            return stepped.get_future().get();
        }

        avis::runtime runtime_;
        avis::tests::temporary_directory meshes_;
        sensors::sensor_model_registry models_;
        std::vector<world_location> worlds_;
        std::unique_ptr<world_store> store_;
        std::unique_ptr<scene::asset_cache> cache_;
        std::unique_ptr<step_executor> executor_;
    };

    class no_gpu_fixture : public load_fixture
    {
    protected:
        no_gpu_fixture() : load_fixture{ false } {}
    };

    double ground_height_at(world_store& store, const Eigen::Vector3d& point)
    {
        auto sample = geometry::ground_rule{ store }.answer(point);
        REQUIRE(sample.has_value());
        REQUIRE_FALSE(sample->no_ground);
        return sample->height;
    }

    Eigen::Matrix3d axes_of(const protocol::pose& pose)
    {
        return pose.orientation.cast<double>().toRotationMatrix();
    }
} // namespace

TEST_CASE("A capture schedule takes the steps nearest its instants", "[world][unit]")
{
    using sensors::capture_schedule;

    // 10 Hz at 20 ms steps: four steps out of five carry nothing (02a §4.5)
    const capture_schedule ten_hz{ 10.0, 0, step_20ms };
    for (std::uint64_t k = 0; k < 50; ++k)
    {
        CHECK(ten_hz.captures(k) == (k % 5 == 0));
    }
    CHECK_FALSE(ten_hz.clamped());

    // 100 Hz at 50 Hz steps is clamped to every step (A-91)
    const capture_schedule hundred_hz{ 100.0, 0, step_20ms };
    CHECK(hundred_hz.clamped());
    CHECK(hundred_hz.rate_hz() == 50.0);
    for (std::uint64_t k = 0; k < 20; ++k)
    {
        CHECK(hundred_hz.captures(k));
    }

    // Exactly the step rate isn't clamped, and captures every step
    const capture_schedule fifty_hz{ 50.0, 0, step_20ms };
    CHECK_FALSE(fifty_hz.clamped());
    for (std::uint64_t k = 0; k < 20; ++k)
    {
        CHECK(fifty_hz.captures(k));
    }

    // Instants halfway between two steps go to the earlier one: at 10, 50, 90 ms → steps 0, 2, 4
    const capture_schedule halfway{ 25.0, 10'000'000, step_20ms };
    for (std::uint64_t k = 0; k < 12; ++k)
    {
        CHECK(halfway.captures(k) == (k % 2 == 0));
    }

    // A phase moves the captures: 10 Hz from 40 ms is steps 2, 7, 12, …; from −60 ms the same (−60 ms is before the
    // run)
    const capture_schedule shifted{ 10.0, 40'000'000, step_20ms };
    const capture_schedule negative{ 10.0, -60'000'000, step_20ms };
    for (std::uint64_t k = 0; k < 30; ++k)
    {
        CHECK(shifted.captures(k) == (k % 5 == 2));
        CHECK(negative.captures(k) == (k % 5 == 2));
    }

    // 7 Hz at 20 ms: every capture on one step, none skipped, none doubled
    const capture_schedule seven_hz{ 7.0, 0, step_20ms };
    int captures = 0;
    for (std::uint64_t k = 0; k <= 350; ++k) // 7 s
    {
        captures += seven_hz.captures(k) ? 1 : 0;
    }
    CHECK(captures == 50); // n = 0 … 49: 49 · 142.857 ms = 7.0 s − 1/7 s, and n = 50 is at 7.142 s
}

TEST_CASE("Contact meshes must be closed", "[world][unit]")
{
    const auto as_mesh = [](const test_mesh& mesh)
    {
        vehicle_mesh converted;
        for (const auto& p : mesh.positions)
        {
            converted.positions.emplace_back(p[0], p[1], p[2]);
        }
        converted.indices = mesh.indices;
        return converted;
    };

    CHECK_FALSE(open_mesh_problem(as_mesh(tetrahedron())).has_value());
    CHECK_FALSE(open_mesh_problem(as_mesh(joined({ tetrahedron(), tetrahedron(1.0f, { 3, 0, 0 }) }))).has_value());

    // Split vertices, as glTF files have them where normals differ, are merged
    test_mesh split;
    const test_mesh whole = tetrahedron();
    for (const std::uint32_t index : whole.indices)
    {
        split.indices.push_back(static_cast<std::uint32_t>(split.positions.size()));
        split.positions.push_back(whole.positions[index]);
    }
    CHECK_FALSE(open_mesh_problem(as_mesh(split)).has_value());

    test_mesh holed = tetrahedron();
    holed.indices.resize(9);
    const std::optional<std::string> hole = open_mesh_problem(as_mesh(holed));
    REQUIRE(hole.has_value());
    CHECK_THAT(*hole, ContainsSubstring("hole"));

    test_mesh flipped = tetrahedron();
    std::swap(flipped.indices[1], flipped.indices[2]);
    const std::optional<std::string> orientation = open_mesh_problem(as_mesh(flipped));
    REQUIRE(orientation.has_value());
    CHECK_THAT(*orientation, ContainsSubstring("oriented"));

    test_mesh degenerate = tetrahedron();
    degenerate.indices[1] = degenerate.indices[0];
    CHECK_THAT(open_mesh_problem(as_mesh(degenerate)).value_or(""), ContainsSubstring("repeats a vertex"));

    test_mesh doubled = joined({ tetrahedron(), tetrahedron() });
    CHECK_THAT(open_mesh_problem(as_mesh(doubled)).value_or(""), ContainsSubstring("shared by 4 triangles"));
}

TEST_CASE("Subscriptions are checked against the models and the world", "[world][unit]")
{
    const sensors::sensor_model_registry models = test_models();
    const world_asset::manifest world = synthetic_manifest();
    const std::uint64_t seed = simulation::host_seed(42, "host-a");
    const subscription_context context{ .session_id = std::string{ session },
                                        .world_id = "world-0",
                                        .host_id = "host-a",
                                        .host_seed = seed,
                                        .step_ns = step_20ms,
                                        .registry = &models,
                                        .world = &world };

    SECTION("Accepted, with effective parameters, schedules, ids, keys and seeds")
    {
        const subscription_outcome outcome = subscribe_sensors(
            { .host_id = "host-a",
              .sensors = { lidar("roof", std::nullopt, "range: 120\n"), gnss("nav", 100.0f), lidar("rear", 5.0f) } },
            context);
        REQUIRE(outcome.reply.status == wh::subscribe_status::ok);
        REQUIRE(outcome.sensors.size() == 3);
        REQUIRE(outcome.reply.sensors.size() == 3);

        const run_sensor& roof = outcome.sensors[0];
        CHECK(roof.sensor_id == 0);
        CHECK(roof.key == *network::keys::sensor(session, "world-0", "host-a", 0));
        CHECK(roof.schedule.rate_hz() == 10.0); // the model's default
        CHECK(roof.radius_m == 120.0);
        CHECK(roof.seed == simulation::sensor_seed(seed, "roof"));
        CHECK(roof.effective_parameters == "rate_hz: 10\nphase_ns: 0\nparameters:\n  range: 120\n  channels: 32\n");
        CHECK(outcome.reply.sensors[0].effective_parameters == roof.effective_parameters);
        CHECK(outcome.reply.sensors[0].diagnostics.empty());

        // 100 Hz at 50 Hz steps: clamped, with a warning (A-91)
        const run_sensor& nav = outcome.sensors[1];
        CHECK(nav.schedule.clamped());
        CHECK(nav.schedule.rate_hz() == 50.0);
        CHECK_FALSE(nav.radius_m.has_value());
        CHECK_THAT(nav.effective_parameters, ContainsSubstring("rate_hz: 50\n"));
        REQUIRE(outcome.reply.sensors[1].diagnostics.size() == 1);
        CHECK(outcome.reply.sensors[1].diagnostics[0].severity == protocol::severity::warning);
        CHECK(outcome.reply.sensors[1].diagnostics[0].path == "host-a.sensors[1].rate_hz");
        CHECK_THAT(outcome.reply.sensors[1].diagnostics[0].message, ContainsSubstring("clamped to 50 Hz"));

        CHECK(outcome.sensors[2].radius_m == 100.0); // the schema's default range
        CHECK(outcome.sensors[2].sensor_id == 2);

        // A seed depends on the name only, never on the order or the other subscriptions
        const subscription_outcome reordered =
            subscribe_sensors({ .host_id = "host-a", .sensors = { gnss("other"), lidar("roof") } }, context);
        REQUIRE(reordered.reply.status == wh::subscribe_status::ok);
        CHECK(reordered.sensors[1].seed == roof.seed);
    }

    SECTION("Refused, with every reason")
    {
        wh::sensor_subscription unknown = lidar("a");
        unknown.model = "no_such_model";
        wh::sensor_subscription wrong_kind = gnss("b");
        wrong_kind.model = "test_lidar";
        wrong_kind.kind_parameters = protocol::no_fields{};
        wh::sensor_subscription world_bound = lidar("c");
        world_bound.pose_binding = wh::pose_binding::world;
        const wh::sensor_subscription out_of_range = lidar("d", std::nullopt, "range: 1000\n");
        const wh::sensor_subscription duplicate = gnss("a");
        const wh::sensor_subscription no_rate = gnss("e", 0.0f);
        const wh::sensor_subscription camera{ .name = "f",
                                              .kind = wh::sensor_kind::camera,
                                              .model = "test_camera",
                                              .kind_parameters = wh::camera_kind_parameters{} };

        const subscription_outcome outcome = subscribe_sensors(
            { .host_id = "host-a",
              .sensors = { unknown, wrong_kind, world_bound, out_of_range, duplicate, no_rate, camera } },
            context);
        CHECK(outcome.reply.status == wh::subscribe_status::refused);
        CHECK(outcome.sensors.empty());
        CHECK(outcome.reply.sensors.empty());
        const std::string text = messages(outcome.reply.diagnostics);
        INFO(text);
        CHECK_THAT(text, ContainsSubstring("host-a.sensors[0].model: 'no_such_model' isn't a sensor model"));
        CHECK_THAT(
            text, ContainsSubstring("host-a.sensors[1].kind: 'test_lidar' is a lidar model, not a gnss_imu one"));
        CHECK_THAT(text, ContainsSubstring("host-a.sensors[2].pose_binding: 'test_lidar' doesn't serve the world"));
        CHECK_THAT(text, ContainsSubstring("host-a.sensors[3].parameters.range"));
        CHECK_THAT(text, ContainsSubstring("host-a.sensors[4].name: 'a' names another sensor"));
        CHECK_THAT(text, ContainsSubstring("host-a.sensors[5].rate_hz: must be a positive rate"));
        CHECK_THAT(text, ContainsSubstring("host-a.sensors[6].model: 'test_camera' needs the world's textures"));
    }

    SECTION("An empty subscription completes the registration")
    {
        const subscription_outcome outcome = subscribe_sensors({ .host_id = "host-a" }, context);
        CHECK(outcome.reply.status == wh::subscribe_status::ok);
        CHECK(outcome.sensors.empty());
    }
}

TEST_CASE_METHOD(load_fixture, "A load resolves the run frame, the step count and the spawns", "[world]")
{
    const control::load_reply reply = load(load_request(
        { host("host-a", 0),
          host("host-b", 1, "deck"),
          host("host-c", 2, "road_under_deck"),
          host("host-d", 3, "on_drawn") }));
    INFO(reply.message << "\n" << messages(reply.diagnostics));
    REQUIRE(reply.status == control::load_status::ok);

    // The run frame: the anchor cell of the first spawn, on the recorded drive (the synthetic world's one anchor)
    const geo::cell_id anchor = *geo::cell_id::from_xyz(16, 34297, 22503);
    CHECK(reply.run_frame.anchor_cell == anchor.value());
    const geo::geodetic origin = geo::cell_centre_geodetic(anchor);
    CHECK(reply.run_frame.origin_wgs84.x() == Catch::Approx(origin.latitude_deg).margin(1e-9));
    CHECK(reply.run_frame.origin_wgs84.y() == Catch::Approx(origin.longitude_deg).margin(1e-9));
    CHECK(reply.run_frame.epoch == synthetic_manifest().main_drive().epoch);

    // 6 s at 20 ms: steps 0 to 300
    CHECK(reply.step_count == 301);

    // The effective setup pins what the load used
    CHECK_THAT(
        reply.effective_world_setup, ContainsSubstring(std::format("{:016x}", synthetic_manifest().manifest_hash)));
    CHECK_THAT(reply.effective_world_setup, ContainsSubstring("16/34297/22503"));

    REQUIRE(reply.hosts.size() == 4);
    for (std::size_t i = 0; i < reply.hosts.size(); ++i)
    {
        CHECK(reply.hosts[i].vehicle_entity == vehicle_entity(static_cast<std::uint8_t>(i)));
        CHECK(protocol::source_of(reply.hosts[i].vehicle_entity) == protocol::entity_source::world);
        CHECK(reply.hosts[i].initial_state.simulation_time_ns == 0);
        CHECK(reply.hosts[i].initial_state.linear_velocity.isZero());
        CHECK(reply.hosts[i].initial_state.speed == 0.0);
        CHECK(std::abs(reply.hosts[i].initial_state.pose.orientation.norm() - 1.0f) < 1e-5f);
    }
    CHECK(reply.hosts[0].host_id == "host-a");

    // At 20 m along the recorded drive: on the route, on the ground, along it
    const world_asset::route drive = synthetic_drive();
    const world_asset::route_point along = world_asset::route_point_at(drive, 20.0);
    const protocol::pose& start = reply.hosts[0].initial_state.pose;
    CHECK(start.position.x() == along.position.x());
    CHECK(start.position.y() == along.position.y());
    CHECK(start.position.z() == ground_height_at(*store_, along.position));
    CHECK(std::abs(start.position.z() - along.position.z()) < 0.5);
    const Eigen::Matrix3d start_axes = axes_of(start);
    CHECK(start_axes.col(0).dot(along.tangent) > 0.999);
    CHECK(start_axes.col(2).z() > 0.999); // the road is level

    // A pose without a height takes the topmost ground: the bridge deck, above the road, facing yaw 90°
    const protocol::pose& deck = reply.hosts[1].initial_state.pose;
    const protocol::pose& road = reply.hosts[2].initial_state.pose;
    CHECK(deck.position.x() == 162.8);
    CHECK(road.position.x() == 162.8);
    CHECK(deck.position.z() > road.position.z() + 3.0);
    CHECK(axes_of(deck).col(0).y() > 0.999);
    CHECK(axes_of(road).col(0).x() > 0.999);
    CHECK(road.position.z() == ground_height_at(*store_, { 162.8, -176.8, 162.2 }));

    // A drawn route gets its heights from the ground: 5 m along it, on the road
    const protocol::pose& drawn = reply.hosts[3].initial_state.pose;
    CHECK(drawn.position.x() == Catch::Approx(177.0));
    CHECK(drawn.position.y() == Catch::Approx(-176.8));
    CHECK(std::abs(drawn.position.z() - along.position.z()) < 0.5);

    // The run: hosts in index order, waiting for their registration
    const std::optional<run_summary> run = executor_->summary();
    REQUIRE(run.has_value());
    CHECK(run->step_count == 301);
    REQUIRE(run->hosts.size() == 4);
    CHECK_FALSE(run->hosts[0].registered);
    CHECK_FALSE(executor_->hosts_ready());

    // A duration overrides the recorded window: 2 s is 101 steps
    const control::load_reply shorter = load(load_request({ host("host-a", 0) }, setup_text(), 2'000'000'000));
    REQUIRE(shorter.status == control::load_status::ok);
    CHECK(shorter.step_count == 101);

    // A run without hosts is ready at once
    REQUIRE(load(load_request({})).status == control::load_status::ok);
    CHECK(executor_->hosts_ready());
}

TEST_CASE_METHOD(load_fixture, "A load that can't run says why", "[world]")
{
    const auto failed =
        [&](control::load_request request, const control::load_status status, const std::string_view text)
    {
        const control::load_reply reply = load(std::move(request));
        INFO(reply.message << "\n" << messages(reply.diagnostics));
        CHECK(reply.status == status);
        CHECK_THAT(messages(reply.diagnostics), ContainsSubstring(std::string{ text }));
        CHECK(reply.hosts.empty());
        CHECK_FALSE(executor_->summary().has_value());
    };

    std::string pinned = setup_text();
    const std::string hash = std::format("{:016x}", synthetic_manifest().manifest_hash);
    pinned.replace(pinned.find(hash), hash.size(), "0123456789abcdef");
    failed(load_request({ host("host-a", 0) }, pinned), control::load_status::world_not_found, "not the pinned");

    std::string other = setup_text();
    other.replace(other.find("id: synthetic"), 13, "id: elsewhere");
    failed(load_request({ host("host-a", 0) }, other), control::load_status::world_not_found, "no world 'elsewhere'");

    failed(load_request({ host("host-a", 0, "nowhere") }), control::load_status::spawn_not_found, "hosts[0].spawn");

    control::load_request host_route = load_request({ host("host-a", 0) });
    host_route.hosts[0].route = "detour";
    failed(std::move(host_route), control::load_status::route_not_found, "hosts[0].route: 'detour'");

    failed(
        load_request({ host("host-a", 0) }, setup_text("  - { name: lost, on_route: detour, at: 0m }\n")),
        control::load_status::route_not_found,
        "world.spawns[4].on_route: 'detour' isn't a route of the setup");

    std::string pack_route = setup_text();
    pack_route.replace(pack_route.find("routes:\n"), 8, "routes:\n  - { name: scenic_drive }\n");
    failed(
        load_request({ host("host-a", 0) }, pack_route),
        control::load_status::route_not_found,
        "world.routes[0].name: the world has no route 'scenic_drive'");

    failed(
        load_request({ host("host-a", 0) }, setup_text("", "{ frames: { start: 0, end: 10 } }")),
        control::load_status::invalid_setup,
        "world.window.frames");
    failed(
        load_request({ host("host-a", 0) }, setup_text("", "{ start: 2s, end: 9s }")),
        control::load_status::invalid_setup,
        "must lie within the recorded time");
    failed(
        load_request(
            { host("host-a", 0, "past") }, setup_text("  - { name: past, on_route: recorded_drive, at: 500m }\n")),
        control::load_status::invalid_setup,
        "world.spawns[4].at");
    failed(
        load_request(
            { host("host-a", 0, "outside") },
            setup_text("  - { name: outside, pose: { position: [5000, 5000], yaw: 0deg } }\n")),
        control::load_status::invalid_setup,
        "there's no ground under the spawn");
    failed(
        load_request({ host("host-a", 0) }, "avis_world_setup: 1\nname: [\n"), control::load_status::invalid_setup, "");
    failed(
        load_request({ host("host-a", 0), host("host-a", 1) }),
        control::load_status::invalid_setup,
        "hosts[1].id: 'host-a' names another host too");

    control::load_request no_step = load_request({ host("host-a", 0) });
    no_step.timestep_ns = 0;
    failed(std::move(no_step), control::load_status::invalid_setup, "timestep");
}

TEST_CASE_METHOD(no_gpu_fixture, "A World without DXR 1.1 refuses every load", "[world]")
{
    const control::load_reply reply = load(load_request({ host("host-a", 0) }));
    CHECK(reply.status == control::load_status::gpu_unsupported);
    CHECK_THAT(reply.message, ContainsSubstring("ray tracing tier is 1.0"));
    CHECK_FALSE(executor_->summary().has_value());

    // Even one without hosts or sensors (A-87)
    CHECK(load(load_request({})).status == control::load_status::gpu_unsupported);
}

TEST_CASE_METHOD(load_fixture, "Hosts register their vehicles and subscribe", "[world]")
{
    REQUIRE(load(load_request({ host("host-a", 0), host("host-b", 1) })).status == control::load_status::ok);

    // Before registering, a subscription is refused; an unlisted host and another API major are refused too
    CHECK(subscribe("host-a", {}).status == wh::subscribe_status::refused);
    CHECK(register_host("host-z").status == wh::register_status::not_expected);
    CHECK(subscribe("host-z", {}).status == wh::subscribe_status::refused);
    CHECK(
        register_host("host-a", contact_mesh(), network::world_host_api.major + 1).status ==
        wh::register_status::version_mismatch);

    // An oversized contact mesh, an open one, and one that isn't glTF
    std::vector<test_mesh> many;
    for (int i = 0; i < 501; ++i)
    {
        many.push_back(tetrahedron(1.0f, { 2.0f * static_cast<float>(i), 0, 0 }));
    }
    const wh::register_vehicle_reply oversized = register_host("host-a", glb(joined(many)));
    CHECK(oversized.status == wh::register_status::invalid_mesh);
    CHECK_THAT(messages(oversized.diagnostics), ContainsSubstring("host-a.vehicle.contact_mesh: has 2004 triangles"));
    test_mesh holed = tetrahedron(4.0f);
    holed.indices.resize(9);
    const wh::register_vehicle_reply open = register_host("host-a", glb(holed));
    CHECK(open.status == wh::register_status::invalid_mesh);
    CHECK_THAT(messages(open.diagnostics), ContainsSubstring("isn't closed"));
    CHECK(register_host("host-a", { 1, 2, 3, 4 }).status == wh::register_status::invalid_mesh);
    CHECK_FALSE(executor_->summary()->hosts[0].registered);

    // A real glTF file (Khronos's Box: split vertices, a node transform), and a display model larger than the contact
    // mesh by more than 5 cm
    const std::vector<std::uint8_t> data_mesh = file_bytes(
        std::filesystem::path{ AVIS_TEST_RUNS_DIRECTORY } / ".." / "gltf" / "Box" / "glTF-Binary" / "Box.glb");
    const wh::register_vehicle_reply a = register_host("host-a", data_mesh);
    INFO(messages(a.diagnostics));
    REQUIRE(a.status == wh::register_status::ok);
    CHECK(a.vehicle_entity == vehicle_entity(0));
    wh::register_vehicle_request b_request{ .host_id = "host-b",
                                            .world_host_api_major = network::world_host_api.major,
                                            .contact_mesh = contact_mesh(),
                                            .display_model = glb(tetrahedron(4.2f)) };
    const wh::register_vehicle_reply b = executor_->register_vehicle(b_request);
    REQUIRE(b.status == wh::register_status::ok);
    REQUIRE(b.diagnostics.size() == 1);
    CHECK(b.diagnostics[0].severity == protocol::severity::warning);
    CHECK(b.diagnostics[0].path == "host-b.vehicle.display_model");
    b_request.display_model = glb(tetrahedron(4.04f));
    CHECK(executor_->register_vehicle(b_request).diagnostics.empty());

    const run_summary registered = *executor_->summary();
    CHECK(registered.hosts[0].registered);
    CHECK(registered.hosts[0].privileged.world_geometry == false);
    CHECK(registered.hosts[1].contact_triangles == 4);

    // A refused subscription fails that host's load; the other host's subscription then completes the run
    CHECK(subscribe("host-a", { lidar("roof"), lidar("roof") }).status == wh::subscribe_status::refused);
    CHECK_FALSE(executor_->summary()->hosts[0].subscribed);
    const wh::subscribe_reply a_sensors = subscribe("host-a", { lidar("roof", 100.0f, "range: 150\n"), gnss("nav") });
    REQUIRE(a_sensors.status == wh::subscribe_status::ok);
    CHECK(a_sensors.sensors[0].key == *network::keys::sensor(session, "world-0", "host-a", 0));
    CHECK_THAT(a_sensors.sensors[0].diagnostics.at(0).message, ContainsSubstring("clamped to 50 Hz"));
    CHECK_FALSE(executor_->hosts_ready());
    CHECK_FALSE(executor_->summary()->active_radius_m.has_value());

    // The last host's subscription fixes R: the largest lidar range plus 25 m, and starts the first active sets
    REQUIRE(subscribe("host-b", {}).status == wh::subscribe_status::ok);
    CHECK(executor_->hosts_ready());
    const run_summary ready = *executor_->summary();
    CHECK(ready.active_radius_m == 175.0);
    CHECK_FALSE(ready.far_radius_m.has_value());
    REQUIRE(executor_->wait_first_active_set().has_value());
    REQUIRE(store_->active() != nullptr);
    CHECK(store_->active()->radius_m == 175.0);
    CHECK_FALSE(store_->active()->tiles.empty());

    // Step 0 closes the registration (D-232)
    CHECK(step0().status == control::step_status::world_fault); // the step itself comes with task 19.9
    CHECK(executor_->summary()->registration_closed);
    CHECK(register_host("host-a").status == wh::register_status::not_expected);
    CHECK(subscribe("host-a", {}).status == wh::subscribe_status::refused);
}

TEST_CASE_METHOD(load_fixture, "Unload, then load of the same world, reuses its tiles", "[world]")
{
    REQUIRE(load(load_request({ host("host-a", 0) })).status == control::load_status::ok);
    REQUIRE(register_host("host-a").status == wh::register_status::ok);
    REQUIRE(subscribe("host-a", { lidar("roof") }).status == wh::subscribe_status::ok);
    REQUIRE(executor_->wait_first_active_set().has_value());
    const world_store_telemetry before = store_->telemetry();
    CHECK(before.resident_tiles > 0);

    executor_->unload();
    CHECK_FALSE(executor_->summary().has_value());
    CHECK_FALSE(executor_->hosts_ready());
    CHECK(store_->telemetry().resident_tiles == before.resident_tiles);

    // The same world in the same run frame: the spawns' and the active set's tiles are still resident
    REQUIRE(load(load_request({ host("host-a", 0) })).status == control::load_status::ok);
    REQUIRE(register_host("host-a").status == wh::register_status::ok);
    REQUIRE(subscribe("host-a", { lidar("roof") }).status == wh::subscribe_status::ok);
    REQUIRE(executor_->wait_first_active_set().has_value());
    const world_store_telemetry after = store_->telemetry();
    CHECK(after.loads == before.loads);
    CHECK(after.resident_tiles == before.resident_tiles);
    CHECK_FALSE(executor_->summary()->hosts[0].sensors.empty());
}
