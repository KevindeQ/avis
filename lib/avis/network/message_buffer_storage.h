#ifndef AVIS_NETWORK_MESSAGE_BUFFER_STORAGE_H
#define AVIS_NETWORK_MESSAGE_BUFFER_STORAGE_H

// Private: where a message_buffer's bytes live. The heap, or a slot of a session's shared-memory pool
// (shared_memory.h). Handing a buffer to Zenoh moves its storage into the zenoh::Bytes, so a put copies nothing.

#include "avis/network/message_buffer.h"
#include "avis/network/zenoh_glue.h"

#include <cstddef>
#include <memory>
#include <span>

namespace avis::network::detail
{
    struct buffer_storage
    {
        virtual ~buffer_storage() = default;

        virtual bool is_shared_memory() const noexcept
        {
            return false;
        }

        // The payload for a put, taking the bytes out of this storage. `owner` is this storage, released by the caller:
        // the returned Bytes deletes it when Zenoh is done with the bytes.
        virtual zenoh::Bytes into_bytes(std::span<std::byte> bytes, std::unique_ptr<buffer_storage> owner) = 0;
    };

    struct heap_storage final : buffer_storage
    {
        explicit heap_storage(std::size_t size) : bytes{ std::make_unique_for_overwrite<std::byte[]>(size) } {}

        zenoh::Bytes into_bytes(std::span<std::byte> bytes, std::unique_ptr<buffer_storage> owner) override;

        std::unique_ptr<std::byte[]> bytes;
    };

    struct message_buffer_access
    {
        static message_buffer make(std::unique_ptr<buffer_storage> storage, std::span<std::byte> bytes) noexcept
        {
            return message_buffer{ std::move(storage), bytes };
        }

        static bool is_shared_memory(const message_buffer& buffer) noexcept
        {
            return buffer.storage_ != nullptr && buffer.storage_->is_shared_memory();
        }

        // The buffer's bytes as a Zenoh payload, without a copy. The buffer is empty afterwards.
        static zenoh::Bytes into_bytes(message_buffer&& buffer);
    };
} // namespace avis::network::detail

#endif
