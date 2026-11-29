#ifndef AVIS_TESTS_WORLD_SYNTHETIC_WORLD_H
#define AVIS_TESTS_WORLD_SYNTHETIC_WORLD_H

// The World's tests on task 18.9's synthetic test world (docs/tasks/19-world.md): its pack, its recorded drive, world
// setups on it, load requests, and contact meshes as .glb files written here, so each mesh is exactly what a test
// needs.

#include "avis/network/protocol/world/control.h"
#include "avis/world_asset/routes.h"
#include "avis/world_asset/world_asset_pack.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::tests
{
    inline constexpr std::int64_t synthetic_step_ns = 20'000'000; // Δt of synthetic_load_request

    std::filesystem::path synthetic_directory();
    world_asset::manifest synthetic_manifest();
    // The pack's recorded_drive, in its anchor's frame
    world_asset::route synthetic_drive();

    struct test_mesh
    {
        std::vector<std::array<float, 3>> positions; // glTF axes (y up)
        std::vector<std::uint32_t> indices;
    };

    // A tetrahedron with outward faces, its corner at origin and its edges `size` long
    test_mesh tetrahedron(float size = 1.0f, std::array<float, 3> origin = { 0, 0, 0 });
    test_mesh joined(const std::vector<test_mesh>& meshes);
    // A .glb with one node, one mesh and one indexed primitive
    std::vector<std::uint8_t> glb(const test_mesh& mesh);
    // A vehicle-sized closed contact mesh: a 4 m tetrahedron
    std::vector<std::uint8_t> contact_mesh();
    // A car-sized closed box in the vehicle frame: x from −0.8 to 3.2 m, y from −1 to 1 m, z from 0.05 to 1.45 m
    test_mesh car_box();
    std::vector<std::uint8_t> car_contact_mesh();

    // A world setup on the synthetic world: the recorded drive and a drawn route, and the spawns start (20 m along
    // the drive), deck, road_under_deck and on_drawn, plus `extra_spawns`
    std::string
        synthetic_setup_text(std::string_view extra_spawns = "", std::string_view window = "{ start: 0s, end: 6s }");

    // A load of `setup` at Δt = 20 ms with the seed 42
    network::protocol::world::load_request synthetic_load_request(
        std::vector<network::protocol::world::load_host> hosts,
        std::string setup = synthetic_setup_text(),
        std::optional<std::int64_t> duration_ns = std::nullopt);

    network::protocol::world::load_host synthetic_host(std::string id, std::uint8_t index, std::string spawn = "start");
} // namespace avis::tests

#endif
