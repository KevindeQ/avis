#ifndef AVIS_WORLD_GEOMETRY_GROUND_RULE_H
#define AVIS_WORLD_GEOMETRY_GROUND_RULE_H

// The ground rule (D-222, 02a §6.2): a ray cast straight down (run-frame −z) from h_up above the point; the first
// **ground** face it hits answers, drivable or not; nothing within h_down below the point is no_ground. Faces that
// aren't ground (a bridge's underside, a wall, a roof) don't stop the ray.
//
// It answers from the **whole world** (A-88): the tiles under the point come from tile_source, loaded for the
// request when they aren't resident, so the answer never depends on the active set or the step. Among tiles, the
// tie-break at equal distance is the lowest tile id, then the lowest triangle index (05 §5.3).

#include "world/tile_source.h"

#include "avis/error.h"
#include "avis/network/protocol/world_host/world_services.h"

#include <Eigen/Core>

#include <span>
#include <vector>

namespace avis::world::geometry
{
    struct ground_rule_settings
    {
        double h_up_m = 2.0;
        double h_down_m = 5.0;
    };

    class ground_rule
    {
    public:
        explicit ground_rule(tile_source& tiles, ground_rule_settings settings = {}) noexcept;

        // One point: the height is the hit's run-frame z, interpolated in f64 on the face; the normal is the face's;
        // class, material and drivable are the face's. Fails with a tile's load error. Waits for a tile that isn't
        // resident: never on a parallel worker or an IO thread.
        result<network::protocol::world_host::ground_sample> answer(const Eigen::Vector3d& point_in_run) const;

        // Every point, in order; fails with the first error
        result<std::vector<network::protocol::world_host::ground_sample>>
            answer(std::span<const Eigen::Vector3d> points_in_run) const;

        [[nodiscard]] const ground_rule_settings& settings() const noexcept
        {
            return settings_;
        }

    private:
        tile_source* tiles_;
        ground_rule_settings settings_;
    };
} // namespace avis::world::geometry

#endif
