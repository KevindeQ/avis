#ifndef AVIS_NETWORK_SHARED_MEMORY_H
#define AVIS_NETWORK_SHARED_MEMORY_H

// Private: a session's shared-memory pool (docs/design/02-communication.md §2.1, docs/tasks/13-network.md §13.6).
//
// A session with shared_memory.enabled reserves one Zenoh POSIX shared-memory provider of provider_size bytes when it
// opens; session::allocate takes shared_memory publishers' buffers from it. A local subscriber whose session has
// shared memory too maps the buffer instead of receiving a copy; a remote one gets the bytes over the network as
// usual. When the pool is full the buffer goes on the heap instead, without an error.

#include "avis/error.h"
#include "avis/network/message_buffer.h"
#include "avis/network/zenoh_glue.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

namespace avis::network::detail
{
    // Process-wide counters, for the spike's measurements and white-box tests
    struct shared_memory_counters
    {
        std::atomic<std::uint64_t> allocated{ 0 }; // buffers allocate() took from a pool
        std::atomic<std::uint64_t> fell_back{ 0 }; // shared-memory requests that went on the heap: the pool was full
        std::atomic<std::uint64_t> received{ 0 }; // samples a subscriber received in shared memory
    };

    shared_memory_counters& shared_memory_statistics() noexcept;

    class shared_memory_pool
    {
    public:
        // network_error_kind::shared_memory_unavailable when the vendored zenoh-c lacks the feature or Zenoh can't
        // create the provider, with Zenoh's reason
        static result<std::unique_ptr<shared_memory_pool>> create(std::size_t size);

        ~shared_memory_pool();
        shared_memory_pool(const shared_memory_pool&) = delete;
        shared_memory_pool& operator=(const shared_memory_pool&) = delete;

        // A buffer of size bytes (size > 0) in the pool, or nullopt when it doesn't fit even after Zenoh has reclaimed
        // the buffers every receiver has released. Callable from any thread.
        std::optional<message_buffer> try_allocate(std::size_t size);

        std::size_t size() const noexcept
        {
            return size_;
        }

    private:
        struct provider;

        shared_memory_pool(std::unique_ptr<provider> provider_in, std::size_t size) noexcept;

        std::unique_ptr<provider> provider_;
        std::size_t size_;
        std::mutex mutex_; // serialises allocations
    };

    // Whether a received payload is in shared memory (mapped, not copied)
    bool is_shared_memory_payload(const zenoh::Bytes& payload) noexcept;
} // namespace avis::network::detail

#endif
