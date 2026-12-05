#ifndef AVIS_WORKBENCH_RENDERING_VIEW_FEEDBACK_H
#define AVIS_WORKBENCH_RENDERING_VIEW_FEEDBACK_H

// The main view's camera as the last frame drew it, for what the simulation thread chooses by screen size: the world
// tiles' LODs (docs/design/12-workbench.md §12). The frame loop publishes it every frame; the simulation loop reads
// it a few times a second. A latest value under a mutex: any thread.

#include <Eigen/Dense>

#include <cstdint>
#include <mutex>
#include <optional>

namespace avis::workbench::rendering
{
    struct view_point
    {
        Eigen::Vector3f eye = Eigen::Vector3f::Zero(); // run frame
        Eigen::Vector3f forward = -Eigen::Vector3f::UnitZ(); // unit, where the view looks
        float vertical_field_of_view = 1.0471976f; // radians
        float viewport_height = 1080.0f; // pixels

        friend bool operator==(const view_point&, const view_point&) = default;
    };

    class view_feedback
    {
    public:
        void publish(const view_point& view)
        {
            const std::scoped_lock lock{ mutex_ };
            if (!latest_ || *latest_ != view)
            {
                latest_ = view;
                ++version_;
            }
        }

        // The latest view when it changed since `seen`, which it updates
        std::optional<view_point> take_if_changed(std::uint64_t& seen) const
        {
            const std::scoped_lock lock{ mutex_ };
            if (!latest_ || version_ == seen)
            {
                return std::nullopt;
            }
            seen = version_;
            return latest_;
        }

    private:
        mutable std::mutex mutex_;
        std::optional<view_point> latest_;
        std::uint64_t version_ = 0;
    };
} // namespace avis::workbench::rendering

#endif
