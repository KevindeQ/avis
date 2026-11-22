#ifndef AVIS_NETWORK_QOI_H
#define AVIS_NETWORK_QOI_H

// QOI, "the Quite OK Image Format" (https://qoiformat.org/qoi-specification.pdf), for camera samples across a LAN
// (docs/design/02a-world-host-protocol.md §5.4; docs/tasks/13-network.md §13.12). Lossless, for 8-bit RGB and RGBA.
// Written from the specification with no dependency; the encoder is single-threaded per image and deterministic, so
// one image always encodes to the same bytes.

#include "avis/error.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace avis::network
{
    // The header's colorspace byte; informative only, the pixels are never converted
    enum class qoi_colorspace : std::uint8_t
    {
        srgb = 0, // with linear alpha
        linear = 1
    };

    struct qoi_image
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::uint8_t channels = 3; // 3 (RGB) or 4 (RGBA)
        qoi_colorspace colorspace = qoi_colorspace::srgb;
        std::vector<std::uint8_t> pixels; // rows of width × channels bytes, with no padding
    };

    // The largest image either side accepts, as the reference implementation's guard
    inline constexpr std::uint64_t qoi_max_pixels = 400'000'000;

    // Encodes height rows of width pixels, each row starting row_stride bytes after the previous one. invalid_value for
    // a zero or too large size, channels other than 3 or 4, a row_stride below width × channels, or fewer pixel bytes
    // than the rows need.
    result<std::vector<std::uint8_t>> qoi_encode(
        std::span<const std::uint8_t> pixels,
        std::uint32_t width,
        std::uint32_t height,
        std::uint8_t channels,
        std::size_t row_stride,
        qoi_colorspace colorspace = qoi_colorspace::srgb);

    // Decodes a whole QOI file: truncated_payload when the bytes end before the last pixel or the end marker,
    // invalid_value for a bad magic, size, channels or colorspace byte, or anything but the end marker after the last
    // pixel. The size is checked against the input's length before allocating.
    result<qoi_image> qoi_decode(std::span<const std::uint8_t> bytes);
} // namespace avis::network

#endif
