#ifndef AVIS_DRIVER_HOST_MODEL_DEBUG_DRAW_H
#define AVIS_DRIVER_HOST_MODEL_DEBUG_DRAW_H

// Immediate-mode drawing in named layers (docs/design/05a-driver-host.md §6.2, D-214): what's drawn is valid for one
// step, in the run frame. Drawing into a disabled layer does nothing and costs nothing on the wire. Nothing a model
// computes for its decisions may depend on a layer being on.

#include "driver_host/model/types.h"

#include <Eigen/Core>

#include <span>
#include <string_view>

namespace avis::driver_host::model
{
    struct draw_style
    {
        model::color color;
        float size = 2.0f; // lines and arrows: the width in px; points: the size in m; text: unused
    };

    class debug_draw
    {
    public:
        virtual ~debug_draw() = default;

        // Whether the layer ("planner/candidates") is on: to skip work that only drawing needs. Asking makes the layer
        // known to the Workbench, as drawing does.
        virtual bool enabled(std::string_view layer) = 0;

        virtual void line(
            std::string_view layer,
            const Eigen::Vector3d& from,
            const Eigen::Vector3d& to,
            const draw_style& style = {}) = 0;
        virtual void
            polyline(std::string_view layer, std::span<const Eigen::Vector3d> points, const draw_style& style = {}) = 0;
        virtual void points(
            std::string_view layer,
            std::span<const Eigen::Vector3d> points,
            const draw_style& style = { .size = 0.1f }) = 0;
        // `extent` is the full size
        virtual void box(
            std::string_view layer, const pose& pose, const Eigen::Vector3d& extent, const draw_style& style = {}) = 0;
        virtual void arrow(
            std::string_view layer,
            const Eigen::Vector3d& from,
            const Eigen::Vector3d& to,
            const draw_style& style = {}) = 0;
        virtual void text(
            std::string_view layer,
            const Eigen::Vector3d& position,
            std::string_view text,
            const draw_style& style = {}) = 0;
    };
} // namespace avis::driver_host::model

#endif
