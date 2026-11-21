#ifndef AVIS_NETWORK_SUBSCRIBER_H
#define AVIS_NETWORK_SUBSCRIBER_H

// A subscriber on a key expression (docs/design/02-communication.md §1). Declared with session::declare_subscriber.
//
// The handler runs on a Zenoh thread, one call at a time, with the sample's key and payload. The view is valid only
// during the call: copy what you keep (message_buffer::copy_of) and post the work elsewhere; a handler that blocks
// stalls the Zenoh thread. A payload in one piece (a shared-memory sample, a small message) is read in place; one
// that arrived in fragments is gathered into one buffer first. Exceptions from the handler are caught and logged.
//
// Move-only. Destroying the subscriber (or closing its session) waits for a running handler call to finish, and no
// call starts afterwards. A handler may destroy its own subscriber; then the wait skips that call.

#include "avis/network/message_buffer.h"

#include <functional>
#include <memory>
#include <string>

namespace avis::network
{
    namespace detail
    {
        struct subscriber_state;
    } // namespace detail

    using message_handler = std::move_only_function<void(message_view sample)>;

    class subscriber
    {
    public:
        subscriber(subscriber&& other) noexcept;
        subscriber& operator=(subscriber&& other) noexcept;
        subscriber(const subscriber&) = delete;
        subscriber& operator=(const subscriber&) = delete;
        ~subscriber();

        // The key expression as Zenoh canonised it
        const std::string& key() const noexcept;

        // False once undeclared (destroyed, moved from, or its session closed)
        bool is_declared() const noexcept;

    private:
        friend class session;

        explicit subscriber(std::shared_ptr<detail::subscriber_state> state) noexcept;
        void undeclare() noexcept;

        std::shared_ptr<detail::subscriber_state> state_;
    };
} // namespace avis::network

#endif
