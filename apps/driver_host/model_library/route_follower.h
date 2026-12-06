#ifndef AVIS_DRIVER_HOST_MODEL_LIBRARY_ROUTE_FOLLOWER_H
#define AVIS_DRIVER_HOST_MODEL_LIBRARY_ROUTE_FOLLOWER_H

// Follows a vehicle along a route's polyline (docs/design/05a-driver-host.md §5.4): its projection, with the arc length
// from the route's start. The search stays near the last projection and prefers segments that point the vehicle's way,
// so it doesn't jump between legs of a route that passes the same place twice, at a U-turn or a crossing.

#include "driver_host/model/types.h"

#include "avis/error.h"

#include <Eigen/Core>

#include <cstddef>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <vector>

namespace avis::driver_host::model_library
{
    struct route_projection
    {
        std::size_t segment = 0;
        double arc_length = 0.0; // m from the route's start, along the polyline in 3D
        Eigen::Vector3d point = Eigen::Vector3d::Zero(); // on the route, run frame
        double heading = 0.0; // rad, the segment's in the run frame
        double lateral = 0.0; // m, the vehicle's offset to the left of the segment's line
        double distance = 0.0; // m, horizontally, to the point
    };

    // Where project() looks: the arc lengths between `from` and `to` (a leg, between two cusps), and whether the
    // vehicle drives it backwards (it prefers the segments that point against its heading then)
    struct projection_window
    {
        double from = -std::numeric_limits<double>::infinity();
        double to = std::numeric_limits<double>::infinity();
        bool backwards = false;
    };

    class route_follower
    {
    public:
        // Around the last projection, along the route
        static constexpr double search_back = 5.0;
        static constexpr double search_ahead = 20.0;

        // Fails with generic_error_kind::invalid_configuration unless the points are finite and at least two of them
        // are apart horizontally. A point above or at its predecessor is dropped.
        static result<route_follower> create(std::span<const Eigen::Vector3d> points);

        // The vehicle's projection, measured horizontally: the nearest among the segments within 90° of its heading
        // (of its back, driving backwards), and among all where there's none. The first one searches the whole route,
        // each following one near the one before it, and all within the window. The lowest arc length wins at equal
        // distance.
        route_projection project(const model::pose& vehicle, const projection_window& window = {});

        // Where the route turns back on itself, by more than `least_turn` between a segment and the next: the arc
        // lengths of those points, in order. A recorded drive has them where the car reversed, as at a three-point
        // turn; they split the route into legs that are driven forwards and backwards in turn.
        std::vector<double> cusps(double least_turn = 2.0 * std::numbers::pi / 3.0) const;

        // Searches the whole route again, after a jump
        void reset() noexcept
        {
            last_.reset();
        }

        // The route's point at an arc length; beyond its ends, on the first or last segment's line
        Eigen::Vector3d point_at(double arc_length) const noexcept;

        // The index of the segment at an arc length, which is clamped to the route
        std::size_t segment_at(double arc_length) const noexcept;

        double length() const noexcept
        {
            return arc_lengths_.back();
        }

        // Without the dropped ones; segment i goes from points()[i] to points()[i + 1]
        std::span<const Eigen::Vector3d> points() const noexcept
        {
            return points_;
        }

        // Per point of points()
        std::span<const double> arc_lengths() const noexcept
        {
            return arc_lengths_;
        }

    private:
        route_follower() = default;

        std::vector<Eigen::Vector3d> points_; // at least two
        std::vector<double> arc_lengths_; // per point
        std::optional<double> last_; // the last projection's arc length
    };
} // namespace avis::driver_host::model_library

#endif
