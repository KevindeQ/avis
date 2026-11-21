#ifndef AVIS_NETWORK_DECLARATIONS_H
#define AVIS_NETWORK_DECLARATIONS_H

// Private: the states behind publisher, subscriber, liveliness_token and liveliness_watch

#include "avis/network/declaration.h"
#include "avis/network/liveliness.h"
#include "avis/network/publisher.h"
#include "avis/network/subscriber.h"

namespace avis::network::detail
{
    struct publisher_state : declaration_state<zenoh::Publisher>
    {
        publisher_options options;
        bool session_shared_memory = false; // the session's shared_memory.enabled, for allocate
    };

    struct subscriber_state : declaration_state<zenoh::Subscriber<void>>
    {
        message_handler handler;
    };

    struct liveliness_token_state : declaration_state<zenoh::LivelinessToken>
    {};

    struct liveliness_watch_state : declaration_state<zenoh::Subscriber<void>>
    {
        liveliness_handler handler;
    };
} // namespace avis::network::detail

#endif
