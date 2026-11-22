// QOI (docs/tasks/13-network.md §13.12, docs/design/02a-world-host-protocol.md §5.4)

#include "avis/network/error.h"
#include "avis/network/qoi.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <random>
#include <span>
#include <vector>

namespace
{
    using namespace avis::network;

    std::vector<std::uint8_t> bytes(const std::initializer_list<int> values)
    {
        std::vector<std::uint8_t> result;
        for (const int value : values)
        {
            result.push_back(static_cast<std::uint8_t>(value));
        }
        return result;
    }

    std::vector<std::uint8_t> with_end_marker(std::vector<std::uint8_t> data)
    {
        data.insert(data.end(), { 0, 0, 0, 0, 0, 0, 0, 1 });
        return data;
    }

    // Pixels that exercise every op: repeats (runs), small and medium deltas (diff, luma), colours seen before
    // (index), random colours (rgb) and, with 4 channels, alpha changes (rgba)
    std::vector<std::uint8_t> mixed_pixels(
        std::mt19937& random,
        const std::uint32_t width,
        const std::uint32_t height,
        const std::uint8_t channels,
        const std::size_t row_stride)
    {
        std::vector<std::uint8_t> pixels(row_stride * height, 0xcd); // the padding stays 0xcd
        std::vector<std::array<std::uint8_t, 4>> seen{ { 0, 0, 0, 255 } };
        std::array<std::uint8_t, 4> current{ 0, 0, 0, 255 };
        std::uniform_int_distribution<int> choice(0, 9);
        std::uniform_int_distribution<int> byte(0, 255);
        std::uniform_int_distribution<int> small(-2, 1);
        std::uniform_int_distribution<int> medium(-20, 20);

        for (std::uint32_t y = 0; y < height; ++y)
        {
            for (std::uint32_t x = 0; x < width; ++x)
            {
                switch (choice(random))
                {
                case 0:
                case 1:
                case 2: // repeat
                    break;
                case 3:
                case 4: // diff
                    for (int c = 0; c < 3; ++c)
                    {
                        current[c] = static_cast<std::uint8_t>(current[c] + small(random));
                    }
                    break;
                case 5:
                case 6: // luma
                    {
                        const int dg = medium(random);
                        for (int c = 0; c < 3; ++c)
                        {
                            current[c] = static_cast<std::uint8_t>(current[c] + dg + (c == 1 ? 0 : small(random) * 3));
                        }
                        break;
                    }
                case 7: // seen before
                    current = seen[std::uniform_int_distribution<std::size_t>(0, seen.size() - 1)(random)];
                    if (channels == 3)
                    {
                        current[3] = 255;
                    }
                    break;
                default: // anything
                    for (int c = 0; c < 3; ++c)
                    {
                        current[c] = static_cast<std::uint8_t>(byte(random));
                    }
                    if (channels == 4 && choice(random) < 3)
                    {
                        current[3] = static_cast<std::uint8_t>(byte(random));
                    }
                    break;
                }
                seen.push_back(current);
                std::uint8_t* const pixel = pixels.data() + row_stride * y + std::size_t{ x } * channels;
                for (int c = 0; c < channels; ++c)
                {
                    pixel[c] = current[c];
                }
            }
        }
        return pixels;
    }

    // The rows of pixels without their padding
    std::vector<std::uint8_t> tight(
        const std::vector<std::uint8_t>& pixels,
        const std::uint32_t width,
        const std::uint32_t height,
        const std::uint8_t channels,
        const std::size_t row_stride)
    {
        std::vector<std::uint8_t> rows;
        const std::size_t row_bytes = std::size_t{ width } * channels;
        for (std::uint32_t y = 0; y < height; ++y)
        {
            const auto first = pixels.begin() + static_cast<std::ptrdiff_t>(row_stride * y);
            rows.insert(rows.end(), first, first + static_cast<std::ptrdiff_t>(row_bytes));
        }
        return rows;
    }
} // namespace

TEST_CASE("QOI encodes every op as the specification says", "[network][unit]")
{
    SECTION("run, diff, luma, rgb and index")
    {
        // (0,0,0) twice equals the initial previous pixel (0,0,0,255): a run of 2, 0xc1. (1,1,1): diff +1,+1,+1, 0x7f.
        // (11,12,10): luma dg = 11, dr − dg = −1, db − dg = −2: 0xab 0x76. (200,0,50): rgb. (1,1,1) again: index 4,
        // since (1·3 + 1·5 + 1·7 + 255·11) mod 64 = 4.
        const auto pixels = bytes({ 0, 0, 0, 0, 0, 0, 1, 1, 1, 11, 12, 10, 200, 0, 50, 1, 1, 1 });
        const auto encoded = qoi_encode(pixels, 6, 1, 3, 18);
        REQUIRE(encoded.has_value());
        CHECK(*encoded == with_end_marker(bytes({ 'q',  'o',  'i',  'f',  0,    0,   0, 6,  0,   0, 0, 1, 3, 0, //
                                                  0xc1, 0x7f, 0xab, 0x76, 0xfe, 200, 0, 50, 0x04 })));

        const auto decoded = qoi_decode(*encoded);
        REQUIRE(decoded.has_value());
        CHECK(decoded->width == 6);
        CHECK(decoded->height == 1);
        CHECK(decoded->channels == 3);
        CHECK(decoded->colorspace == qoi_colorspace::srgb);
        CHECK(decoded->pixels == pixels);
    }

    SECTION("rgba when the alpha changes; the colorspace byte")
    {
        const auto pixels = bytes({ 10, 20, 30, 40 });
        const auto encoded = qoi_encode(pixels, 1, 1, 4, 4, qoi_colorspace::linear);
        REQUIRE(encoded.has_value());
        CHECK(
            *encoded ==
            with_end_marker(bytes({ 'q', 'o', 'i', 'f', 0, 0, 0, 1, 0, 0, 0, 1, 4, 1, 0xff, 10, 20, 30, 40 })));
        const auto decoded = qoi_decode(*encoded);
        REQUIRE(decoded.has_value());
        CHECK(decoded->colorspace == qoi_colorspace::linear);
        CHECK(decoded->pixels == pixels);
    }

    SECTION("runs stop at 62 pixels")
    {
        const std::vector<std::uint8_t> pixels(130 * 3, 0);
        const auto encoded = qoi_encode(pixels, 130, 1, 3, 130 * 3);
        REQUIRE(encoded.has_value());
        CHECK(
            *encoded ==
            with_end_marker(bytes({ 'q', 'o', 'i', 'f', 0, 0, 0, 130, 0, 0, 0, 1, 3, 0, 0xfd, 0xfd, 0xc5 })));
        const auto decoded = qoi_decode(*encoded);
        REQUIRE(decoded.has_value());
        CHECK(decoded->pixels == pixels);
    }
}

TEST_CASE("QOI round trips random images of every size from 1 × 1 to 64 × 64", "[network][unit]")
{
    std::mt19937 random{ 20261122 };
    for (std::uint32_t height = 1; height <= 64; ++height)
    {
        for (std::uint32_t width = 1; width <= 64; ++width)
        {
            const std::uint8_t channels = (width + height) % 2 == 0 ? 3 : 4;
            const std::size_t row_stride = std::size_t{ width } * channels + (width % 3); // some rows padded
            const auto pixels = mixed_pixels(random, width, height, channels, row_stride);

            const auto encoded = qoi_encode(pixels, width, height, channels, row_stride);
            REQUIRE(encoded.has_value());
            const auto decoded = qoi_decode(*encoded);
            REQUIRE(decoded.has_value());
            REQUIRE(decoded->width == width);
            REQUIRE(decoded->height == height);
            REQUIRE(decoded->channels == channels);
            REQUIRE(decoded->pixels == tight(pixels, width, height, channels, row_stride));

            // Deterministic, and the tight rows encode to the same bytes
            const auto again = qoi_encode(decoded->pixels, width, height, channels, std::size_t{ width } * channels);
            REQUIRE(again.has_value());
            REQUIRE(*again == *encoded);
        }
    }
}

TEST_CASE("QOI refuses bad arguments and malformed data", "[network][unit]")
{
    const auto pixels = bytes({ 1, 2, 3, 4, 5, 6 });

    SECTION("encoder arguments")
    {
        CHECK(is_error(qoi_encode(pixels, 2, 1, 2, 4).error(), protocol_error_kind::invalid_value));
        CHECK(is_error(qoi_encode(pixels, 0, 1, 3, 0).error(), protocol_error_kind::invalid_value));
        CHECK(is_error(qoi_encode(pixels, 2, 0, 3, 6).error(), protocol_error_kind::invalid_value));
        CHECK(is_error(qoi_encode(pixels, 2, 1, 3, 5).error(), protocol_error_kind::invalid_value)); // stride
        CHECK(is_error(qoi_encode(pixels, 2, 2, 3, 6).error(), protocol_error_kind::invalid_value)); // too few bytes
        CHECK(is_error(qoi_encode(pixels, 20'000, 20'001, 3, 60'000).error(), protocol_error_kind::invalid_value));
    }

    const auto encoded = qoi_encode(pixels, 2, 1, 3, 6);
    REQUIRE(encoded.has_value());

    SECTION("truncated data")
    {
        for (std::size_t size = 0; size < encoded->size(); ++size)
        {
            const auto decoded = qoi_decode(std::span{ encoded->data(), size });
            REQUIRE_FALSE(decoded.has_value());
            CHECK(
                (is_error(decoded.error(), protocol_error_kind::truncated_payload) ||
                 is_error(decoded.error(), protocol_error_kind::invalid_value)));
        }
        CHECK(is_error(qoi_decode(std::span{ encoded->data(), 10 }).error(), protocol_error_kind::truncated_payload));
    }

    SECTION("a bad header")
    {
        auto bad = *encoded;
        bad[0] = 'Q';
        CHECK(is_error(qoi_decode(bad).error(), protocol_error_kind::invalid_value));
        bad = *encoded;
        bad[12] = 5; // channels
        CHECK(is_error(qoi_decode(bad).error(), protocol_error_kind::invalid_value));
        bad = *encoded;
        bad[13] = 2; // colorspace
        CHECK(is_error(qoi_decode(bad).error(), protocol_error_kind::invalid_value));
        bad = *encoded;
        bad[7] = 0; // width 0
        CHECK(is_error(qoi_decode(bad).error(), protocol_error_kind::invalid_value));
    }

    SECTION("a size the data can't hold is refused before allocating")
    {
        // 16384 × 16384 pixels from 26 bytes: at most 62 pixels per byte
        auto huge = *encoded;
        huge[4] = 0;
        huge[5] = 0;
        huge[6] = 0x40;
        huge[7] = 0;
        huge[8] = 0;
        huge[9] = 0;
        huge[10] = 0x40;
        huge[11] = 0;
        CHECK(is_error(qoi_decode(huge).error(), protocol_error_kind::truncated_payload));
    }

    SECTION("anything but the end marker after the last pixel")
    {
        auto trailing = *encoded;
        trailing.insert(trailing.end() - 8, std::uint8_t{ 0x04 });
        CHECK(is_error(qoi_decode(trailing).error(), protocol_error_kind::invalid_value));
        auto bad_marker = *encoded;
        bad_marker.back() = 2;
        CHECK(is_error(qoi_decode(bad_marker).error(), protocol_error_kind::invalid_value));
    }
}
