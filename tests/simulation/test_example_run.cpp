// The example run under data/runs/ and the example vehicle under data/vehicles/ (docs/tasks/15-scenario.md §15.11).
//
// The contact mesh is built here with mesh_builder and written as a glTF binary; the run files are in canonical form,
// pinned to the files as checked in. After editing a run file or the mesh, regenerate both with
//   avis_tests "[.generate_example_run]"
// which writes the mesh, then each run file in canonical form with its pins updated.

#include "helpers/runtime_fixture.h"

#include "avis/runtime.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/assets/gltf.h"
#include "avis/scene/assets/mesh_builder.h"
#include "avis/simulation/run_file_hash.h"
#include "avis/simulation/run_files_validation.h"
#include "avis/simulation/run_files_yaml.h"
#include "avis/threading/parallel_helpers.h"

#include <Eigen/Dense>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::simulation;

namespace
{
    const std::filesystem::path data_directory{ AVIS_TEST_DATA_DIRECTORY };
    const std::filesystem::path scenario_path = data_directory / "runs" / "kitti360_0000_lane_follower.avis.yaml";
    const std::filesystem::path contact_mesh_path = data_directory / "vehicles" / "compact_car_contact.glb";

    // The compact car's side profile in the vehicle frame (05 §7.1: rear-axle origin, x forward, z up), as (x, z),
    // counter-clockwise seen from -y. A 4.2 m car with a 2.6 m wheelbase, 0.15 m ground clearance and a 1.48 m roof.
    // The profile is star-shaped around profile_centre, so each side is a fan around it.
    constexpr std::array<std::array<float, 2>, 8> profile{ {
        { -0.70f, 0.15f }, // rear, bottom
        { 3.50f, 0.15f }, // front, bottom
        { 3.50f, 0.65f }, // front bumper
        { 2.30f, 0.95f }, // windscreen base
        { 1.40f, 1.48f }, // roof, front
        { -0.20f, 1.48f }, // roof, rear
        { -0.60f, 1.05f }, // rear window base
        { -0.70f, 0.95f }, // rear, top
    } };
    constexpr std::array<float, 2> profile_centre{ 1.20f, 0.70f };
    constexpr float half_width = 0.88f;

    // The profile extruded across the car's width: 18 vertices, 32 triangles, closed, wound counter-clockwise seen
    // from outside
    scene::mesh_data build_contact_mesh()
    {
        const auto count = static_cast<std::uint32_t>(profile.size());
        scene::mesh_builder builder{ scene::mesh_topology::triangles };
        // Left side (y = +half_width): the profile, then its centre; the right side the same at -half_width
        for (const float y : { half_width, -half_width })
        {
            for (const std::array<float, 2>& point : profile)
            {
                builder.add_vertex(Eigen::Vector3f{ point[0], y, point[1] });
            }
            builder.add_vertex(Eigen::Vector3f{ profile_centre[0], y, profile_centre[1] });
        }
        const std::uint32_t left_centre = count;
        const std::uint32_t right_first = count + 1;
        const std::uint32_t right_centre = right_first + count;
        const auto triangle = [&builder](const std::uint32_t a, const std::uint32_t b, const std::uint32_t c)
        { builder.add_index(a).add_index(b).add_index(c); };
        for (std::uint32_t point = 0; point < count; ++point)
        {
            const std::uint32_t next = (point + 1) % count;
            triangle(left_centre, next, point); // facing +y
            triangle(right_centre, right_first + point, right_first + next); // facing -y
            triangle(right_first + point, next, right_first + next); // the side between the two edges
            triangle(right_first + point, point, next);
        }
        result<scene::mesh_data> built = std::move(builder).build();
        REQUIRE(built.has_value());
        return std::move(*built);
    }

    template<typename T>
    void append(std::vector<std::byte>& bytes, const T& value)
    {
        const auto* first = reinterpret_cast<const std::byte*>(&value);
        bytes.insert(bytes.end(), first, first + sizeof(T));
    }

    // A glTF binary with one mesh of positions and u16 indices, in glTF axes: glTF (x, y, z) = Avis (x, z, -y)
    std::vector<std::byte> encode_glb(const scene::mesh_data& mesh, const std::string_view name)
    {
        std::vector<std::byte> binary;
        Eigen::Vector3f minimum = Eigen::Vector3f::Constant(std::numeric_limits<float>::max());
        Eigen::Vector3f maximum = Eigen::Vector3f::Constant(std::numeric_limits<float>::lowest());
        for (const Eigen::Vector3f& position : mesh.positions)
        {
            const Eigen::Vector3f gltf{ position.x(), position.z(), -position.y() };
            minimum = minimum.cwiseMin(gltf);
            maximum = maximum.cwiseMax(gltf);
            for (int axis = 0; axis < 3; ++axis)
            {
                append(binary, gltf[axis]);
            }
        }
        const std::size_t positions_length = binary.size();
        for (const std::uint32_t index : mesh.indices)
        {
            append(binary, static_cast<std::uint16_t>(index));
        }
        const std::size_t indices_length = binary.size() - positions_length;
        while (binary.size() % 4 != 0)
        {
            binary.push_back(std::byte{ 0 });
        }

        std::string json = std::format(
            R"({{"asset":{{"version":"2.0","generator":"avis tests/simulation/test_example_run.cpp"}},)"
            R"("scene":0,"scenes":[{{"nodes":[0]}}],"nodes":[{{"name":"{0}","mesh":0}}],)"
            R"("meshes":[{{"name":"{0}","primitives":[{{"attributes":{{"POSITION":0}},"indices":1,"mode":4}}]}}],)"
            R"("buffers":[{{"byteLength":{1}}}],)"
            R"("bufferViews":[{{"buffer":0,"byteOffset":0,"byteLength":{2},"target":34962}},)"
            R"({{"buffer":0,"byteOffset":{2},"byteLength":{3},"target":34963}}],)"
            R"("accessors":[{{"bufferView":0,"componentType":5126,"count":{4},"type":"VEC3",)"
            R"("min":[{5},{6},{7}],"max":[{8},{9},{10}]}},)"
            R"({{"bufferView":1,"componentType":5123,"count":{11},"type":"SCALAR"}}]}})",
            name,
            binary.size(),
            positions_length,
            indices_length,
            mesh.positions.size(),
            minimum.x(),
            minimum.y(),
            minimum.z(),
            maximum.x(),
            maximum.y(),
            maximum.z(),
            mesh.indices.size());
        while (json.size() % 4 != 0)
        {
            json.push_back(' ');
        }

        std::vector<std::byte> glb;
        append(glb, std::uint32_t{ 0x46546C67 }); // "glTF"
        append(glb, std::uint32_t{ 2 });
        append(glb, static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + binary.size()));
        append(glb, static_cast<std::uint32_t>(json.size()));
        append(glb, std::uint32_t{ 0x4E4F534A }); // "JSON"
        const auto* characters = reinterpret_cast<const std::byte*>(json.data());
        glb.insert(glb.end(), characters, characters + json.size());
        append(glb, static_cast<std::uint32_t>(binary.size()));
        append(glb, std::uint32_t{ 0x004E4942 }); // "BIN\0"
        glb.insert(glb.end(), binary.begin(), binary.end());
        return glb;
    }

    std::vector<std::byte> read_bytes(const std::filesystem::path& path)
    {
        std::ifstream stream{ path, std::ios::binary };
        const std::vector<char> characters{ std::istreambuf_iterator<char>{ stream }, {} };
        std::vector<std::byte> bytes(characters.size());
        std::memcpy(bytes.data(), characters.data(), characters.size());
        return bytes;
    }

    void write_bytes(const std::filesystem::path& path, const std::span<const std::byte> bytes)
    {
        std::ofstream stream{ path, std::ios::binary | std::ios::trunc };
        stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        REQUIRE(stream.good());
    }

    void write_text(const std::filesystem::path& path, const std::string_view text)
    {
        write_bytes(path, std::as_bytes(std::span{ text.data(), text.size() }));
    }

    std::string describe(const std::vector<diagnostic>& diagnostics)
    {
        std::string text;
        for (const diagnostic& entry : diagnostics)
        {
            text += std::format("{}: {}\n", to_string(entry.severity), format_diagnostic(entry));
        }
        return text;
    }

    class example_fixture : public avis::tests::runtime_fixture
    {
    protected:
        run_files load()
        {
            result<run_files> loaded = threading::sync_wait_result(load_run(scenario_path));
            REQUIRE(loaded.has_value());
            return std::move(*loaded);
        }
    };
} // namespace

TEST_CASE("example vehicle: the contact mesh is closed, in the vehicle frame and within budget", "[simulation][unit]")
{
    const scene::mesh_data mesh = build_contact_mesh();
    REQUIRE(mesh.primitives.size() == 1);
    REQUIRE(mesh.indices.size() % 3 == 0);
    const std::size_t triangles = mesh.indices.size() / 3;
    CHECK(triangles == 32);
    CHECK(triangles < 2000); // contact_mesh_budget (05 §7.1)

    // Closed and consistently wound: every directed edge once, and its reverse once
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> edges;
    double volume = 0.0;
    for (std::size_t triangle = 0; triangle < triangles; ++triangle)
    {
        const std::array<std::uint32_t, 3> corners{ mesh.indices[triangle * 3],
                                                    mesh.indices[triangle * 3 + 1],
                                                    mesh.indices[triangle * 3 + 2] };
        for (std::size_t corner = 0; corner < 3; ++corner)
        {
            ++edges[{ corners[corner], corners[(corner + 1) % 3] }];
        }
        const Eigen::Vector3d a = mesh.positions[corners[0]].cast<double>();
        const Eigen::Vector3d b = mesh.positions[corners[1]].cast<double>();
        const Eigen::Vector3d c = mesh.positions[corners[2]].cast<double>();
        volume += a.dot(b.cross(c)) / 6.0;
    }
    for (const auto& [edge, uses] : edges)
    {
        INFO(edge.first << " -> " << edge.second);
        CHECK(uses == 1);
        CHECK(edges.contains({ edge.second, edge.first }));
    }
    // Outward winding gives a positive volume: the profile's area times the width
    double area = 0.0;
    for (std::size_t point = 0; point < profile.size(); ++point)
    {
        const std::array<float, 2>& a = profile[point];
        const std::array<float, 2>& b = profile[(point + 1) % profile.size()];
        area += (static_cast<double>(a[0]) * b[1] - static_cast<double>(b[0]) * a[1]) / 2.0;
    }
    CHECK(area > 0.0);
    CHECK(std::abs(volume - area * 2.0 * half_width) < 1e-4);

    // Rear-axle origin, x forward, z up: from the rear overhang to the front, symmetric across, above the ground
    Eigen::Vector3f minimum = Eigen::Vector3f::Constant(1e9f);
    Eigen::Vector3f maximum = Eigen::Vector3f::Constant(-1e9f);
    for (const Eigen::Vector3f& position : mesh.positions)
    {
        minimum = minimum.cwiseMin(position);
        maximum = maximum.cwiseMax(position);
    }
    CHECK(minimum.isApprox(Eigen::Vector3f{ -0.70f, -half_width, 0.15f }));
    CHECK(maximum.isApprox(Eigen::Vector3f{ 3.50f, half_width, 1.48f }));
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture,
    "example vehicle: the checked-in contact mesh is the one built here and imports as glTF",
    "[simulation]")
{
    const scene::mesh_data mesh = build_contact_mesh();
    CHECK(read_bytes(contact_mesh_path) == encode_glb(mesh, "compact_car_contact"));

    scene::asset_cache cache{ avis::runtime::io_context() };
    result<scene::gltf_asset_set> loaded = threading::sync_wait_result(cache.load_gltf(contact_mesh_path));
    REQUIRE(loaded.has_value());
    REQUIRE(loaded->meshes.size() == 1);
    {
        const scene::versioned_mesh imported = cache.current(loaded->meshes[0]);
        REQUIRE(imported.data != nullptr);
        CHECK(imported.data->topology == scene::mesh_topology::triangles);
        // Without normals in the file, the import computes flat ones and gives each triangle its own vertices
        const std::size_t corners =
            imported.data->indices.empty() ? imported.data->positions.size() : imported.data->indices.size();
        CHECK(corners == mesh.indices.size());
        // Back in Avis axes
        CHECK(imported.data->bounds.minimum.isApprox(Eigen::Vector3f{ -0.70f, -half_width, 0.15f }));
        CHECK(imported.data->bounds.maximum.isApprox(Eigen::Vector3f{ 3.50f, half_width, 1.48f }));
    }
    cache.release_all(*loaded);
}

TEST_CASE_METHOD(
    example_fixture,
    "example run: loads without problems, validates locally and is pinned to its files",
    "[simulation]")
{
    const run_files run = load();
    INFO(describe(run.diagnostics));
    CHECK(run.diagnostics.empty());
    REQUIRE(run.scenario_file.parsed.ok());
    REQUIRE(run.world_file.has_value());
    REQUIRE(run.world_file->parsed.ok());
    REQUIRE(run.hosts.size() == 1);
    REQUIRE(run.hosts[0].setup.parsed.ok());

    const std::vector<diagnostic> local = validate_local(run);
    INFO(describe(local));
    CHECK(local.empty());

    // 04 §2.2–§2.4's example
    const scenario& scenario = *run.scenario_file.parsed.value;
    CHECK(scenario.hosts[0].id == "host-a");
    CHECK(run.world_file->parsed.value->world.id == "kitti360_2013_05_28_drive_0000");
    CHECK(run.hosts[0].setup.parsed.value->model.name == "example_lane_follower");
    CHECK(run.hosts[0].contact_mesh.path == contact_mesh_path.lexically_normal());
    CHECK_FALSE(run.hosts[0].display_model.has_value()); // none yet (task 20.8)

    // Every file is pinned and matches, and the world is pinned to the first world's pack (task 18.10)
    const std::vector<pin_status> pins = check_pins(run);
    CHECK(pins.size() == 3);
    for (const pin_status& pin : pins)
    {
        INFO(pin.path);
        CHECK(pin.state == pin_state::matches);
    }
    CHECK(run.world_file->parsed.value->world.manifest_hash == std::optional<std::uint64_t>{0x91663df48c967a28ull});

    // Canonical form: each file is what saving it would write
    CHECK(run.scenario_file.text == format_scenario(scenario));
    CHECK(run.world_file->text == format_world_setup(*run.world_file->parsed.value));
    CHECK(run.hosts[0].setup.text == format_host_setup(*run.hosts[0].setup.parsed.value));
}

// Regenerates the example vehicle and run in the source tree (hidden; see the top of this file)
TEST_CASE_METHOD(example_fixture, "example run: write the example vehicle and run", "[.generate_example_run]")
{
    write_bytes(contact_mesh_path, encode_glb(build_contact_mesh(), "compact_car_contact"));

    const run_files run = load();
    INFO(describe(run.diagnostics));
    REQUIRE(run.scenario_file.parsed.ok());
    REQUIRE(run.world_file.has_value());
    REQUIRE(run.world_file->parsed.ok());

    // The setups first, pinned to their meshes; then the scenario, pinned to the setups as written
    scenario scenario = *run.scenario_file.parsed.value;
    const std::string world_text = format_world_setup(*run.world_file->parsed.value);
    write_text(run.world_file->path, world_text);
    scenario.world.hash = content_hash(world_text);
    for (std::size_t index = 0; index < run.hosts.size(); ++index)
    {
        const loaded_host& host = run.hosts[index];
        REQUIRE(host.setup.parsed.ok());
        REQUIRE(host.contact_mesh.read);
        host_setup setup = *host.setup.parsed.value;
        setup.vehicle.contact_mesh.hash = content_hash(read_bytes(host.contact_mesh.path));
        if (setup.vehicle.display_model.has_value())
        {
            REQUIRE(host.display_model.has_value());
            setup.vehicle.display_model->hash = content_hash(read_bytes(host.display_model->path));
        }
        const std::string host_text = format_host_setup(setup);
        write_text(host.setup.path, host_text);
        scenario.hosts[index].setup.hash = content_hash(host_text);
    }
    write_text(run.scenario_file.path, format_scenario(scenario));
}
