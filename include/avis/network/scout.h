#ifndef AVIS_NETWORK_SCOUT_H
#define AVIS_NETWORK_SCOUT_H

// Multicast scouting (docs/design/02-communication.md §1, §2; docs/tasks/13-network.md §13.5). The Workbench scouts
// when the user opens Connect or presses Refresh; Worlds and hosts answer (scouting.multicast.enabled) but connect to
// nobody (autoconnect: []). A scouted node's locators go to session::connect, and `describe` then tells which nodes
// are Avis Worlds and hosts (02 §5.2, §5.3).
//
// scout(configuration, timeout) collects every hello heard within timeout, one entry per Zenoh id (the locators of
// repeated hellos merged), sorted by Zenoh id, and completes with:
//   set_value(std::vector<scouted_node>)  possibly empty: nothing answered
//   set_error(avis::error)                network_error_kind::invalid_configuration when Zenoh rejects the
//                                         configuration or can't scout with it (multicast unavailable)
//   set_stopped()                         a stop request or the IO context stopping, without waiting for the timeout
// Completions are posted to the IO context, except a configuration Zenoh rejects at start, which completes inline.
// Sessions of this process that answer scouting are found too.
//
// Zenoh's scouting blocks for its whole timeout, so each scout runs on a short-lived thread of its own; a stopped
// scout's thread finishes when its timeout ends, and its hellos are ignored.

#include "avis/detail/receiver_stop_callback.h"
#include "avis/error.h"
#include "avis/network/detail/completion_target.h"
#include "avis/network/session_configuration.h"
#include "avis/sender_of.h"

#include <stdexec/execution.hpp>

#include <chrono>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::io
{
    class io_context;
} // namespace avis::io

namespace avis::network
{
    // What a scouted Zenoh node is
    enum class node_kind : std::uint8_t
    {
        peer,
        router,
        client
    };

    std::string_view to_string(node_kind kind) noexcept;

    // One node that answered scouting
    struct scouted_node
    {
        std::string zenoh_id; // as session::zenoh_id prints it
        node_kind kind = node_kind::peer;
        std::vector<std::string> locators; // where it listens, for example "tcp/192.168.1.20:7447"

        friend bool operator==(const scouted_node&, const scouted_node&) = default;
    };

    class scout_sender;

    namespace detail
    {
        // The shared part of one scout. Defined in lib/avis/network/scout.cpp.
        struct scout_core;

        // Non-template part of a scout operation
        class scout_operation : public completion_target<std::vector<scouted_node>>
        {
        protected:
            scout_operation() noexcept;
            ~scout_operation();

            // Builds Zenoh's configuration and registers with the IO context. Returns false when it has already
            // completed (inline). Then the caller installs its stop callback and calls submit().
            bool prepare(
                const session_configuration& configuration,
                io::io_context& context,
                std::chrono::milliseconds timeout) noexcept;

            // Starts the scouting thread. The operation may complete (and be destroyed) before submit() returns.
            void submit() noexcept;

            // From the stop callback, on any thread
            void request_cancel() noexcept;

        private:
            std::shared_ptr<scout_core> core_;
        };

        template<class Receiver>
        class scout_operation_state final : public scout_operation
        {
        public:
            using operation_state_concept = stdexec::operation_state_tag;

            scout_operation_state(
                Receiver receiver,
                session_configuration configuration,
                io::io_context* const context,
                const std::chrono::milliseconds timeout) :
                receiver_{ std::move(receiver) },
                configuration_{ std::move(configuration) },
                context_{ context },
                timeout_{ timeout }
            {}

            void start() & noexcept
            {
                if (stop_callback::stop_requested(receiver_))
                {
                    stdexec::set_stopped(std::move(receiver_));
                    return;
                }
                if (!prepare(configuration_, *context_, timeout_))
                {
                    return;
                }
                stop_callback_.install(receiver_, stop_function{ this });
                submit();
            }

            void complete(result<std::vector<scouted_node>> outcome) noexcept override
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
                scout_operation_state* self;

                void operator()() const noexcept
                {
                    self->request_cancel();
                }
            };

            using stop_callback = avis::detail::receiver_stop_callback<Receiver, stop_function>;

            Receiver receiver_;
            session_configuration configuration_;
            io::io_context* context_;
            std::chrono::milliseconds timeout_;
            stop_callback stop_callback_;
        };
    } // namespace detail

    // The sender returned by scout. Nothing is sent until it starts.
    class scout_sender
    {
    public:
        using sender_concept = stdexec::sender_tag;
        using completion_signatures = avis::completions<std::vector<scouted_node>>;

        template<stdexec::receiver Receiver>
        auto connect(Receiver receiver) && -> detail::scout_operation_state<Receiver>
        {
            return { std::move(receiver), std::move(configuration_), context_, timeout_ };
        }

    private:
        friend scout_sender scout(
            io::io_context& context,
            const session_configuration& configuration,
            std::optional<std::chrono::milliseconds> timeout);

        scout_sender(
            session_configuration configuration, io::io_context& context, const std::chrono::milliseconds timeout) :
            configuration_{ std::move(configuration) },
            context_{ &context },
            timeout_{ timeout }
        {}

        session_configuration configuration_;
        io::io_context* context_;
        std::chrono::milliseconds timeout_;
    };

    static_assert(avis::sender_of<scout_sender, std::vector<scouted_node>>);

    // Scouts with configuration's multicast settings (address, interface) for timeout, by default
    // configuration.scouting.timeout (1 s). The completion is posted to the runtime's IO context, or to `context`.
    scout_sender scout(
        const session_configuration& configuration, std::optional<std::chrono::milliseconds> timeout = std::nullopt);
    scout_sender scout(
        io::io_context& context,
        const session_configuration& configuration,
        std::optional<std::chrono::milliseconds> timeout = std::nullopt);
} // namespace avis::network

// Formats a node kind by name, for example "peer"
template<>
struct std::formatter<avis::network::node_kind> : std::formatter<std::string_view>
{
    template<typename FormatContext>
    auto format(const avis::network::node_kind kind, FormatContext& context) const
    {
        return std::formatter<std::string_view>::format(avis::network::to_string(kind), context);
    }
};

#endif
