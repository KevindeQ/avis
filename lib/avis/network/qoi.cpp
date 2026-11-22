#include "avis/network/qoi.h"

#include "avis/network/error.h"

#include <array>
#include <cstring>
#include <format>
#include <string>
#include <utility>

namespace avis::network
{
    namespace
    {
        constexpr std::size_t header_size = 14;
        constexpr std::array<std::uint8_t, 8> end_marker{ 0, 0, 0, 0, 0, 0, 0, 1 };

        constexpr std::uint8_t op_index = 0x00; // 00xxxxxx
        constexpr std::uint8_t op_diff = 0x40; // 01xxxxxx
        constexpr std::uint8_t op_luma = 0x80; // 10xxxxxx
        constexpr std::uint8_t op_run = 0xc0; // 11xxxxxx
        constexpr std::uint8_t op_rgb = 0xfe;
        constexpr std::uint8_t op_rgba = 0xff;
        constexpr std::uint8_t tag_mask = 0xc0;
        constexpr int max_run = 62;

        struct rgba
        {
            std::uint8_t r = 0;
            std::uint8_t g = 0;
            std::uint8_t b = 0;
            std::uint8_t a = 0;

            bool operator==(const rgba&) const = default;
        };

        constexpr std::size_t index_position(const rgba pixel) noexcept
        {
            return (pixel.r * 3u + pixel.g * 5u + pixel.b * 7u + pixel.a * 11u) % 64u;
        }

        void put_u32(std::vector<std::uint8_t>& output, const std::uint32_t value)
        {
            output.push_back(static_cast<std::uint8_t>(value >> 24));
            output.push_back(static_cast<std::uint8_t>(value >> 16));
            output.push_back(static_cast<std::uint8_t>(value >> 8));
            output.push_back(static_cast<std::uint8_t>(value));
        }

        std::uint32_t get_u32(const std::uint8_t* const bytes) noexcept
        {
            return (std::uint32_t{ bytes[0] } << 24) | (std::uint32_t{ bytes[1] } << 16) |
                   (std::uint32_t{ bytes[2] } << 8) | std::uint32_t{ bytes[3] };
        }

        // The difference a − b as a signed 8-bit value, wrapping as the specification says
        constexpr int wrapped_difference(const std::uint8_t a, const std::uint8_t b) noexcept
        {
            return static_cast<std::int8_t>(static_cast<std::uint8_t>(a - b));
        }

        std::unexpected<avis::error> invalid(std::string message)
        {
            return std::unexpected{ make_error(protocol_error_kind::invalid_value, "qoi: " + std::move(message)) };
        }

        std::unexpected<avis::error> truncated()
        {
            return std::unexpected{ make_error(
                protocol_error_kind::truncated_payload, "qoi: the data ends before the image does") };
        }
    } // namespace

    result<std::vector<std::uint8_t>> qoi_encode(
        const std::span<const std::uint8_t> pixels,
        const std::uint32_t width,
        const std::uint32_t height,
        const std::uint8_t channels,
        const std::size_t row_stride,
        const qoi_colorspace colorspace)
    {
        if (channels != 3 && channels != 4)
        {
            return invalid(std::format("{} channels; only 3 and 4 are encodable", unsigned{ channels }));
        }
        const std::uint64_t pixel_count = std::uint64_t{ width } * height;
        if (pixel_count == 0 || pixel_count > qoi_max_pixels)
        {
            return invalid(std::format("a {} × {} image", width, height));
        }
        const std::size_t row_bytes = std::size_t{ width } * channels;
        if (row_stride < row_bytes)
        {
            return invalid(std::format("a row stride of {} bytes for rows of {}", row_stride, row_bytes));
        }
        if (pixels.size() < row_stride * (height - 1) + row_bytes)
        {
            return invalid(std::format("{} pixel bytes for {} rows of stride {}", pixels.size(), height, row_stride));
        }

        std::vector<std::uint8_t> output;
        // Every pixel takes at most channels + 1 bytes (QOI_OP_RGB or QOI_OP_RGBA)
        output.reserve(header_size + pixel_count * (channels + 1u) + end_marker.size());
        output.insert(output.end(), { 'q', 'o', 'i', 'f' });
        put_u32(output, width);
        put_u32(output, height);
        output.push_back(channels);
        output.push_back(static_cast<std::uint8_t>(colorspace));

        std::array<rgba, 64> index{};
        rgba previous{ 0, 0, 0, 255 };
        int run = 0;

        for (std::uint32_t y = 0; y < height; ++y)
        {
            const std::uint8_t* row = pixels.data() + row_stride * y;
            for (std::uint32_t x = 0; x < width; ++x, row += channels)
            {
                const rgba pixel{ row[0], row[1], row[2], channels == 4 ? row[3] : std::uint8_t{ 255 } };
                const bool last = y == height - 1 && x == width - 1;

                if (pixel == previous)
                {
                    ++run;
                    if (run == max_run || last)
                    {
                        output.push_back(static_cast<std::uint8_t>(op_run | (run - 1)));
                        run = 0;
                    }
                    continue;
                }

                if (run > 0)
                {
                    output.push_back(static_cast<std::uint8_t>(op_run | (run - 1)));
                    run = 0;
                }

                const std::size_t position = index_position(pixel);
                if (index[position] == pixel)
                {
                    output.push_back(static_cast<std::uint8_t>(op_index | position));
                }
                else
                {
                    index[position] = pixel;
                    if (pixel.a == previous.a)
                    {
                        const int dr = wrapped_difference(pixel.r, previous.r);
                        const int dg = wrapped_difference(pixel.g, previous.g);
                        const int db = wrapped_difference(pixel.b, previous.b);
                        const int dr_dg = dr - dg;
                        const int db_dg = db - dg;

                        if (dr >= -2 && dr <= 1 && dg >= -2 && dg <= 1 && db >= -2 && db <= 1)
                        {
                            output.push_back(
                                static_cast<std::uint8_t>(op_diff | ((dr + 2) << 4) | ((dg + 2) << 2) | (db + 2)));
                        }
                        else if (dr_dg >= -8 && dr_dg <= 7 && dg >= -32 && dg <= 31 && db_dg >= -8 && db_dg <= 7)
                        {
                            output.push_back(static_cast<std::uint8_t>(op_luma | (dg + 32)));
                            output.push_back(static_cast<std::uint8_t>(((dr_dg + 8) << 4) | (db_dg + 8)));
                        }
                        else
                        {
                            output.insert(output.end(), { op_rgb, pixel.r, pixel.g, pixel.b });
                        }
                    }
                    else
                    {
                        output.insert(output.end(), { op_rgba, pixel.r, pixel.g, pixel.b, pixel.a });
                    }
                }
                previous = pixel;
            }
        }

        output.insert(output.end(), end_marker.begin(), end_marker.end());
        return output;
    }

    result<qoi_image> qoi_decode(const std::span<const std::uint8_t> bytes)
    {
        if (bytes.size() < header_size)
        {
            return truncated();
        }
        if (std::memcmp(bytes.data(), "qoif", 4) != 0)
        {
            return invalid("the data doesn't start with the magic \"qoif\"");
        }

        qoi_image image;
        image.width = get_u32(bytes.data() + 4);
        image.height = get_u32(bytes.data() + 8);
        image.channels = bytes[12];
        const std::uint8_t colorspace = bytes[13];
        if (image.channels != 3 && image.channels != 4)
        {
            return invalid(std::format("{} channels in the header", unsigned{ image.channels }));
        }
        if (colorspace > 1)
        {
            return invalid(std::format("colorspace {} in the header", unsigned{ colorspace }));
        }
        image.colorspace = static_cast<qoi_colorspace>(colorspace);

        const std::uint64_t pixel_count = std::uint64_t{ image.width } * image.height;
        if (pixel_count == 0 || pixel_count > qoi_max_pixels)
        {
            return invalid(std::format("a {} × {} image", image.width, image.height));
        }
        // One byte encodes at most max_run pixels, so a size the input can't hold is refused before allocating
        const std::size_t chunk_bytes = bytes.size() - header_size;
        if (chunk_bytes < end_marker.size() || pixel_count > std::uint64_t{ chunk_bytes - end_marker.size() } * max_run)
        {
            return truncated();
        }

        image.pixels.resize(pixel_count * image.channels);
        std::uint8_t* out = image.pixels.data();

        std::array<rgba, 64> index{};
        rgba pixel{ 0, 0, 0, 255 };
        std::size_t position = header_size;
        const std::size_t chunks_end = bytes.size() - end_marker.size();
        int run = 0;

        for (std::uint64_t written = 0; written < pixel_count; ++written)
        {
            if (run > 0)
            {
                --run;
            }
            else
            {
                if (position >= chunks_end)
                {
                    return truncated();
                }
                const std::uint8_t b1 = bytes[position++];
                if (b1 == op_rgb || b1 == op_rgba)
                {
                    const std::size_t count = b1 == op_rgb ? 3 : 4;
                    if (chunks_end - position < count)
                    {
                        return truncated();
                    }
                    pixel.r = bytes[position];
                    pixel.g = bytes[position + 1];
                    pixel.b = bytes[position + 2];
                    if (b1 == op_rgba)
                    {
                        pixel.a = bytes[position + 3];
                    }
                    position += count;
                }
                else if ((b1 & tag_mask) == op_index)
                {
                    pixel = index[b1];
                }
                else if ((b1 & tag_mask) == op_diff)
                {
                    pixel.r = static_cast<std::uint8_t>(pixel.r + ((b1 >> 4) & 0x03) - 2);
                    pixel.g = static_cast<std::uint8_t>(pixel.g + ((b1 >> 2) & 0x03) - 2);
                    pixel.b = static_cast<std::uint8_t>(pixel.b + (b1 & 0x03) - 2);
                }
                else if ((b1 & tag_mask) == op_luma)
                {
                    if (position >= chunks_end)
                    {
                        return truncated();
                    }
                    const std::uint8_t b2 = bytes[position++];
                    const int dg = (b1 & 0x3f) - 32;
                    pixel.r = static_cast<std::uint8_t>(pixel.r + dg - 8 + ((b2 >> 4) & 0x0f));
                    pixel.g = static_cast<std::uint8_t>(pixel.g + dg);
                    pixel.b = static_cast<std::uint8_t>(pixel.b + dg - 8 + (b2 & 0x0f));
                }
                else // op_run
                {
                    run = b1 & 0x3f;
                }
                index[index_position(pixel)] = pixel;
            }

            out[0] = pixel.r;
            out[1] = pixel.g;
            out[2] = pixel.b;
            if (image.channels == 4)
            {
                out[3] = pixel.a;
            }
            out += image.channels;
        }

        if (run > 0 || position != chunks_end ||
            std::memcmp(bytes.data() + chunks_end, end_marker.data(), end_marker.size()) != 0)
        {
            return invalid("the data after the last pixel isn't the end marker");
        }
        return image;
    }
} // namespace avis::network
