#ifndef AVIS_NETWORK_DECLARATIONS_H
#define AVIS_NETWORK_DECLARATIONS_H

// Private: the states behind publisher, subscriber, queryable, incoming_query, liveliness_token and liveliness_watch

#include "avis/network/declaration.h"
#include "avis/network/liveliness.h"
#include "avis/network/publisher.h"
#include "avis/network/queryable.h"
#include "avis/network/subscriber.h"

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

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

    struct queryable_state : declaration_state<zenoh::Queryable<void>>
    {
        query_handler handler;
    };

    // One received query, held by an incoming_query: a shallow clone of Zenoh's query (Zenoh finishes the query when
    // the last clone is dropped) and its payload as one span
    struct incoming_query_state
    {
        explicit incoming_query_state(zenoh::Query query_in, std::string queryable_key_in);

        zenoh::Query query;
        std::string key;
        std::string queryable_key;
        std::vector<std::byte> gathered; // the payload when it arrived in fragments
        std::span<const std::byte> payload;
    };

    struct incoming_query_access
    {
        static incoming_query make(std::unique_ptr<incoming_query_state> state) noexcept
        {
            return incoming_query{ std::move(state) };
        }
    };

    struct liveliness_token_state : declaration_state<zenoh::LivelinessToken>
    {};

    struct liveliness_watch_state : declaration_state<zenoh::Subscriber<void>>
    {
        liveliness_handler handler;
    };
} // namespace avis::network::detail

#endif
