#ifndef AVIS_DRIVER_HOST_LAYER_DRAWING_H
#define AVIS_DRIVER_HOST_LAYER_DRAWING_H

// One debug layer's primitives of one step, as geometry chunks (docs/design/05a-driver-host.md §6.2). Primitives are
// batched: lines by their width and alpha, points by their size and alpha, with vertex colours; texts by their colour.
// A chunk's origin is its first point, so its positions stay precise.

#include "driver_host/model/debug_draw.h"
#include "driver_host/model/types.h"

#include "avis/network/protocol/scene_stream.h"

#include <Eigen/Core>

#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace avis::driver_host
{
    class layer_drawing
    {
    public:
        bool empty() const noexcept
        {
            return batches_.empty() && texts_.empty();
        }

        void line(const Eigen::Vector3d& from, const Eigen::Vector3d& to, const model::draw_style& style);
        void point(const Eigen::Vector3d& position, const model::draw_style& style);
        void text(const Eigen::Vector3d& position, std::string_view text, model::color color);

        // The wireframe, and a shaft with a head of four barbs
        void box(const model::pose& pose, const Eigen::Vector3d& extent, const model::draw_style& style);
        void arrow(const Eigen::Vector3d& from, const Eigen::Vector3d& to, const model::draw_style& style);

        // The chunks, numbered from 0, with at most about `chunk_bytes` of vertices each; empties the drawing
        std::vector<network::protocol::geometry_chunk> take_chunks(std::size_t chunk_bytes);

    private:
        // What one chunk's vertices share
        struct batch_key
        {
            network::protocol::geometry_topology topology = network::protocol::geometry_topology::lines;
            float size = 0.0f;
            std::uint8_t alpha = 255;

            auto operator<=>(const batch_key&) const = default;
        };

        struct batch
        {
            std::vector<Eigen::Vector3d> positions; // lines: two each
            std::vector<network::protocol::color> colors;
        };

        struct text_label
        {
            Eigen::Vector3d position;
            std::string text;
        };

        batch& batch_of(network::protocol::geometry_topology topology, const model::draw_style& style);

        std::map<batch_key, batch> batches_;
        std::map<std::uint32_t, std::vector<text_label>> texts_; // by packed colour
    };
} // namespace avis::driver_host

#endif
