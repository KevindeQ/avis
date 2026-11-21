#ifndef AVIS_NETWORK_MESSAGE_BUFFER_H
#define AVIS_NETWORK_MESSAGE_BUFFER_H

// Message payloads (docs/design/02-communication.md §1, §2.1; docs/tasks/13-network.md §13.3, §13.8).
//
// message_buffer owns the bytes of one outgoing (or copied-out) message: on the heap, or in Zenoh shared memory when
// session::allocate gives it a shared-memory slot (task 13.6). Callers can't tell the two apart: the same span(), the
// same publisher::put. Move-only; clone() copies explicitly.
//
// message_view is an incoming sample as a subscriber handler sees it: the key and the payload bytes, valid only
// during the handler call. message_buffer::copy_of(view) keeps the payload.

#include <cstddef>
#include <memory>
#include <span>
#include <string_view>

namespace avis::network
{
    namespace detail
    {
        struct buffer_storage;
        struct message_buffer_access;
    } // namespace detail

    class message_view
    {
    public:
        message_view(std::string_view key, std::span<const std::byte> payload) noexcept :
            key_{ key },
            payload_{ payload }
        {}

        // The sample's key expression, for example "avis/world/world-0/scene/transforms"
        std::string_view key() const noexcept
        {
            return key_;
        }

        std::span<const std::byte> payload() const noexcept
        {
            return payload_;
        }

    private:
        std::string_view key_;
        std::span<const std::byte> payload_;
    };

    class message_buffer
    {
    public:
        // An empty buffer: size 0
        message_buffer() noexcept;

        // A heap buffer of size bytes, with unspecified contents. Throws std::bad_alloc when it can't allocate.
        explicit message_buffer(std::size_t size);

        static message_buffer copy_of(std::span<const std::byte> bytes);
        static message_buffer copy_of(const message_view& view);

        message_buffer(message_buffer&& other) noexcept;
        message_buffer& operator=(message_buffer&& other) noexcept;
        message_buffer(const message_buffer&) = delete;
        message_buffer& operator=(const message_buffer&) = delete;
        ~message_buffer();

        // A heap copy of the bytes, whatever this buffer's storage
        message_buffer clone() const;

        std::span<std::byte> span() noexcept
        {
            return bytes_;
        }

        std::span<const std::byte> span() const noexcept
        {
            return bytes_;
        }

        std::byte* data() noexcept
        {
            return bytes_.data();
        }

        const std::byte* data() const noexcept
        {
            return bytes_.data();
        }

        std::size_t size() const noexcept
        {
            return bytes_.size();
        }

        bool empty() const noexcept
        {
            return bytes_.empty();
        }

    private:
        friend struct detail::message_buffer_access;

        message_buffer(std::unique_ptr<detail::buffer_storage> storage, std::span<std::byte> bytes) noexcept;

        std::unique_ptr<detail::buffer_storage> storage_;
        std::span<std::byte> bytes_;
    };
} // namespace avis::network

#endif
