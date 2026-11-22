#include "avis/network/protocol/world_host/sensor_payloads.h"

#include "avis/network/error.h"
#include "avis/network/qoi.h"

#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <string>
#include <utility>

namespace avis::network::protocol::world_host
{
    namespace
    {
        std::unexpected<avis::error> invalid(std::string message)
        {
            return std::unexpected{ make_error(protocol_error_kind::invalid_value, std::move(message)) };
        }

        template<typename T>
        std::span<const std::byte> bytes_of(const std::vector<T>& elements) noexcept
        {
            return std::as_bytes(std::span{ elements });
        }
    } // namespace

    result<decoded_image> decode_pixels(const camera_image& image)
    {
        decoded_image decoded{ .width = image.width, .height = image.height, .format = image.format };
        const std::size_t pixel_bytes = bytes_per_pixel(image.format);
        const std::size_t row_bytes = std::size_t{ image.width } * pixel_bytes;

        switch (image.encoding)
        {
        case image_encoding::raw:
            {
                if (image.row_stride < row_bytes)
                {
                    return invalid(
                        std::format(
                            "a raw image's row stride of {} bytes is below its rows of {}",
                            image.row_stride,
                            row_bytes));
                }
                if (image.data.size() != std::size_t{ image.row_stride } * image.height)
                {
                    return invalid(
                        std::format(
                            "a raw image has {} bytes, not row_stride × height = {}",
                            image.data.size(),
                            std::size_t{ image.row_stride } * image.height));
                }
                decoded.pixels.resize(row_bytes * image.height);
                if (image.row_stride == row_bytes)
                {
                    if (!decoded.pixels.empty())
                    {
                        std::memcpy(decoded.pixels.data(), image.data.data(), decoded.pixels.size());
                    }
                }
                else
                {
                    for (std::uint32_t y = 0; y < image.height; ++y)
                    {
                        std::memcpy(
                            decoded.pixels.data() + row_bytes * y,
                            image.data.data() + std::size_t{ image.row_stride } * y,
                            row_bytes);
                    }
                }
                return decoded;
            }
        case image_encoding::qoi:
            {
                if (image.format != pixel_format::rgb8 && image.format != pixel_format::rgba8)
                {
                    return invalid("qoi carries rgb8 and rgba8 images only");
                }
                auto qoi = qoi_decode(image.data);
                if (!qoi)
                {
                    return std::unexpected{ std::move(qoi.error()) };
                }
                if (qoi->width != image.width || qoi->height != image.height || qoi->channels != pixel_bytes)
                {
                    return invalid(
                        std::format(
                            "a qoi image of {} × {} × {} in a camera_image of {} × {} × {}",
                            qoi->width,
                            qoi->height,
                            unsigned{ qoi->channels },
                            image.width,
                            image.height,
                            pixel_bytes));
                }
                decoded.pixels = std::move(qoi->pixels);
                return decoded;
            }
        case image_encoding::png:
        case image_encoding::jpeg:
            break;
        }
        return invalid(
            "png and jpeg images are decoded by their consumer (the scene's WIC decoder), not decode_pixels");
    }

    result<std::vector<quantized_position>>
        quantize_positions(const std::span<const Eigen::Vector3f> positions, const float scale)
    {
        if (!(scale > 0.0f) || !std::isfinite(scale))
        {
            return invalid(std::format("a lidar scale of {}", scale));
        }
        constexpr float lowest = std::numeric_limits<std::int16_t>::min();
        constexpr float highest = std::numeric_limits<std::int16_t>::max();

        std::vector<quantized_position> quantized;
        quantized.reserve(positions.size());
        for (std::size_t i = 0; i < positions.size(); ++i)
        {
            quantized_position point;
            for (int axis = 0; axis < 3; ++axis)
            {
                const float units = std::round(positions[i][axis] / scale);
                if (!(units >= lowest && units <= highest))
                {
                    return invalid(
                        std::format(
                            "lidar point {} has a coordinate of {} m, outside ±{} m at a scale of {} m",
                            i,
                            positions[i][axis],
                            highest * scale,
                            scale));
                }
                point[axis] = static_cast<std::int16_t>(units);
            }
            quantized.push_back(point);
        }
        return quantized;
    }

    result<std::vector<Eigen::Vector3f>> decode_positions(const lidar_points& points)
    {
        if (points.encoding == lidar_encoding::float32)
        {
            if (points.positions.size() != points.point_count)
            {
                return invalid(
                    std::format("{} float32 positions for {} points", points.positions.size(), points.point_count));
            }
            return points.positions;
        }

        if (points.quantized_positions.size() != points.point_count)
        {
            return invalid(
                std::format(
                    "{} quantized16 positions for {} points", points.quantized_positions.size(), points.point_count));
        }
        std::vector<Eigen::Vector3f> decoded;
        decoded.reserve(points.point_count);
        for (const quantized_position& point : points.quantized_positions)
        {
            decoded.push_back(point.cast<float>() * points.scale);
        }
        return decoded;
    }

    std::span<const std::byte> channel(const lidar_points& points, const lidar_channels channel)
    {
        if (!has_flag(points.channels, channel))
        {
            return {};
        }
        switch (channel)
        {
        case lidar_channels::intensity:
            return bytes_of(points.intensity);
        case lidar_channels::ring:
            return bytes_of(points.ring);
        case lidar_channels::color:
            return bytes_of(points.colors);
        case lidar_channels::time_offset:
            return bytes_of(points.time_offsets);
        case lidar_channels::label:
            return bytes_of(points.labels);
        case lidar_channels::none:
            break;
        }
        return {};
    }
} // namespace avis::network::protocol::world_host
