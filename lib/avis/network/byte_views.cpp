#include "avis/network/byte_views.h"

#include <cstring>
#include <format>

namespace avis::network
{
    byte_writer::byte_writer(std::vector<std::byte>& output) noexcept : vector_{ &output }, counting_{ false } {}

    byte_writer::byte_writer(const std::span<std::byte> output) noexcept : span_{ output }, counting_{ false } {}

    byte_writer::byte_writer(message_buffer& output) noexcept : byte_writer{ output.span() } {}

    void byte_writer::write_bytes(const std::span<const std::byte> bytes)
    {
        if (error_ || bytes.empty())
        {
            return;
        }

        if (vector_ != nullptr)
        {
            vector_->insert(vector_->end(), bytes.begin(), bytes.end());
        }
        else if (!counting_)
        {
            if (bytes.size() > span_.size() - size_)
            {
                fail(
                    protocol_error_kind::payload_too_large,
                    std::format(
                        "the message doesn't fit its {}-byte buffer: {} more bytes at byte {}",
                        span_.size(),
                        bytes.size(),
                        size_));
                return;
            }
            std::memcpy(span_.data() + size_, bytes.data(), bytes.size());
        }
        size_ += bytes.size();
        ++copies_;
    }

    bool byte_writer::write_count(const std::size_t count, const char* const what)
    {
        if (count > std::numeric_limits<std::uint32_t>::max())
        {
            fail(
                protocol_error_kind::payload_too_large,
                std::format("a {} of {} elements: the count doesn't fit a u32", what, count));
            return false;
        }
        write_scalar(static_cast<std::uint32_t>(count));
        return !error_;
    }

    void byte_writer::fail(const protocol_error_kind kind, std::string message)
    {
        if (!error_)
        {
            error_ = make_error(kind, std::move(message));
        }
    }

    result<std::size_t> byte_writer::finish() const
    {
        if (error_)
        {
            return std::unexpected{ *error_ };
        }
        return size_;
    }

    bool byte_reader::read_bytes(const std::span<std::byte> output)
    {
        if (error_)
        {
            return false;
        }
        if (output.size() > remaining())
        {
            fail(
                protocol_error_kind::truncated_payload,
                std::format(
                    "the payload ended inside a {}-byte field: byte {} of {}", output.size(), offset_, input_.size()));
            return false;
        }
        if (!output.empty())
        {
            std::memcpy(output.data(), input_.data() + offset_, output.size());
            offset_ += output.size();
            ++copies_;
        }
        return true;
    }

    std::optional<std::size_t> byte_reader::read_count(const std::size_t element_size, const char* const what)
    {
        std::uint32_t count = 0;
        if (!read_scalar(count) || !check_block(count, element_size, what))
        {
            return std::nullopt;
        }
        return count;
    }

    bool byte_reader::check_block(const std::size_t count, const std::size_t element_size, const char* const what)
    {
        if (error_)
        {
            return false;
        }
        // Checked before allocating, so a corrupt count can't make the reader allocate gigabytes
        if (element_size != 0 && count > remaining() / element_size)
        {
            fail(
                protocol_error_kind::truncated_payload,
                std::format(
                    "a {} of {} elements of {} bytes, but only {} bytes remain at byte {}",
                    what,
                    count,
                    element_size,
                    remaining(),
                    offset_));
            return false;
        }
        return true;
    }

    void byte_reader::fail_enum(const std::uint64_t raw)
    {
        fail(
            protocol_error_kind::invalid_value,
            std::format("an enum value outside its declared values: {} before byte {}", raw, offset_));
    }

    void byte_reader::fail_presence(const std::uint8_t raw, const char* const what)
    {
        fail(
            protocol_error_kind::invalid_value,
            std::format("a {} of {} before byte {}; only 0 or 1", what, raw, offset_));
    }

    void byte_reader::fail(const protocol_error_kind kind, std::string message)
    {
        if (!error_)
        {
            error_ = make_error(kind, std::move(message));
        }
    }

    result<void> byte_reader::finish() const
    {
        if (error_)
        {
            return std::unexpected{ *error_ };
        }
        return {};
    }
} // namespace avis::network
