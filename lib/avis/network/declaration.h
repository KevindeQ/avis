#ifndef AVIS_NETWORK_DECLARATION_H
#define AVIS_NETWORK_DECLARATION_H

// Private: what the declarations of a session (publishers, subscribers, liveliness; queryables in 13.4) share.
//
// Each declaration keeps its Zenoh object in a declaration_state, registered with its session so session::close can
// undeclare it. shutdown() is idempotent and safe from both sides: the wrapper's destructor and the session's close.
// Declarations with a handler run it through a handler_gate: one call at a time, nothing after close(), and close()
// waits for a running call (unless it's called from that call).

#include "avis/log.h"
#include "avis/network/session_state.h"
#include "avis/network/zenoh_glue.h"
#include "avis/network/zenoh_log.h"

#include <condition_variable>
#include <cstdint>
#include <exception>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace avis::network::detail
{
    class handler_gate
    {
    public:
        // Calls handler unless the gate is closed, inside a handler_scope for the session (session::close's check)
        template<typename Handler>
        void run(const session_state* session, Handler&& handler) noexcept
        {
            {
                const std::scoped_lock lock{ mutex_ };
                if (closed_)
                {
                    return;
                }
                ++running_;
            }

            {
                const std::scoped_lock serial{ call_mutex_ };
                if (!is_closed())
                {
                    const scope_node node{ this, current_scope };
                    current_scope = &node;
                    try
                    {
                        if (session != nullptr)
                        {
                            const handler_scope scope{ *session };
                            std::forward<Handler>(handler)();
                        }
                        else
                        {
                            std::forward<Handler>(handler)();
                        }
                    }
                    catch (const std::exception& exception)
                    {
                        log::get("network")->error("a network handler threw: {}", exception.what());
                    }
                    catch (...)
                    {
                        log::get("network")->error("a network handler threw an unknown exception");
                    }
                    current_scope = node.previous;
                }
            }

            {
                const std::scoped_lock lock{ mutex_ };
                --running_;
            }
            idle_.notify_all();
        }

        // No call starts after this; waits for the running ones, except those of this thread (a handler that closes
        // its own declaration)
        // Returns whether it was called from one of this gate's own calls.
        bool close() noexcept
        {
            int own = 0;
            for (const scope_node* node = current_scope; node != nullptr; node = node->previous)
            {
                own += node->gate == this ? 1 : 0;
            }

            std::unique_lock lock{ mutex_ };
            closed_ = true;
            idle_.wait(lock, [&] { return running_ <= own; });
            return own > 0;
        }

        bool is_closed() const noexcept
        {
            const std::scoped_lock lock{ mutex_ };
            return closed_;
        }

    private:
        struct scope_node
        {
            const handler_gate* gate;
            const scope_node* previous;
        };

        static inline thread_local const scope_node* current_scope = nullptr;

        mutable std::mutex mutex_; // guards closed_ and running_
        std::condition_variable idle_;
        bool closed_ = false;
        int running_ = 0;
        std::mutex call_mutex_; // one handler call at a time
    };

    // A declared Zenoh object (zenoh::Publisher, zenoh::Subscriber<void>, zenoh::LivelinessToken) and its
    // registration with the session
    template<typename Object>
    struct declaration_state
    {
        std::string key;
        std::weak_ptr<session_state> session;
        const session_state* session_identity = nullptr; // for handler scopes; compared, never dereferenced after close
        std::uint64_t registration = 0;
        handler_gate gate;

        std::mutex mutex; // guards object
        std::optional<Object> object;

        bool is_declared() const noexcept
        {
            return !gate.is_closed();
        }

        // Undeclares once: closes the gate (waiting for a running handler), then undeclares the Zenoh object
        void shutdown() noexcept
        {
            const bool from_own_handler = gate.close();
            std::optional<Object> taken;
            {
                const std::scoped_lock lock{ mutex };
                taken.swap(object);
            }
            if (!taken)
            {
                return;
            }

            if (!from_own_handler)
            {
                undeclare(std::move(*taken), key);
                return;
            }

            // From inside its own callback Zenoh's undeclare would wait for that callback: a deadlock. The gate is
            // closed, so no handler runs again; the Zenoh object is undeclared on a short-lived thread once the
            // callback has returned.
            try
            {
                std::thread{
                    [object = std::move(*taken), name = key]() mutable { undeclare(std::move(object), name); }
                }.detach();
            }
            catch (const std::system_error& failure)
            {
                log::get("network")->error("undeclaring '{}' from its own handler failed: {}", key, failure.what());
            }
        }

    private:
        static void undeclare(Object object, const std::string& name) noexcept
        {
            const zenoh_error_capture capture;
            zenoh::ZResult status = Z_OK;
            std::move(object).undeclare(&status);
            if (status != Z_OK)
            {
                log::get("network")->warn("{}", capture.describe(std::format("undeclaring '{}' failed", name)));
            }
        }
    };

    // Registers a new declaration with its session, so close() undeclares it. When the session closed meanwhile,
    // undeclares it and returns false.
    template<typename State>
    bool register_with_session(session_state& session, const std::shared_ptr<State>& state)
    {
        const auto id = register_declaration(session, [state] { state->shutdown(); });
        if (!id)
        {
            state->shutdown();
            return false;
        }
        state->registration = *id;
        return true;
    }

    // The wrapper's side of an undeclare: removes the registration, then shuts down (waiting if close() is doing it)
    template<typename State>
    void undeclare_declaration(std::shared_ptr<State>& state) noexcept
    {
        if (!state)
        {
            return;
        }
        if (const auto session = state->session.lock())
        {
            unregister_declaration(*session, state->registration);
        }
        state->shutdown();
        state.reset();
    }

    // A Zenoh key expression, or network_error_kind::invalid_key_expression with Zenoh's reason
    result<zenoh::KeyExpr> make_key_expression(std::string_view key);

    // A sample's payload as one span: in place when it's one slice, gathered into `gathered` otherwise
    std::span<const std::byte> contiguous_payload(const zenoh::Bytes& payload, std::vector<std::byte>& gathered);
} // namespace avis::network::detail

#endif
