#ifndef AVIS_NETWORK_QUERYABLE_H
#define AVIS_NETWORK_QUERYABLE_H

// A queryable on a key expression, and the queries it receives (docs/design/02-communication.md §1, §3, §7.1).
// Declared with session::declare_queryable; the other side is session::query (query.h).
//
// The handler runs on a Zenoh thread, one call at a time, with the query by value. It may answer at once, or move the
// query out (to a service thread, a queue) and answer later: the held retry of 02 §7.1 and 02a §3.5, and requests
// deferred while a step runs. A handler that blocks stalls the Zenoh thread. Exceptions from the handler are caught
// and logged; the query is then dropped (no reply).
//
// Move-only. Destroying the queryable (or closing its session) waits for a running handler call to finish, and no call
// starts afterwards. Queries already handed out stay answerable until their session closes.

#include "avis/error.h"
#include "avis/network/message_buffer.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>

namespace avis::network
{
    namespace detail
    {
        struct incoming_query_state;
        struct incoming_query_access;
        struct queryable_state;
    } // namespace detail

    // One query received by a queryable. Move-only and not thread-safe: one owner at a time. The querier completes with
    // the first reply; replies after the first are sent but ignored by session::query. Destroying a query without a
    // reply finishes it with none, and the querier gets network_error_kind::no_reply.
    class incoming_query
    {
    public:
        incoming_query(incoming_query&& other) noexcept;
        incoming_query& operator=(incoming_query&& other) noexcept;
        incoming_query(const incoming_query&) = delete;
        incoming_query& operator=(const incoming_query&) = delete;
        ~incoming_query();

        // The key expression the querier asked for, for example "avis/world/world-0/rpc/describe". Empty when moved
        // from.
        const std::string& key() const noexcept;

        // The query's payload (the request), valid as long as this query. Empty when the query has none.
        std::span<const std::byte> payload() const noexcept;

        // Answers with payload, or with an error reply (the querier's network_error_kind::query_failed). The reply's
        // key is the query's key, or the queryable's when the query's has wildcards. network_error_kind::publish_failed
        // when Zenoh refuses the reply (its session closed), declaration_failed for a moved-from query.
        result<void> reply(message_buffer payload);
        result<void> reply_error(message_buffer payload);

        // False for a moved-from query
        bool is_valid() const noexcept;

    private:
        friend struct detail::incoming_query_access;

        explicit incoming_query(std::unique_ptr<detail::incoming_query_state> state) noexcept;

        std::unique_ptr<detail::incoming_query_state> state_;
    };

    using query_handler = std::move_only_function<void(incoming_query query)>;

    class queryable
    {
    public:
        queryable(queryable&& other) noexcept;
        queryable& operator=(queryable&& other) noexcept;
        queryable(const queryable&) = delete;
        queryable& operator=(const queryable&) = delete;
        ~queryable();

        // The key expression as Zenoh canonised it
        const std::string& key() const noexcept;

        // False once undeclared (destroyed, moved from, or its session closed)
        bool is_declared() const noexcept;

    private:
        friend class session;

        explicit queryable(std::shared_ptr<detail::queryable_state> state) noexcept;
        void undeclare() noexcept;

        std::shared_ptr<detail::queryable_state> state_;
    };
} // namespace avis::network

#endif
