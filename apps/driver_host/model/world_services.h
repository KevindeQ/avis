#ifndef AVIS_DRIVER_HOST_MODEL_WORLD_SERVICES_H
#define AVIS_DRIVER_HOST_MODEL_WORLD_SERVICES_H

// The World's services (docs/design/05a-driver-host.md §2.1, §5.2, 02a §6.2): always available, never privileged. The
// host's implementation is zenoh_world_client (task 20.5), a test's model_testing::fake_world (20.10). Calls are
// synchronous, on the step executor, and allowed in create, reset, advance and observe. Errors are request_error.h's.

#include "driver_host/model/types.h"

#include "avis/error.h"
#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::driver_host::model
{
    // --- world_info ---

    // An entry of the world's class table (04a §5)
    struct world_class
    {
        std::uint8_t id = 0;
        std::string name;
        bool ground = false;
        bool drivable = false;
        float slope_limit = 0.0f; // rad: a steeper face of a ground class is an obstacle
    };

    // A class's default surface
    struct world_material
    {
        std::uint8_t class_id = 0;
        float friction = 0.0f;
        float rolling_resistance = 0.0f; // a hint
    };

    // A tile's absolute accuracy, in m, 1σ
    struct tile_accuracy
    {
        geo::cell_id tile;
        float horizontal = 0.0f;
        float vertical = 0.0f;
    };

    struct world_description
    {
        std::string name;
        std::string provenance;
        model::run_frame run_frame;
        std::uint8_t anchor_level = 16; // the quadtree levels (04a §3)
        std::uint8_t tile_level = 20;
        std::uint8_t coarsest_lod_level = 17;
        std::vector<geo::cell_id> extent; // the world's tiles
        std::vector<world_class> classes;
        float h_up = 2.0f; // the ground rule's ray start above a point, m (D-222)
        float h_down = 5.0f; // its reach below the point, m
        std::vector<world_material> materials;
        std::vector<tile_accuracy> accuracies;
    };

    // --- ground ---

    // The first ground face under a point, by the ground rule (02a §6.2)
    struct ground_sample
    {
        double height = 0.0; // run frame z
        Eigen::Vector3f normal = Eigen::Vector3f::UnitZ();
        std::uint8_t class_id = 0;
        std::uint8_t material = 0;
        bool drivable = false;

        bool operator==(const ground_sample& other) const noexcept
        {
            return height == other.height && normal == other.normal && class_id == other.class_id &&
                   material == other.material && drivable == other.drivable;
        }
    };

    // --- Tiles (also privileged_world.h's) ---

    // Which faces of a tile are handed out (04a §5, §6.3)
    enum class tile_filter : std::uint8_t
    {
        ground,
        drivable,
        obstacle,
        all
    };

    // A tile a model may have, and where it is. The key is the host's: a model never builds one (02a §7.1).
    struct tile_handle
    {
        geo::cell_id tile;
        geo::cell_id anchor;
        std::uint64_t hash = 0; // the stored tile's content
        Eigen::Vector3d origin = Eigen::Vector3d::Zero(); // anchor frame; the mesh's positions are relative to it
        Eigen::Vector3d bounds_min = Eigen::Vector3d::Zero(); // anchor frame
        Eigen::Vector3d bounds_max = Eigen::Vector3d::Zero();
        geo::rigid_transform anchor_to_run;
        std::string key;

        // The mesh's frame to the run frame
        geo::rigid_transform mesh_to_run() const noexcept
        {
            return anchor_to_run * geo::rigid_transform{ .translation = origin };
        }
    };

    // A tile's faces that pass a filter. Its content never changes: the same key, the same mesh, in every run.
    struct tile_mesh
    {
        std::vector<Eigen::Vector3f> positions; // anchor frame's axes (z up), relative to the tile's origin
        std::vector<std::uint32_t> indices; // three per face
        std::vector<std::uint8_t> face_class; // one per face
        std::vector<std::uint8_t> face_material;
        std::vector<std::uint8_t> face_filled; // 1 for faces that fill a hole of the capture
        std::vector<Eigen::Vector3f> normals; // per vertex, or empty
    };

    struct placed_tile
    {
        tile_handle handle;
        std::shared_ptr<const tile_mesh> mesh; // shared with the host's cache
    };

    // --- route ---

    struct timed_pose
    {
        std::int64_t time_ns = 0; // 0 at the window start, like the simulation time
        model::pose pose;
    };

    struct route
    {
        std::string name;
        std::vector<Eigen::Vector3d> points; // run frame
        std::vector<float> speed_hints; // m/s per point, or empty
        double length = 0.0; // m
        std::vector<timed_pose> poses; // the recorded ones, when asked for; or empty
    };

    class world_services
    {
    public:
        virtual ~world_services() = default;

        virtual result<world_description> world_info() = 0;

        // One answer per run-frame point, in order; nullopt where there's no ground. One request per call: ask for
        // every wheel at once (D-226).
        virtual result<std::vector<std::optional<ground_sample>>> ground(std::span<const Eigen::Vector3d> points) = 0;

        // The ground faces of every tile around a run-frame polyline, `width` metres wide in total; by tile id. A tile
        // without ground has an empty mesh.
        virtual result<std::vector<placed_tile>>
            ground_corridor(std::span<const Eigen::Vector3d> polyline, float width) = 0;

        // A route by name, or the one the scenario assigned. `timed` asks for the recorded poses too (recorded_drive).
        virtual result<model::route> route(std::optional<std::string_view> name, bool timed) = 0;
    };
} // namespace avis::driver_host::model

#endif
