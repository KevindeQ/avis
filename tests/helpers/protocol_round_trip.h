#ifndef AVIS_TESTS_HELPERS_PROTOCOL_ROUND_TRIP_H
#define AVIS_TESTS_HELPERS_PROTOCOL_ROUND_TRIP_H

// Helpers for the catalogue tests (docs/tasks/13-network.md §13.10–§13.12)

#include "avis/network/framing.h"
#include "avis/network/message_buffer.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::tests
{
    inline std::vector<std::byte> bytes_of(const network::message_buffer& buffer)
    {
        const auto span = buffer.span();
        return { span.begin(), span.end() };
    }

    // Frames message, decodes it as T and frames the result again: the two frames must be identical, so every field
    // survived. Returns the decoded message for further checks.
    template<network::framed_message T>
    T round_trip(const T& message, const std::uint64_t sequence = 7)
    {
        const auto encoded = network::encode_message(sequence, message);
        REQUIRE(encoded.has_value());
        const std::vector<std::byte> first = bytes_of(*encoded);

        auto decoded = network::decode_message<T>(first);
        REQUIRE(decoded.has_value());
        CHECK(decoded->first.sequence == sequence);
        CHECK(decoded->first.message_type == T::type);

        const auto again = network::encode_message(sequence, decoded->second);
        REQUIRE(again.has_value());
        CHECK(bytes_of(*again) == first);
        return std::move(decoded->second);
    }

    // Lowercase hex of bytes, two characters each, no separators
    inline std::string to_hex(const std::vector<std::byte>& bytes)
    {
        std::string text;
        text.reserve(bytes.size() * 2);
        for (const std::byte value : bytes)
        {
            text += std::format("{:02x}", static_cast<unsigned>(value));
        }
        return text;
    }

    // Removes spaces and line breaks from a golden hex literal written in groups
    inline std::string compact_hex(const std::string_view grouped)
    {
        std::string text;
        for (const char c : grouped)
        {
            if (c != ' ' && c != '\n')
            {
                text += c;
            }
        }
        return text;
    }
} // namespace avis::tests

#endif
