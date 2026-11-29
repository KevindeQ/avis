#ifndef AVIS_WORLD_SENSORS_SENSOR_CAPTURER_H
#define AVIS_WORLD_SENSORS_SENSOR_CAPTURER_H

// One-shot captures (docs/design/02a-world-host-protocol.md §9, 05 §8.5): the step executor's capture_stage. A capture
// is checked like a subscription with the world binding, its model created for it alone, and its sample produced at the
// capture's pose against the committed state. The sample sees every visibility group and the tiles within the model's
// range of the pose, loaded when they aren't resident, so a capture far from every vehicle works too.
//
// With recorded_frame, the recorded frame of the kind at the state's time comes from the model that serves recordings,
// and numbers are logged that compare it with the mesh (mesh_check). What isn't recorded is a warning, not a failure.
//
// Thread: the step executor's.

#include "world/sensors/sensor_model.h"
#include "world/sensors/sensor_model_registry.h"
#include "world/step_bvh.h"
#include "world/step_wiring.h"
#include "world/tile_source.h"

#include "avis/geo/cell_id.h"
#include "avis/network/protocol/world_host/capture.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace avis::world::sensors
{
    // How a recorded sweep fits the mesh and what's on it: a ray through every n-th return, from where it was measured
    struct mesh_check
    {
        struct tile
        {
            geo::cell_id tile;
            std::size_t rays = 0; // that hit it
            double mean_distance_m = 0.0; // between the return and the mesh, along the ray
        };

        std::size_t rays = 0;
        std::size_t missing = 0; // that hit nothing: holes
        double mean_distance_m = 0.0; // of those that hit something
        std::vector<tile> worst; // the tiles with the largest mean, at most three

        double missing_rate() const noexcept
        {
            return rays == 0 ? 0.0 : static_cast<double>(missing) / static_cast<double>(rays);
        }
    };

    inline constexpr std::size_t mesh_check_rays = 4096;
    inline constexpr double mesh_check_reach_m = 2.0; // past a return, before a ray counts as missing

    mesh_check check_against_mesh(
        const network::protocol::world_host::lidar_points& points,
        const geo::rigid_transform& sensor_pose,
        const geometry::two_level_bvh& bvh);

    class sensor_capturer final : public capture_stage
    {
    public:
        // `run`'s run and registrations outlive the capturer; `gpu` is the sensor stage's, null without GPU models
        sensor_capturer(
            const sensor_model_registry& registry,
            tile_source& tiles,
            const wired_run& run,
            std::shared_ptr<sensor_gpu> gpu);

        capture_outcome capture(
            const network::protocol::world_host::capture_request& request, const composed_state& committed) override;

    private:
        result<std::shared_ptr<const active_set>> tiles_around(const geo::rigid_transform& pose, double radius_m);
        void add_recorded(
            const network::protocol::world_host::capture_request& request,
            const geo::rigid_transform& pose,
            const composed_state& state,
            capture_outcome& outcome);

        const sensor_model_registry& registry_;
        tile_source& tiles_;
        const loaded_run& run_;
        std::string session_id_;
        std::string world_id_;
        step_shapes shapes_;
        std::shared_ptr<sensor_gpu> gpu_;
    };
} // namespace avis::world::sensors

#endif
