#include "world/synthetic_world.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstring>
#include <format>
#include <utility>

namespace avis::tests
{
    namespace
    {
        namespace control = network::protocol::world;
    } // namespace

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

    // A tetrahedron with outward faces, its corner at origin and its edges `size` long
    test_mesh tetrahedron(const float size, const std::array<float, 3> origin)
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

    // A vehicle-sized closed contact mesh: a 4 m tetrahedron
    std::vector<std::uint8_t> contact_mesh()
    {
        return glb(tetrahedron(4.0f));
    }

    test_mesh car_box()
    {
        // The box in the vehicle frame (x forward, y left, z up), carried into glTF's axes as (x, z, −y): a proper
        // rotation, so the outward winding stays outward
        test_mesh mesh;
        for (int corner = 0; corner < 8; ++corner)
        {
            const float x = (corner & 1) != 0 ? 3.2f : -0.8f;
            const float y = (corner & 2) != 0 ? 1.0f : -1.0f;
            const float z = (corner & 4) != 0 ? 1.45f : 0.05f;
            mesh.positions.push_back({ x, z, -y });
        }
        mesh.indices = { 0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5, 0, 1, 5, 0, 5, 4,
                         2, 6, 7, 2, 7, 3, 0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6 };
        return mesh;
    }

    std::vector<std::uint8_t> car_contact_mesh()
    {
        return glb(car_box());
    }

    // ---- World setups on the synthetic world

    std::string synthetic_setup_text(const std::string_view extra_spawns, const std::string_view window)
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

    control::load_request synthetic_load_request(
        std::vector<control::load_host> hosts, std::string setup, std::optional<std::int64_t> duration_ns)
    {
        return { .scenario_name = "test",
                 .world_setup = std::move(setup),
                 .timestep_ns = synthetic_step_ns,
                 .random_seed = 42,
                 .duration_ns = duration_ns,
                 .hosts = std::move(hosts) };
    }

    control::load_host synthetic_host(std::string id, const std::uint8_t index, std::string spawn)
    {
        return {
            .host_id = std::move(id), .host_index = index, .spawn = std::move(spawn), .visibility_group = "shared"
        };
    }
} // namespace avis::tests
