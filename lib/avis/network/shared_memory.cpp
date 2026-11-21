#include "avis/network/shared_memory.h"

#include "avis/log.h"
#include "avis/network/error.h"
#include "avis/network/message_buffer_storage.h"
#include "avis/network/zenoh_log.h"

#include <format>
#include <span>
#include <utility>
#include <variant>

namespace avis::network::detail
{
    shared_memory_counters& shared_memory_statistics() noexcept
    {
        static shared_memory_counters counters;
        return counters;
    }

#if defined(Z_FEATURE_SHARED_MEMORY) && defined(Z_FEATURE_UNSTABLE_API)
    namespace
    {
        // A buffer in the pool. Zenoh returns the slot to the pool once every receiver has dropped the sample.
        struct shared_memory_storage final : buffer_storage
        {
            explicit shared_memory_storage(zenoh::ZShmMut buffer_in) : buffer{ std::move(buffer_in) } {}

            bool is_shared_memory() const noexcept override
            {
                return true;
            }

            zenoh::Bytes into_bytes(std::span<std::byte>, std::unique_ptr<buffer_storage> owner) override
            {
                // The Bytes takes the buffer itself; the storage around it is no longer needed
                zenoh::Bytes bytes{ std::move(buffer) };
                owner.reset();
                return bytes;
            }

            zenoh::ZShmMut buffer;
        };
    } // namespace

    struct shared_memory_pool::provider
    {
        zenoh::PosixShmProvider posix;
    };

    result<std::unique_ptr<shared_memory_pool>> shared_memory_pool::create(const std::size_t size)
    {
        install_zenoh_logging();
        const zenoh_error_capture capture;
        zenoh::ZResult status = Z_OK;
        zenoh::PosixShmProvider posix{ size, &status };
        if (status != Z_OK)
        {
            return std::unexpected{ make_error(
                network_error_kind::shared_memory_unavailable,
                capture.describe(std::format("Zenoh couldn't create a {} byte shared-memory provider", size))) };
        }
        return std::unique_ptr<shared_memory_pool>{ new shared_memory_pool{
            std::make_unique<provider>(provider{ std::move(posix) }), size } };
    }

    std::optional<message_buffer> shared_memory_pool::try_allocate(const std::size_t size)
    {
        zenoh::BufLayoutAllocResult allocated = [&]
        {
            const std::scoped_lock lock{ mutex_ };
            // Reclaims released buffers and defragments when it must; never waits for a receiver
            return provider_->posix.alloc_gc_defrag(size);
        }();

        auto* const buffer = std::get_if<zenoh::ZShmMut>(&allocated);
        if (buffer == nullptr)
        {
            shared_memory_statistics().fell_back.fetch_add(1, std::memory_order_relaxed);
            return std::nullopt;
        }

        auto storage = std::make_unique<shared_memory_storage>(std::move(*buffer));
        const std::span<std::byte> bytes{ reinterpret_cast<std::byte*>(storage->buffer.data()), size };
        shared_memory_statistics().allocated.fetch_add(1, std::memory_order_relaxed);
        return message_buffer_access::make(std::move(storage), bytes);
    }

    bool is_shared_memory_payload(const zenoh::Bytes& payload) noexcept
    {
        return payload.as_shm().has_value();
    }
#else
    struct shared_memory_pool::provider
    {};

    result<std::unique_ptr<shared_memory_pool>> shared_memory_pool::create(const std::size_t)
    {
        return std::unexpected{ make_error(
            network_error_kind::shared_memory_unavailable,
            "the vendored zenoh-c was built without shared memory (Z_FEATURE_SHARED_MEMORY, Z_FEATURE_UNSTABLE_API)") };
    }

    std::optional<message_buffer> shared_memory_pool::try_allocate(std::size_t)
    {
        return std::nullopt;
    }

    bool is_shared_memory_payload(const zenoh::Bytes&) noexcept
    {
        return false;
    }
#endif

    shared_memory_pool::shared_memory_pool(std::unique_ptr<provider> provider_in, const std::size_t size) noexcept :
        provider_{ std::move(provider_in) },
        size_{ size }
    {}

    shared_memory_pool::~shared_memory_pool() = default;
} // namespace avis::network::detail
