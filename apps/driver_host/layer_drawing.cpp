#include "driver_host/layer_drawing.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        namespace protocol = network::protocol;
        using protocol::geometry_topology;

        constexpr double arrow_head_length = 0.2; // of the arrow's length
        constexpr double arrow_head_width = 0.08; // each side, of the arrow's length

        constexpr std::uint32_t pack(const model::color color) noexcept
        {
            return (std::uint32_t{ color.r } << 24) | (std::uint32_t{ color.g } << 16) |
                   (std::uint32_t{ color.b } << 8) | std::uint32_t{ color.a };
        }

        constexpr protocol::color unpack(const std::uint32_t color) noexcept
        {
            return { .r = static_cast<std::uint8_t>(color >> 24),
                     .g = static_cast<std::uint8_t>(color >> 16),
                     .b = static_cast<std::uint8_t>(color >> 8),
                     .a = static_cast<std::uint8_t>(color) };
        }
    } // namespace

    // Vertex colours don't make a chunk transparent, the style's alpha does: so the vertices are opaque and the alpha
    // is the batch's
    layer_drawing::batch& layer_drawing::batch_of(const geometry_topology topology, const model::draw_style& style)
    {
        return batches_[{ .topology = topology, .size = style.size, .alpha = style.color.a }];
    }

    void layer_drawing::line(const Eigen::Vector3d& from, const Eigen::Vector3d& to, const model::draw_style& style)
    {
        batch& lines = batch_of(geometry_topology::lines, style);
        const protocol::color color{ .r = style.color.r, .g = style.color.g, .b = style.color.b };
        lines.positions.push_back(from);
        lines.positions.push_back(to);
        lines.colors.push_back(color);
        lines.colors.push_back(color);
    }

    void layer_drawing::point(const Eigen::Vector3d& position, const model::draw_style& style)
    {
        batch& points = batch_of(geometry_topology::points, style);
        points.positions.push_back(position);
        points.colors.push_back({ .r = style.color.r, .g = style.color.g, .b = style.color.b });
    }

    void layer_drawing::text(const Eigen::Vector3d& position, const std::string_view text, const model::color color)
    {
        texts_[pack(color)].push_back({ .position = position, .text = std::string{ text } });
    }

    void layer_drawing::box(const model::pose& pose, const Eigen::Vector3d& extent, const model::draw_style& style)
    {
        std::array<Eigen::Vector3d, 8> corners; // bit 0: +x, bit 1: +y, bit 2: +z
        for (std::size_t corner = 0; corner < corners.size(); ++corner)
        {
            const Eigen::Vector3d sign{ (corner & 1) != 0 ? 0.5 : -0.5,
                                        (corner & 2) != 0 ? 0.5 : -0.5,
                                        (corner & 4) != 0 ? 0.5 : -0.5 };
            corners[corner] = pose.position + pose.orientation * extent.cwiseProduct(sign);
        }
        for (std::size_t corner = 0; corner < corners.size(); ++corner)
        {
            for (const std::size_t axis : { std::size_t{ 1 }, std::size_t{ 2 }, std::size_t{ 4 } })
            {
                if ((corner & axis) == 0)
                {
                    line(corners[corner], corners[corner | axis], style);
                }
            }
        }
    }

    void layer_drawing::arrow(const Eigen::Vector3d& from, const Eigen::Vector3d& to, const model::draw_style& style)
    {
        const Eigen::Vector3d along = to - from;
        const double length = along.norm();
        if (length == 0.0)
        {
            return;
        }
        line(from, to, style);
        const Eigen::Vector3d forward = along / length;
        // Level for an arrow that isn't nearly vertical
        const Eigen::Vector3d reference =
            std::abs(forward.z()) < 0.99 ? Eigen::Vector3d::UnitZ().eval() : Eigen::Vector3d::UnitX().eval();
        const Eigen::Vector3d side = reference.cross(forward).normalized();
        const Eigen::Vector3d up = forward.cross(side);
        const Eigen::Vector3d base = to - along * arrow_head_length;
        for (const Eigen::Vector3d& barb : { side, Eigen::Vector3d{ -side }, up, Eigen::Vector3d{ -up } })
        {
            line(to, base + barb * (length * arrow_head_width), style);
        }
    }

    std::vector<protocol::geometry_chunk> layer_drawing::take_chunks(const std::size_t chunk_bytes)
    {
        std::vector<protocol::geometry_chunk> chunks;
        const auto add = [&chunks](protocol::geometry_chunk chunk)
        {
            chunk.chunk = static_cast<std::uint32_t>(chunks.size());
            chunks.push_back(std::move(chunk));
        };

        // A line's two vertices stay together
        constexpr std::size_t vertex_bytes = sizeof(Eigen::Vector3f) + sizeof(protocol::color);
        const std::size_t vertices = std::max<std::size_t>(chunk_bytes / vertex_bytes / 2, 1) * 2;
        for (const auto& [key, batch] : batches_)
        {
            for (std::size_t first = 0; first < batch.positions.size(); first += vertices)
            {
                const std::size_t count = std::min(vertices, batch.positions.size() - first);
                protocol::geometry_chunk chunk{ .topology = key.topology, .origin = batch.positions[first] };
                chunk.positions.reserve(count);
                for (std::size_t vertex = first; vertex < first + count; ++vertex)
                {
                    chunk.positions.push_back((batch.positions[vertex] - chunk.origin).cast<float>());
                }
                const auto colors = batch.colors.begin() + static_cast<std::ptrdiff_t>(first);
                chunk.colors.emplace(colors, colors + static_cast<std::ptrdiff_t>(count));
                chunk.style.color.a = key.alpha;
                if (key.topology == geometry_topology::points)
                {
                    chunk.style.point_size = key.size;
                }
                else
                {
                    chunk.style.line_width = key.size;
                }
                add(std::move(chunk));
            }
        }
        for (auto& [color, labels] : texts_)
        {
            std::size_t bytes = 0;
            protocol::geometry_chunk chunk;
            const auto start = [&](const Eigen::Vector3d& origin)
            {
                chunk = { .topology = geometry_topology::points, .origin = origin };
                chunk.style.color = unpack(color);
                chunk.labels.emplace();
                bytes = 0;
            };
            start(labels.front().position);
            for (text_label& label : labels)
            {
                const std::size_t size = sizeof(Eigen::Vector3f) + sizeof(std::uint32_t) + label.text.size();
                if (!chunk.labels->empty() && bytes + size > chunk_bytes)
                {
                    add(std::move(chunk));
                    start(label.position);
                }
                chunk.labels->push_back(
                    { .position = (label.position - chunk.origin).cast<float>(), .text = std::move(label.text) });
                bytes += size;
            }
            add(std::move(chunk));
        }
        batches_.clear();
        texts_.clear();
        return chunks;
    }
} // namespace avis::driver_host
