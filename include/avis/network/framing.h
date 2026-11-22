#ifndef AVIS_NETWORK_FRAMING_H
#define AVIS_NETWORK_FRAMING_H

// Message framing (docs/design/02-communication.md §4; docs/tasks/13-network.md §13.8).
//
// Every payload starts with a 24-byte little-endian header:
//
//   offset  size  field
//   0       4     magic           'A', 'V', 'I', 'S'
//   4       2     protocol_major  of the message's catalogue
//   6       2     protocol_minor  of the message's catalogue
//   8       2     message_type    protocol::message_type
//   10      2     flags           bit 0: compressed (reserved); bits 1–15: reserved, 0
//   12      4     payload_size    bytes after the header
//   16      8     sequence        the step index, the stream sequence, or a per-publisher counter (02 §4)
//
// The header carries the version of the catalogue the message type belongs to (protocol/message_type.h). A reader
// refuses another major version and accepts any minor one: newer minors only append fields, which the reader skips.
//
// A message is a struct with a serialize function (serializer.h) and a static constexpr protocol::message_type type.
// The encoder and the decoder both check the message class's size limit, so an oversized message is refused before it
// is sent and when it arrives (the World turns the latter into data_error).

#include "avis/error.h"
#include "avis/network/byte_views.h"
#include "avis/network/error.h"
#include "avis/network/message_buffer.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/serializer.h"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

namespace avis::network
{
    struct protocol_version
    {
        std::uint16_t major = 0;
        std::uint16_t minor = 0;

        constexpr bool operator==(const protocol_version&) const = default;
    };

    // The three contracts' versions (02 §4, 02a §8)
    inline constexpr protocol_version workbench_world_protocol{ 1, 0 };
    inline constexpr protocol_version workbench_host_protocol{ 1, 0 };
    inline constexpr protocol_version world_host_api{ 1, 0 };

    constexpr protocol_version version_of(const protocol::catalogue catalogue) noexcept
    {
        switch (catalogue)
        {
        case protocol::catalogue::workbench_world:
            return workbench_world_protocol;
        case protocol::catalogue::workbench_host:
            return workbench_host_protocol;
        case protocol::catalogue::world_host:
            return world_host_api;
        }
        return {};
    }

    inline constexpr std::array<std::byte, 4> frame_magic{
        std::byte{ 'A' }, std::byte{ 'V' }, std::byte{ 'I' }, std::byte{ 'S' }
    };
    inline constexpr std::size_t frame_header_size = 24;

    inline constexpr std::uint16_t frame_flag_compressed = 0x0001; // reserved: decoding it is invalid_value

    struct frame_header
    {
        std::array<std::byte, 4> magic = frame_magic;
        std::uint16_t protocol_major = 0;
        std::uint16_t protocol_minor = 0;
        protocol::message_type message_type{};
        std::uint16_t flags = 0;
        std::uint32_t payload_size = 0;
        std::uint64_t sequence = 0;

        bool operator==(const frame_header&) const = default;
    };

    // A message the framing can encode: serializable both ways, with a known static type
    template<typename T>
    concept framed_message =
        std::default_initializable<T> && serializable<T, byte_writer> && serializable<T, byte_reader> && requires {
            { T::type } -> std::convertible_to<protocol::message_type>;
        } && protocol::is_known(T::type);

    // The header as its 24 bytes; no checks
    std::array<std::byte, frame_header_size> encode_header(const frame_header& header) noexcept;

    // The header of a frame, checked: the magic, a known type, the major version of the type's catalogue, the flags,
    // payload_size against the bytes after the header, and the class limit. A frame shorter than a header is
    // truncated_payload.
    result<frame_header> decode_header(std::span<const std::byte> frame);

    // The header a message of this type and payload size gets: its catalogue's version, no flags
    frame_header make_header(protocol::message_type type, std::size_t payload_size, std::uint64_t sequence) noexcept;

    namespace detail
    {
        // payload_too_large when payload_size is above the class limit of type
        result<void> check_payload_limit(protocol::message_type type, std::size_t payload_size);

        // payload_size_mismatch unless the buffer holds exactly a header and payload_size bytes
        result<void> check_buffer_size(std::size_t buffer_size, std::size_t payload_size);

        // unknown_message_type unless header is of the expected type
        result<void> check_type(const frame_header& header, protocol::message_type expected);
    } // namespace detail

    // The size of message's frame: the header and its payload. payload_too_large above the class limit.
    template<framed_message T>
    result<std::size_t> encoded_size(const T& message)
    {
        const auto payload_size = serialized_size(message);
        if (!payload_size)
        {
            return std::unexpected{ payload_size.error() };
        }
        if (auto checked = detail::check_payload_limit(T::type, *payload_size); !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return frame_header_size + *payload_size;
    }

    // Encodes message into buffer, which must be exactly encoded_size(message) bytes (a shared-memory buffer from
    // session::allocate, for example); otherwise payload_size_mismatch
    template<framed_message T>
    result<void> encode_message_into(message_buffer& buffer, const std::uint64_t sequence, const T& message)
    {
        const auto payload_size = serialized_size(message);
        if (!payload_size)
        {
            return std::unexpected{ payload_size.error() };
        }
        if (auto checked = detail::check_payload_limit(T::type, *payload_size); !checked)
        {
            return checked;
        }
        if (auto checked = detail::check_buffer_size(buffer.size(), *payload_size); !checked)
        {
            return checked;
        }

        const auto header = encode_header(make_header(T::type, *payload_size, sequence));
        std::copy(header.begin(), header.end(), buffer.data());
        byte_writer writer{ buffer.span().subspan(frame_header_size) };
        writer.field(message);
        if (auto written = writer.finish(); !written)
        {
            return std::unexpected{ std::move(written.error()) };
        }
        return {};
    }

    // message framed in a new heap buffer
    template<framed_message T>
    result<message_buffer> encode_message(const std::uint64_t sequence, const T& message)
    {
        const auto size = encoded_size(message);
        if (!size)
        {
            return std::unexpected{ size.error() };
        }
        message_buffer buffer{ *size };
        if (auto encoded = encode_message_into(buffer, sequence, message); !encoded)
        {
            return std::unexpected{ std::move(encoded.error()) };
        }
        return buffer;
    }

    // The header and the message of a frame of type T. Another type is unknown_message_type, before the payload is
    // read. Trailing payload bytes (fields of a newer minor version) are ignored.
    template<framed_message T>
    result<std::pair<frame_header, T>> decode_message(const std::span<const std::byte> frame)
    {
        auto header = decode_header(frame);
        if (!header)
        {
            return std::unexpected{ std::move(header.error()) };
        }
        if (auto checked = detail::check_type(*header, T::type); !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        auto message = from_bytes<T>(frame.subspan(frame_header_size));
        if (!message)
        {
            return std::unexpected{ std::move(message.error()) };
        }
        return std::pair<frame_header, T>{ *header, std::move(*message) };
    }
} // namespace avis::network

#endif
