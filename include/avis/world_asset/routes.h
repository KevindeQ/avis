#ifndef AVIS_WORLD_ASSET_ROUTES_H
#define AVIS_WORLD_ASSET_ROUTES_H

// The routes and spawns of a world asset pack, routes.yaml (docs/design/04a-mesh-world.md §7; the schema is in 04a
// appendix E): named polylines in an anchor frame, recorded_drive with its timed poses, and named start poses. The
// World serves them (05 §6.2, 02a §6.2's route service); route_point_at resolves a spawn's distance along a route.

#include "avis/error.h"
#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/world_asset/actors.h"
#include "avis/world_asset/manifest.h"

#include <Eigen/Core>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace avis::world_asset
{
    inline constexpr format_version routes_format_version{ 1, 0 };

    // The route the conversion makes from the recorded vehicle's poses (04 §4.5)
    inline constexpr std::string_view recorded_drive_route = "recorded_drive";

    struct route
    {
        std::string name; // letters, digits, '_', '-' and '.'
        geo::cell_id anchor; // the level-16 cell whose frame the points and poses are in
        std::vector<Eigen::Vector3d> points; // at least two, no two consecutive ones equal
        std::vector<double> speed_hints_mps; // empty, or one per point (≥ 0)
        std::vector<track_sample> timed; // the recorded timing (recorded_drive): empty, or ≥ 2 increasing samples

        bool has_timing() const noexcept
        {
            return !timed.empty();
        }
    };

    // A spawn at a pose (04 §2.3): the vehicle's frame → the anchor frame, on the drivable surface
    struct spawn_pose
    {
        geo::cell_id anchor;
        geo::rigid_transform pose;
    };

    // A spawn at a distance along a route, resolved by the World: the route point, oriented along the route, with the
    // height and normal from the ground rule (05 §6.2)
    struct spawn_on_route
    {
        std::string route;
        double at_m = 0.0; // 0 … the route's length
    };

    struct spawn
    {
        std::string name;
        std::variant<spawn_pose, spawn_on_route> where;
        std::optional<double> speed_mps; // the initial speed along the vehicle's x; zero when empty
    };

    struct route_set
    {
        world_asset::format_version format_version = routes_format_version;
        std::vector<route> routes; // sorted by name, each once
        std::vector<spawn> spawns; // sorted by name, each once

        // nullptr when there's none with the name
        const route* find_route(std::string_view name) const noexcept;
        const world_asset::spawn* find_spawn(std::string_view name) const noexcept;
    };

    // Parses routes.yaml. source names the file in messages. Fails with world_asset_error_kind:
    // - unsupported_format_version for another major version (read first);
    // - routes_invalid for YAML that doesn't parse, a missing or mistyped key, a value out of range or not finite, a
    //   name listed twice, a route with fewer than two points or two equal consecutive ones, speed hints that aren't
    //   one per point, timed poses that don't increase in time, a rotation that isn't a unit quaternion (within
    //   1e-6), or a spawn on a route the file doesn't have or past its end; with the line, column and key path.
    // Unknown keys are ignored (a newer minor version may add them).
    result<route_set> parse_routes(std::string_view text, std::string_view source = "routes.yaml");
    result<route_set> parse_routes(std::span<const std::byte> bytes, std::string_view source = "routes.yaml");

    // The route's length: its segments' lengths summed in order, in f64
    double route_length(const route& route);

    // A point at a distance along a route
    struct route_point
    {
        Eigen::Vector3d position = Eigen::Vector3d::Zero();
        Eigen::Vector3d tangent = Eigen::Vector3d::UnitX(); // unit: the direction of the segment the point is on
        std::size_t segment = 0; // from points[segment] to points[segment + 1]
        std::optional<double> speed_hint_mps; // linear between the segment's ends' hints, when the route has them
    };

    // The point distance_m along the route, clamped to 0 … route_length: the first point at 0 and the last at the
    // length, exactly. A point on a vertex between two segments is on the later one, and takes its tangent; the
    // last point takes the last segment's.
    route_point route_point_at(const route& route, double distance_m);

    // In the run frame: points and poses carried by anchor_to_run(anchor, frame.anchor), and the anchor the run
    // frame's. A route or spawn already in that frame is returned as it is; a spawn on a route has no frame.
    route to_run_frame(const route& route, const geo::run_frame& frame);
    spawn to_run_frame(const spawn& spawn, const geo::run_frame& frame);
} // namespace avis::world_asset

#endif
