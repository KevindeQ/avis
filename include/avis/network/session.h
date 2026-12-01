#ifndef AVIS_NETWORK_SESSION_H
#define AVIS_NETWORK_SESSION_H

// A Zenoh session (docs/design/02-communication.md §1, §2). Applications never see Zenoh types: the session holds its
// zenoh-cpp objects in a private state. Publishers, subscribers and liveliness (task 13.3), queryables and query
// (13.4) are declared on it. Declarations hold no reference to the session object: they may outlive it, and stop
// working (undeclared) when it closes.
//
// Threads: open, connect, close and the queries may be called from any thread, and concurrently. Handlers of
// declarations run on Zenoh's threads; a handler must never close its own session (debug builds check it, and the
// close is refused).

#include "avis/error.h"
#include "avis/network/liveliness.h"
#include "avis/network/message_buffer.h"
#include "avis/network/publisher.h"
#include "avis/network/query.h"
#include "avis/network/queryable.h"
#include "avis/network/session_configuration.h"
#include "avis/network/subscriber.h"

#include <chrono>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::network
{
    namespace detail
    {
        struct session_state;
        struct session_access; // the network layer's own access to a session's state, and white-box tests
    } // namespace detail

    class session
    {
    public:
        // Opens a session with the configuration. network_error_kind::invalid_configuration when Zenoh rejects a
        // value, session_open_failed when Zenoh can't open it (an endpoint it can't listen on or resolve), both with
        // Zenoh's reason.
        static result<session> open(const session_configuration& configuration);

        session(session&& other) noexcept;
        session& operator=(session&& other) noexcept;
        session(const session&) = delete;
        session& operator=(const session&) = delete;

        // Closes the session if it's still open
        ~session();

        // False after close() and for a moved-from session
        bool is_open() const noexcept;

        // Waits until this session has a link to one of a node's locators (a scouted_node's list, task 13.5), for at
        // most timeout. Zenoh 1.x can't add endpoints to an open session, so the link itself comes from the session's
        // own scouting (autoconnect) or its configured connect endpoints; connect confirms it. An empty list succeeds
        // at once. network_error_kind::connect_failed when no link appears in time, declaration_failed when the
        // session is closed.
        result<void> connect(
            std::span<const std::string> locators, std::chrono::milliseconds timeout = std::chrono::seconds{ 5 });

        // Declarations on a key expression (02 §3). network_error_kind::invalid_key_expression when Zenoh rejects
        // the key, declaration_failed when Zenoh refuses the declaration or the session is closed.
        result<publisher> declare_publisher(std::string_view key, publisher_options options = {});
        result<subscriber> declare_subscriber(std::string_view key, message_handler handler);
        result<queryable> declare_queryable(std::string_view key, query_handler handler);
        result<liveliness_token> declare_liveliness(std::string_view key);
        // Reports the tokens matching key_pattern that already exist, then each change
        result<liveliness_watch> watch_liveliness(std::string_view key_pattern, liveliness_handler handler);

        // A writable payload of size bytes for publisher's next put: in Zenoh shared memory when the publisher has
        // shared_memory and the session has shared_memory.enabled, on the heap otherwise (also when the pool is full).
        // The caller can't tell the difference (02 §2.1, D-235). declaration_failed when the session or the publisher
        // is gone.
        result<message_buffer> allocate(const publisher& publisher, std::size_t size);

        // A writable payload of size bytes for a query's reply: in Zenoh shared memory when the session has
        // shared_memory.enabled, on the heap otherwise. For bulk replies only: the pool is the samples' too.
        // declaration_failed when the session is closed.
        result<message_buffer> allocate_reply(std::size_t size);

        // A request on key with payload, answered by a queryable (query.h has the completions). The completion is
        // posted to the runtime's IO context, or to `context`. Nothing is sent until the sender starts; the sender
        // keeps what it needs of the session, so it may outlive this object (it then fails with declaration_failed
        // once the session is closed). The timeout counts from the start.
        query_sender query(std::string_view key, message_buffer payload, std::chrono::milliseconds timeout) const;
        query_sender query(
            io::io_context& context,
            std::string_view key,
            message_buffer payload,
            std::chrono::milliseconds timeout) const;

        // The same request to every queryable that matches key, for every reply with its replier's Zenoh id (the
        // Workbench's describe, 02 §2)
        query_all_sender
            query_all(std::string_view key, message_buffer payload, std::chrono::milliseconds timeout) const;
        query_all_sender query_all(
            io::io_context& context,
            std::string_view key,
            message_buffer payload,
            std::chrono::milliseconds timeout) const;

        // This session's Zenoh id as Zenoh prints it: up to 32 lowercase hex characters. Empty when closed.
        std::string zenoh_id() const;

        // The Zenoh ids of the peers and routers this session has a transport to. Empty when closed.
        std::vector<std::string> connected_nodes() const;

        // Whether the node with this Zenoh id runs on this machine: one of its links is local (a loopback address, the
        // same address at both ends, or a local-only protocol such as a Unix socket). False when there's no link to
        // it. The World uses it to choose between raw and QOI images (02a §5.4).
        bool is_local_peer(std::string_view zenoh_id) const;

        // The configuration the session was opened with
        const session_configuration& configuration() const noexcept;

        // Undeclares everything still declared on the session, after running handlers have finished, then closes it.
        // Idempotent. Refused (with a failed check) from one of this session's own handlers.
        void close();

    private:
        friend struct detail::session_access;

        explicit session(std::shared_ptr<detail::session_state> state) noexcept;

        // Shared with the declarations made on it (13.3, 13.4), so they can tell when the session has closed
        std::shared_ptr<detail::session_state> state_;
    };
} // namespace avis::network

#endif
