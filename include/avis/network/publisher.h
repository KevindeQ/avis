#ifndef AVIS_NETWORK_PUBLISHER_H
#define AVIS_NETWORK_PUBLISHER_H

// A publisher on one key expression (docs/design/02-communication.md §1). Declared with session::declare_publisher;
// payloads come from session::allocate (shared memory when the publisher and the session have it, 02 §2.1) or any
// message_buffer. Move-only; undeclared on destruction, or when its session closes, after which put fails.

#include "avis/error.h"
#include "avis/network/message_buffer.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace avis::network
{
    namespace detail
    {
        struct publisher_state;
    } // namespace detail

    enum class reliability : std::uint8_t
    {
        best_effort, // may be lost, for best-effort status and telemetry (02 §5.11)
        reliable // retransmitted, in order
    };

    enum class congestion_control : std::uint8_t
    {
        drop, // drop the sample when the transmission queue is full; put never waits
        block // wait for room in the queue: back-pressure reaches the caller
    };

    struct publisher_options
    {
        avis::network::reliability reliability = reliability::reliable;
        congestion_control congestion = congestion_control::block;
        // Allocate payloads in Zenoh shared memory when the session has it enabled (02 §2.1, task 13.6)
        bool shared_memory = false;

        friend bool operator==(const publisher_options&, const publisher_options&) = default;
    };

    class publisher
    {
    public:
        publisher(publisher&& other) noexcept;
        publisher& operator=(publisher&& other) noexcept;
        publisher(const publisher&) = delete;
        publisher& operator=(const publisher&) = delete;
        ~publisher();

        // Sends one sample. With congestion_control::block it waits while the transmission queue is full; with drop
        // it never waits and Zenoh drops the sample instead. network_error_kind::publish_failed when Zenoh refuses
        // the put, declaration_failed after the publisher or its session is gone. Callable from any thread; puts on
        // one publisher are sent in call order.
        result<void> put(message_buffer payload);

        // The key expression as Zenoh canonised it
        const std::string& key() const noexcept;

        const publisher_options& options() const noexcept;

        // False once undeclared (destroyed, moved from, or its session closed)
        bool is_declared() const noexcept;

    private:
        friend class session;

        explicit publisher(std::shared_ptr<detail::publisher_state> state) noexcept;
        void undeclare() noexcept;

        std::shared_ptr<detail::publisher_state> state_;
    };
} // namespace avis::network

#endif
