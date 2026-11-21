#include "avis/network/message_buffer.h"

#include "avis/network/message_buffer_storage.h"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace avis::network
{
    namespace detail
    {
        zenoh::Bytes heap_storage::into_bytes(const std::span<std::byte> bytes, std::unique_ptr<buffer_storage> owner)
        {
            // Zenoh calls the deleter once, from whichever thread drops the last reference to the payload
            buffer_storage* const released = owner.release();
            return zenoh::Bytes{ reinterpret_cast<std::uint8_t*>(bytes.data()),
                                 bytes.size(),
                                 [released](std::uint8_t*) { delete released; } };
        }

        zenoh::Bytes message_buffer_access::into_bytes(message_buffer&& buffer)
        {
            message_buffer taken = std::move(buffer);
            if (taken.storage_ == nullptr || taken.bytes_.empty())
            {
                return zenoh::Bytes{};
            }
            buffer_storage& storage = *taken.storage_;
            return storage.into_bytes(taken.bytes_, std::move(taken.storage_));
        }
    } // namespace detail

    message_buffer::message_buffer() noexcept = default;

    message_buffer::message_buffer(const std::size_t size)
    {
        if (size == 0)
        {
            return;
        }
        auto storage = std::make_unique<detail::heap_storage>(size);
        bytes_ = std::span<std::byte>{ storage->bytes.get(), size };
        storage_ = std::move(storage);
    }

    message_buffer::message_buffer(
        std::unique_ptr<detail::buffer_storage> storage, const std::span<std::byte> bytes) noexcept :
        storage_{ std::move(storage) },
        bytes_{ bytes }
    {}

    message_buffer message_buffer::copy_of(const std::span<const std::byte> bytes)
    {
        message_buffer buffer{ bytes.size() };
        std::ranges::copy(bytes, buffer.data());
        return buffer;
    }

    message_buffer message_buffer::copy_of(const message_view& view)
    {
        return copy_of(view.payload());
    }

    message_buffer::message_buffer(message_buffer&& other) noexcept :
        storage_{ std::move(other.storage_) },
        bytes_{ std::exchange(other.bytes_, {}) }
    {}

    message_buffer& message_buffer::operator=(message_buffer&& other) noexcept
    {
        if (this != &other)
        {
            storage_ = std::move(other.storage_);
            bytes_ = std::exchange(other.bytes_, {});
        }
        return *this;
    }

    message_buffer::~message_buffer() = default;

    message_buffer message_buffer::clone() const
    {
        return copy_of(span());
    }
} // namespace avis::network
