#ifndef AVIS_NETWORK_QUERY_H
#define AVIS_NETWORK_QUERY_H

// session::query's and session::query_all's senders (docs/design/02-communication.md §1, §3; docs/tasks/13-network.md
// §13.4, conventions; 12-workbench.md §12.18).
//
// query is a Zenoh get on a key with a payload. It completes with:
//   set_value(message_buffer)  the first reply's payload (copied out of Zenoh)
//   set_error(avis::error)     network_error_kind::query_timeout (no reply in time), query_failed (an error reply),
//                              no_reply (the query finished without a reply: no queryable, or one that dropped it),
//                              invalid_key_expression, declaration_failed (the session is closed)
//   set_stopped()              a stop request, or the IO context stopping; the Zenoh get is cancelled and a late reply
//                              is ignored
// query_all is the same get for a key expression that several queryables match, the Workbench's describe. It completes
// with:
//   set_value(std::vector<query_reply>)  every reply, in arrival order, once every queryable has finished; those that
//                                        came within the timeout otherwise. Possibly empty. Error replies are logged
//                                        and left out.
//   set_error(avis::error)               query_failed when Zenoh refuses the get, invalid_key_expression,
//                                        declaration_failed
//   set_stopped()                        as query
// Every completion is posted to the IO context the query was made with, except failures found when it starts (a bad
// key, a closed session), which complete inline. Bulk replies (tiles, assets, captures; 02 §4) take the same path: one
// Zenoh reply, which Zenoh fragments.
//
// Free of Zenoh and asio: the operation's state lives in lib/avis/network/query.cpp.

#include "avis/detail/receiver_stop_callback.h"
#include "avis/error.h"
#include "avis/network/detail/completion_target.h"
#include "avis/network/message_buffer.h"
#include "avis/sender_of.h"

#include <stdexec/execution.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace avis::io
{
    class io_context;
} // namespace avis::io

namespace avis::network
{
    class session;

    // One queryable's answer to query_all
    struct query_reply
    {
        std::string key; // the replying queryable's key
        std::string zenoh_id; // the replying session's, as session::zenoh_id prints it
        message_buffer payload;
    };

    namespace detail
    {
        struct session_state;

        // The shared part of one query: the Zenoh callbacks, the timer and the stop requests race to finish it, and the
        // first one posts the completion. Defined in lib/avis/network/query.cpp.
        struct query_core;
        struct query_all_core;

        // Non-template part of a query operation
        class query_operation : public completion_target<message_buffer>
        {
        protected:
            query_operation() noexcept;
            ~query_operation();

            // Checks the key and the session and registers the query with the IO context. Returns false when it has
            // already completed (inline). Then the caller installs its stop callback and calls submit().
            bool prepare(
                std::shared_ptr<session_state> session,
                io::io_context& context,
                const std::string& key,
                std::chrono::milliseconds timeout) noexcept;

            // Sends the get and starts the timeout. The operation may complete (and be destroyed) before submit()
            // returns, so the caller must not touch it afterwards.
            void submit(message_buffer payload) noexcept;

            // From the stop callback, on any thread
            void request_cancel() noexcept;

        private:
            std::shared_ptr<query_core> core_;
            std::shared_ptr<session_state> session_; // from prepare() to submit()
        };

        // The same for query_all
        class query_all_operation : public completion_target<std::vector<query_reply>>
        {
        protected:
            query_all_operation() noexcept;
            ~query_all_operation();

            bool prepare(
                std::shared_ptr<session_state> session,
                io::io_context& context,
                const std::string& key,
                std::chrono::milliseconds timeout) noexcept;
            void submit(message_buffer payload) noexcept;
            void request_cancel() noexcept;

        private:
            std::shared_ptr<query_all_core> core_;
            std::shared_ptr<session_state> session_; // from prepare() to submit()
        };

        template<class Operation, typename Value, class Receiver>
        class query_operation_state final : public Operation
        {
        public:
            using operation_state_concept = stdexec::operation_state_tag;

            query_operation_state(
                Receiver receiver,
                std::shared_ptr<session_state> session,
                io::io_context* const context,
                std::string key,
                message_buffer payload,
                const std::chrono::milliseconds timeout) :
                receiver_{ std::move(receiver) },
                session_{ std::move(session) },
                context_{ context },
                key_{ std::move(key) },
                payload_{ std::move(payload) },
                timeout_{ timeout }
            {}

            void start() & noexcept
            {
                if (stop_callback::stop_requested(receiver_))
                {
                    stdexec::set_stopped(std::move(receiver_));
                    return;
                }
                if (!this->prepare(std::move(session_), *context_, key_, timeout_))
                {
                    return;
                }
                stop_callback_.install(receiver_, stop_function{ this });
                this->submit(std::move(payload_));
            }

            void complete(result<Value> outcome) noexcept override
            {
                stop_callback_.reset();
                if (outcome)
                {
                    stdexec::set_value(std::move(receiver_), std::move(*outcome));
                }
                else
                {
                    stdexec::set_error(std::move(receiver_), std::move(outcome.error()));
                }
            }

            void complete_stopped() noexcept override
            {
                stop_callback_.reset();
                stdexec::set_stopped(std::move(receiver_));
            }

        private:
            struct stop_function
            {
                query_operation_state* self;

                void operator()() const noexcept
                {
                    self->cancel();
                }
            };

            void cancel() noexcept
            {
                this->request_cancel();
            }

            using stop_callback = avis::detail::receiver_stop_callback<Receiver, stop_function>;

            Receiver receiver_;
            std::shared_ptr<session_state> session_;
            io::io_context* context_;
            std::string key_;
            message_buffer payload_;
            std::chrono::milliseconds timeout_;
            stop_callback stop_callback_;
        };
    } // namespace detail

    // The sender returned by session::query (query_sender) and session::query_all (query_all_sender). Move-only (it
    // owns the request's payload); nothing is sent until it starts.
    template<class Operation, typename Value>
    class basic_query_sender
    {
    public:
        using sender_concept = stdexec::sender_tag;
        using completion_signatures = avis::completions<Value>;

        template<stdexec::receiver Receiver>
        auto connect(Receiver receiver) && -> detail::query_operation_state<Operation, Value, Receiver>
        {
            return {
                std::move(receiver), std::move(session_), context_, std::move(key_), std::move(payload_), timeout_
            };
        }

    private:
        friend class session;

        basic_query_sender(
            std::shared_ptr<detail::session_state> session,
            io::io_context& context,
            std::string key,
            message_buffer payload,
            const std::chrono::milliseconds timeout) noexcept :
            session_{ std::move(session) },
            context_{ &context },
            key_{ std::move(key) },
            payload_{ std::move(payload) },
            timeout_{ timeout }
        {}

        std::shared_ptr<detail::session_state> session_;
        io::io_context* context_;
        std::string key_;
        message_buffer payload_;
        std::chrono::milliseconds timeout_;
    };

    using query_sender = basic_query_sender<detail::query_operation, message_buffer>;
    using query_all_sender = basic_query_sender<detail::query_all_operation, std::vector<query_reply>>;

    static_assert(avis::sender_of<query_sender, message_buffer>);
    static_assert(avis::sender_of<query_all_sender, std::vector<query_reply>>);
} // namespace avis::network

#endif
