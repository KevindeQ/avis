#include "avis/network/framing.h"

#include <algorithm>
#include <cstring>
#include <format>

namespace avis::network
{
    namespace
    {
        template<typename T>
        void put(std::array<std::byte, frame_header_size>& bytes, const std::size_t offset, const T value) noexcept
        {
            std::memcpy(bytes.data() + offset, &value, sizeof(T)); // little-endian (byte_views.h)
        }

        template<typename T>
        T get(const std::span<const std::byte> bytes, const std::size_t offset) noexcept
        {
            T value{};
            std::memcpy(&value, bytes.data() + offset, sizeof(T));
            return value;
        }
    } // namespace

    std::array<std::byte, frame_header_size> encode_header(const frame_header& header) noexcept
    {
        std::array<std::byte, frame_header_size> bytes{};
        std::copy(header.magic.begin(), header.magic.end(), bytes.begin());
        put(bytes, 4, header.protocol_major);
        put(bytes, 6, header.protocol_minor);
        put(bytes, 8, static_cast<std::uint16_t>(header.message_type));
        put(bytes, 10, header.flags);
        put(bytes, 12, header.payload_size);
        put(bytes, 16, header.sequence);
        return bytes;
    }

    frame_header make_header(
        const protocol::message_type type, const std::size_t payload_size, const std::uint64_t sequence) noexcept
    {
        const protocol::message_type_info* const info = protocol::find_message_type(static_cast<std::uint16_t>(type));
        const protocol_version version = info != nullptr ? version_of(info->catalogue) : protocol_version{};
        return frame_header{
            .protocol_major = version.major,
            .protocol_minor = version.minor,
            .message_type = type,
            .flags = 0,
            .payload_size = static_cast<std::uint32_t>(payload_size),
            .sequence = sequence,
        };
    }

    result<frame_header> decode_header(const std::span<const std::byte> frame)
    {
        if (frame.size() < frame_header_size)
        {
            return std::unexpected{ make_error(
                protocol_error_kind::truncated_payload,
                std::format(
                    "a frame of {} bytes is shorter than the {}-byte header", frame.size(), frame_header_size)) };
        }

        frame_header header;
        std::copy_n(frame.begin(), 4, header.magic.begin());
        if (header.magic != frame_magic)
        {
            return std::unexpected{ make_error(
                protocol_error_kind::bad_magic, "the frame doesn't start with the Avis magic 'AVIS'") };
        }

        header.protocol_major = get<std::uint16_t>(frame, 4);
        header.protocol_minor = get<std::uint16_t>(frame, 6);
        const auto raw_type = get<std::uint16_t>(frame, 8);
        header.flags = get<std::uint16_t>(frame, 10);
        header.payload_size = get<std::uint32_t>(frame, 12);
        header.sequence = get<std::uint64_t>(frame, 16);

        const protocol::message_type_info* const info = protocol::find_message_type(raw_type);
        if (info == nullptr)
        {
            return std::unexpected{ make_error(
                protocol_error_kind::unknown_message_type, std::format("an unknown message type 0x{:04x}", raw_type)) };
        }
        header.message_type = info->type;

        const protocol_version version = version_of(info->catalogue);
        if (header.protocol_major != version.major)
        {
            return std::unexpected{ make_error(
                protocol_error_kind::unsupported_major_version,
                std::format(
                    "{} is version {}.{}; this build speaks major version {}",
                    info->name,
                    header.protocol_major,
                    header.protocol_minor,
                    version.major)) };
        }

        if ((header.flags & frame_flag_compressed) != 0)
        {
            return std::unexpected{ make_error(
                protocol_error_kind::invalid_value,
                std::format("{} is flagged compressed, which is reserved", info->name)) };
        }
        if (header.flags != 0)
        {
            return std::unexpected{ make_error(
                protocol_error_kind::invalid_value,
                std::format("{} has reserved flag bits set: 0x{:04x}", info->name, header.flags)) };
        }

        const std::size_t received = frame.size() - frame_header_size;
        if (header.payload_size != received)
        {
            return std::unexpected{ make_error(
                protocol_error_kind::payload_size_mismatch,
                std::format("{} says {} payload bytes but {} arrived", info->name, header.payload_size, received)) };
        }

        if (auto checked = detail::check_payload_limit(info->type, header.payload_size); !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return header;
    }

    namespace detail
    {
        result<void> check_payload_limit(const protocol::message_type type, const std::size_t payload_size)
        {
            const std::size_t limit = protocol::payload_limit(protocol::class_of(type));
            if (payload_size > limit)
            {
                return std::unexpected{ make_error(
                    protocol_error_kind::payload_too_large,
                    std::format(
                        "a {} payload of {} bytes is above its class's limit of {} bytes",
                        protocol::to_string(type),
                        payload_size,
                        limit)) };
            }
            return {};
        }

        result<void> check_buffer_size(const std::size_t buffer_size, const std::size_t payload_size)
        {
            if (buffer_size != frame_header_size + payload_size)
            {
                return std::unexpected{ make_error(
                    protocol_error_kind::payload_size_mismatch,
                    std::format(
                        "a {}-byte buffer for a frame of {} bytes", buffer_size, frame_header_size + payload_size)) };
            }
            return {};
        }

        result<void> check_type(const frame_header& header, const protocol::message_type expected)
        {
            if (header.message_type != expected)
            {
                return std::unexpected{ make_error(
                    protocol_error_kind::unknown_message_type,
                    std::format(
                        "expected {}, got {}",
                        protocol::to_string(expected),
                        protocol::to_string(header.message_type))) };
            }
            return {};
        }
    } // namespace detail
} // namespace avis::network
