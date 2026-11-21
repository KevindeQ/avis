#ifndef AVIS_NETWORK_SESSION_STATE_H
#define AVIS_NETWORK_SESSION_STATE_H

// Private: what a network::session holds, shared with the declarations made on it. The declarations of tasks
// 13.3–13.4 register an undeclare function here, so close() can undeclare whatever is still declared, and run their
// handlers inside a handler_scope, so close() can refuse to run from one of them.

#include "avis/network/session.h"
#include "avis/network/session_configuration.h"
#include "avis/network/shared_memory.h"
#include "avis/network/zenoh_glue.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>

namespace avis::network::detail
{
    struct session_state
    {
        session_state(
            session_configuration configuration_in,
            zenoh::Session session_in,
            std::unique_ptr<shared_memory_pool> shared_memory_in) :
            configuration{ std::move(configuration_in) },
            session{ std::move(session_in) },
            shared_memory{ std::move(shared_memory_in) }
        {}

        const session_configuration configuration;
        zenoh::Session session;
        // With shared_memory.enabled: the pool allocate() takes shared_memory publishers' buffers from (task 13.6)
        const std::unique_ptr<shared_memory_pool> shared_memory;

        mutable std::mutex mutex; // guards closed, declarations and next_declaration
        bool closed = false;
        std::map<std::uint64_t, std::move_only_function<void()>> declarations;
        std::uint64_t next_declaration = 1;
    };

    // A session's state, for the declarations of 13.3–13.4 and white-box tests. Null for a moved-from session.
    struct session_access
    {
        static const std::shared_ptr<session_state>& state(const network::session& session) noexcept
        {
            return session.state_;
        }
    };

    // Registers an undeclare function that close() calls if the declaration is still registered then. Returns its
    // id, or nullopt when the session has already closed (the caller then undeclares and fails).
    std::optional<std::uint64_t> register_declaration(session_state& state, std::move_only_function<void()> undeclare);

    // Removes a registration without calling it: the declaration undeclares itself. True when it was still
    // registered; false when close() has taken it (and has called or is calling it).
    bool unregister_declaration(session_state& state, std::uint64_t id);

    // Marks the current thread as running a handler of a session's declaration, for the close() check
    class handler_scope
    {
    public:
        explicit handler_scope(const session_state& state) noexcept;
        ~handler_scope();

        handler_scope(const handler_scope&) = delete;
        handler_scope& operator=(const handler_scope&) = delete;

        // Whether the current thread is inside a handler of this session, at any depth
        static bool inside(const session_state& state) noexcept;

    private:
        const session_state* state_;
        const handler_scope* previous_;
    };
} // namespace avis::network::detail

#endif
