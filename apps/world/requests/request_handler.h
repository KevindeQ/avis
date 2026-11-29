#ifndef AVIS_WORLD_REQUESTS_REQUEST_HANDLER_H
#define AVIS_WORLD_REQUESTS_REQUEST_HANDLER_H

// One request kind (docs/design/05-world.md §2.2, 02a §6): from a framed request, or a key, to the reply's frame. A new
// request is a new handler. message_handler is the base of the ones with a request and a reply message.
//
// Threads: the request threads, several at a time unless a lane says otherwise; lane() is also called from the thread
// that submits the request.

#include "world/requests/run_access.h"

#include "avis/error.h"
#include "avis/network/framing.h"
#include "avis/network/message_buffer.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/world_host/world_services.h"

#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace avis::world
{
    struct request
    {
        std::string_view key;
        std::span<const std::byte> payload;
    };

    // Requests of one lane run one at a time, the waiting one with the lowest (step, index) first
    struct request_lane
    {
        std::string name;
        std::uint64_t step = 0;
        std::uint32_t index = 0;

        std::pair<std::uint64_t, std::uint32_t> order() const noexcept
        {
            return { step, index };
        }
    };

    class request_handler
    {
    public:
        virtual ~request_handler() = default;

        virtual std::string_view name() const noexcept = 0;

        // None: in parallel with every other request
        virtual std::optional<request_lane> lane(const request& /*raw*/) const
        {
            return std::nullopt;
        }

        // Who asks and when; none for a fetch by key, a capture, or a request that doesn't decode
        virtual std::optional<network::protocol::world_host::request_prefix> prefix(const request& /*raw*/) const
        {
            return std::nullopt;
        }

        // The reply's frame; an error is an error reply
        virtual result<network::message_buffer> answer(const request& raw) = 0;

        // The reply when answer threw
        virtual result<network::message_buffer> internal_error(std::string_view what) = 0;
    };

    inline network::protocol::diagnostic request_diagnostic(
        std::string path,
        std::string message,
        const network::protocol::severity severity = network::protocol::severity::error)
    {
        return { .severity = severity, .path = std::move(path), .message = std::move(message) };
    }

    // A reply with nothing but a status and why
    template<typename Reply>
    Reply declined(const network::protocol::world_host::request_status status, std::string path, std::string message)
    {
        Reply reply;
        reply.status = status;
        reply.diagnostics.push_back(request_diagnostic(std::move(path), std::move(message)));
        return reply;
    }

    template<network::framed_message Request, network::framed_message Reply>
    class message_handler : public request_handler
    {
    public:
        using request_type = Request;
        using reply_type = Reply;

        virtual Reply reply_to(const Request& request) = 0;

        virtual std::optional<request_lane> lane_of(const Request& /*request*/) const
        {
            return std::nullopt;
        }

        // Whether the answer is worth a privileged_use marker (privilege_gate.h)
        virtual bool gave_something(const Reply& /*reply*/) const
        {
            return true;
        }

        std::optional<request_lane> lane(const request& raw) const final
        {
            const auto decoded = network::decode_message<Request>(raw.payload);
            return decoded ? lane_of(decoded->second) : std::nullopt;
        }

        std::optional<network::protocol::world_host::request_prefix> prefix(const request& raw) const final
        {
            if constexpr (requires(const Request& r) { r.prefix; })
            {
                if (auto decoded = network::decode_message<Request>(raw.payload))
                {
                    return std::move(decoded->second.prefix);
                }
            }
            return std::nullopt;
        }

        result<network::message_buffer> answer(const request& raw) final
        {
            const auto decoded = network::decode_message<Request>(raw.payload);
            return network::encode_message(
                0,
                decoded ? reply_to(decoded->second) :
                          declined<Reply>(
                              network::protocol::world_host::request_status::invalid_request,
                              {},
                              std::format("the request doesn't decode: {}", decoded.error().message)));
        }

        result<network::message_buffer> internal_error(const std::string_view what) final
        {
            return network::encode_message(
                0,
                declined<Reply>(
                    network::protocol::world_host::request_status::failed,
                    {},
                    std::format("internal_error: {}", what)));
        }
    };

    // The host a request names, in the run that's loaded
    struct requester
    {
        std::shared_ptr<const run_view> view;
        std::size_t host = 0;

        const run_host& loaded_host() const noexcept
        {
            return view->run->hosts[host];
        }
    };

    // nullopt, with `reply` declined, without a run or for a host the run doesn't have
    template<typename Reply>
    std::optional<requester> requester_of(
        const run_access& access, const network::protocol::world_host::request_prefix& prefix, Reply& reply)
    {
        using network::protocol::world_host::request_status;
        auto view = access.view();
        if (!view)
        {
            reply = declined<Reply>(request_status::invalid_request, {}, "no run is loaded");
            return std::nullopt;
        }
        const auto host = view->find(prefix.host_id);
        if (!host)
        {
            reply = declined<Reply>(
                request_status::invalid_request,
                "prefix.host_id",
                std::format("the run doesn't have the host '{}'", prefix.host_id));
            return std::nullopt;
        }
        return requester{ .view = std::move(view), .host = *host };
    }
} // namespace avis::world

#endif
