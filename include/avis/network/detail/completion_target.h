#ifndef AVIS_NETWORK_DETAIL_COMPLETION_TARGET_H
#define AVIS_NETWORK_DETAIL_COMPLETION_TARGET_H

// The receiver-facing side of the network layer's sender operations (query, scout): the non-template part that the
// private completion core (lib/avis/network/posted_completion.h) completes. Free of Zenoh and asio.

#include "avis/error.h"

namespace avis::network::detail
{
    template<typename Value>
    class completion_target
    {
    public:
        // Called once: inline when the operation fails to start, or on an IO thread of the operation's context
        virtual void complete(result<Value> outcome) noexcept = 0;
        virtual void complete_stopped() noexcept = 0;

    protected:
        completion_target() noexcept = default;
        ~completion_target() = default;
        completion_target(const completion_target&) = delete;
        completion_target& operator=(const completion_target&) = delete;
    };
} // namespace avis::network::detail

#endif
