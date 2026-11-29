#ifndef AVIS_WORLD_VEHICLE_REGISTRATION_H
#define AVIS_WORLD_VEHICLE_REGISTRATION_H

// A host's register_vehicle (docs/design/02a-world-host-protocol.md §3.1, 05 §4 step 6, §7.1): the contact mesh,
// imported through the asset cache in the vehicle frame (rear-axle origin, x forward, z up), checked against the
// triangle budget and for being closed, with its CPU BVH; the display model's bounds checked against it; and the
// privileged switches.
//
// Threads: any thread but a parallel worker or an IO thread (the imports wait for the asset cache).

#include "world/geometry/bvh.h"

#include "avis/error.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/scene/bounds.h"

#include <Eigen/Core>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace avis::scene
{
    class asset_cache;
} // namespace avis::scene

namespace avis::world
{
    // 05 §7.1's defaults
    inline constexpr std::size_t default_contact_mesh_budget = 2000; // triangles
    inline constexpr double display_bounds_tolerance_m = 0.05;

    // A glTF file's triangles, every node's mesh in the file's root frame (Avis axes: z up), as one list
    struct vehicle_mesh
    {
        std::vector<Eigen::Vector3f> positions;
        std::vector<std::uint32_t> indices; // three per triangle
        scene::aabb bounds;
        std::uint64_t hash = 0; // xxh3 of the file's bytes, as the host setup pins it (04 §2.1)

        std::size_t triangle_count() const noexcept
        {
            return indices.size() / 3;
        }
    };

    // Imports glTF bytes (a .glb, or a .gltf without external files) through the cache. The bytes are written once to
    // <directory>/<xxh3 of the bytes>.glb (or .gltf), so the cache's deduplication by path and hash applies to a
    // vehicle registered again. Fails with the cache's errors (gltf_invalid, gltf_unsupported) and io errors, and with
    // generic invalid_configuration for a file without triangles.
    result<vehicle_mesh> import_vehicle_mesh(
        scene::asset_cache& cache, std::span<const std::uint8_t> bytes, const std::filesystem::path& directory);

    // Why the mesh isn't closed, or nullopt when it is: after merging vertices at equal positions, every edge must
    // belong to exactly two triangles that run along it in opposite directions (a consistently oriented, watertight
    // surface), and no triangle may repeat a vertex
    std::optional<std::string> open_mesh_problem(const vehicle_mesh& mesh);

    // A registered vehicle, fixed for the run
    struct registered_vehicle
    {
        vehicle_mesh contact_mesh;
        std::shared_ptr<const geometry::mesh_bvh> contact_bvh; // obstacle faces (05 §7.2)
        std::optional<scene::aabb> display_bounds; // the display model's, when there is one
        std::uint64_t display_hash = 0; // the file it's drawn as (02 §6.2): the display model, or the contact mesh
        network::protocol::world_host::privileged_switches privileged;
    };

    struct registration_settings
    {
        std::size_t contact_mesh_budget = default_contact_mesh_budget;
        std::filesystem::path mesh_directory; // where import_vehicle_mesh writes the meshes
    };

    struct registration_outcome
    {
        network::protocol::world_host::register_vehicle_reply reply; // status and diagnostics; the caller sets the
                                                                     // vehicle entity
        std::optional<registered_vehicle> vehicle; // when ok
    };

    // The checks after the host's: the contact mesh imports, has at most contact_mesh_budget triangles and is closed
    // (invalid_mesh otherwise, with why); a display model that doesn't import is invalid_mesh too, and one whose
    // bounds differ from the contact mesh's by more than 5 cm on any side is a warning (05 §7.1). Diagnostic paths
    // start with "<host_id>.vehicle".
    registration_outcome register_vehicle_meshes(
        const network::protocol::world_host::register_vehicle_request& request,
        scene::asset_cache& cache,
        const registration_settings& settings);
} // namespace avis::world

#endif
