#ifndef AVIS_DRIVER_HOST_WORLD_CONNECTION_H
#define AVIS_DRIVER_HOST_WORLD_CONNECTION_H

// Requests to the run's World (docs/design/02a-world-host-protocol.md §2): synchronous, on the step executor. A stop
// request, when the process shuts down, ends the one in progress.
//
// There's no inactivity timeout: a World that takes long is slow, not broken (02 §7.2). One whose process is gone ends
// the request (network_error_kind::no_reply), and the service unloads the run. The timeout is a backstop only.

#include "avis/error.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/message_buffer.h"
#include "avis/network/session.h"

#include <stdexec/execution.hpp>

#include <chrono>
#include <string>
#include <string_view>
#include <utility>

namespace avis::driver_host
{
    class world_connection
    {
    public:
        static constexpr std::chrono::milliseconds backstop = std::chrono::minutes{ 10 }; // like a load's (02 §5.5)

        // `session` outlives the connection
        world_connection(
            network::session& session,
            std::string session_id,
            std::string world_id,
            stdexec::inplace_stop_token stop = {}) :
            session_{ &session },
            session_id_{ std::move(session_id) },
            world_id_{ std::move(world_id) },
            stop_{ stop }
        {}

        // Sends a request and waits for its reply. Fails with the query's errors, the protocol's (a reply that doesn't
        // decode), or generic_error_kind::cancelled. Never on an IO thread or a parallel worker.
        template<network::framed_message Reply, network::framed_message Request>
        result<Reply> ask(const network::keys::world_method method, const Request& request) const
        {
            auto frame = network::encode_message(0, request);
            if (!frame)
            {
                return std::unexpected{ std::move(frame).error() };
            }
            const auto answered = send(method, std::move(*frame));
            if (!answered)
            {
                return std::unexpected{ answered.error() };
            }
            auto decoded = network::decode_message<Reply>(answered->span());
            if (!decoded)
            {
                return std::unexpected{ std::move(decoded).error() };
            }
            return std::move(decoded->second);
        }

        // The reply to a session-independent key of the World's (02a §7.2), which takes no request. Fails with the
        // query's errors or generic_error_kind::cancelled.
        result<network::message_buffer> fetch(std::string_view key) const;

        const std::string& world_id() const noexcept
        {
            return world_id_;
        }

    private:
        result<network::message_buffer> query(std::string_view key, network::message_buffer payload) const;
        result<network::message_buffer> send(network::keys::world_method method, network::message_buffer frame) const;

        network::session* session_;
        std::string session_id_;
        std::string world_id_;
        stdexec::inplace_stop_token stop_;
    };
} // namespace avis::driver_host

#endif
