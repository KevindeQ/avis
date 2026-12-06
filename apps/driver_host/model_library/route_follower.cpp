#include "driver_host/model_library/route_follower.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace avis::driver_host::model_library
{
    namespace
    {
        constexpr double least_distance_m = 1e-6; // between two points, horizontally
    } // namespace

    result<route_follower> route_follower::create(const std::span<const Eigen::Vector3d> points)
    {
        route_follower follower;
        for (const Eigen::Vector3d& point : points)
        {
            if (!point.allFinite())
            {
                return std::unexpected{ make_error(
                    generic_error_kind::invalid_configuration, "a point of the route isn't finite") };
            }
            if (follower.points_.empty())
            {
                follower.arc_lengths_.push_back(0.0);
            }
            else
            {
                const Eigen::Vector3d step = point - follower.points_.back();
                if (step.head<2>().norm() < least_distance_m)
                {
                    continue;
                }
                follower.arc_lengths_.push_back(follower.arc_lengths_.back() + step.norm());
            }
            follower.points_.push_back(point);
        }
        if (follower.points_.size() < 2)
        {
            return std::unexpected{ make_error(
                generic_error_kind::invalid_configuration, "a route needs two points that are apart") };
        }
        return follower;
    }

    route_projection route_follower::project(const model::pose& vehicle, const projection_window& window)
    {
        std::size_t first = 0;
        std::size_t end = points_.size() - 1;
        if (last_)
        {
            first = segment_at(*last_ - search_back);
            end = segment_at(*last_ + search_ahead) + 1;
        }
        // Within the window: the segments from the one at its start to the last that starts before its end
        const std::size_t window_first = segment_at(window.from);
        const auto window_end = static_cast<std::size_t>(
            std::max<std::ptrdiff_t>(std::ranges::lower_bound(arc_lengths_, window.to) - arc_lengths_.begin(), 1));
        first = std::max(first, window_first);
        end = std::min(end, window_end);
        if (first >= end)
        {
            first = window_first; // the last projection was elsewhere
            end = std::max(window_end, first + 1);
        }
        const Eigen::Vector2d position = vehicle.position.head<2>();
        const Eigen::Vector2d forward =
            (window.backwards ? -1.0 : 1.0) * (vehicle.orientation * Eigen::Vector3d::UnitX()).head<2>();

        route_projection best;
        bool best_aligned = false;
        double best_squared = std::numeric_limits<double>::infinity();
        for (std::size_t segment = first; segment < end; ++segment)
        {
            const Eigen::Vector2d start = points_[segment].head<2>();
            const Eigen::Vector2d along = points_[segment + 1].head<2>() - start;
            const bool aligned = along.dot(forward) > 0.0;
            if (best_aligned && !aligned)
            {
                continue;
            }
            const double t = std::clamp((position - start).dot(along) / along.squaredNorm(), 0.0, 1.0);
            const double squared = (position - start - t * along).squaredNorm();
            if (aligned == best_aligned && !(squared < best_squared))
            {
                continue;
            }
            const Eigen::Vector2d offset = position - start;
            best = { .segment = segment,
                     .arc_length = arc_lengths_[segment] + t * (arc_lengths_[segment + 1] - arc_lengths_[segment]),
                     .point = points_[segment] + t * (points_[segment + 1] - points_[segment]),
                     .heading = std::atan2(along.y(), along.x()),
                     .lateral = (along.x() * offset.y() - along.y() * offset.x()) / along.norm(),
                     .distance = std::sqrt(squared) };
            best_aligned = aligned;
            best_squared = squared;
        }
        last_ = best.arc_length;
        return best;
    }

    std::vector<double> route_follower::cusps(const double least_turn) const
    {
        std::vector<double> found;
        for (std::size_t i = 1; i + 1 < points_.size(); ++i)
        {
            const Eigen::Vector2d before = (points_[i] - points_[i - 1]).head<2>();
            const Eigen::Vector2d after = (points_[i + 1] - points_[i]).head<2>();
            const double turn =
                std::abs(std::atan2(before.x() * after.y() - before.y() * after.x(), before.dot(after)));
            if (turn > least_turn)
            {
                found.push_back(arc_lengths_[i]);
            }
        }
        return found;
    }

    std::size_t route_follower::segment_at(const double arc_length) const noexcept
    {
        const auto after = std::ranges::upper_bound(arc_lengths_, arc_length);
        const auto point = static_cast<std::size_t>(std::max<std::ptrdiff_t>(after - arc_lengths_.begin(), 1) - 1);
        return std::min(point, points_.size() - 2);
    }

    Eigen::Vector3d route_follower::point_at(const double arc_length) const noexcept
    {
        const std::size_t segment = segment_at(arc_length);
        const double t = (arc_length - arc_lengths_[segment]) / (arc_lengths_[segment + 1] - arc_lengths_[segment]);
        return points_[segment] + t * (points_[segment + 1] - points_[segment]);
    }
} // namespace avis::driver_host::model_library
