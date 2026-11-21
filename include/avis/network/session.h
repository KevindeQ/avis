#ifndef AVIS_NETWORK_SESSION_H
#define AVIS_NETWORK_SESSION_H

// A Zenoh session (docs/design/02-communication.md §1, §2). Applications never see Zenoh types: the session holds its
// zenoh-cpp objects in a private state. Publishers, subscribers, queryables and liveliness (task 13.3), allocate
// (13.3) and query (13.4) are declared on it.
//
// Threads: open, connect, close and the queries may be called from any thread, and concurrently. Handlers of
// declarations run on Zenoh's threads; a handler must never close its own session (debug builds check it, and the
// close is refused).

#include "avis/error.h"
#include "avis/network/session_configuration.h"

#include <chrono>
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
