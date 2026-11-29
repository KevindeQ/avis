#ifndef AVIS_WORLD_REQUESTS_PRIVILEGE_GATE_H
#define AVIS_WORLD_REQUESTS_PRIVILEGE_GATE_H

// The privilege policy, in one place (docs/design/05-world.md §2.2, 02a §6.1, D-236): a decorator around a privileged
// request's handler. A request the host's setup switched off is refused with a diagnostic; an answered one that gave
// something is marked as used in the step (request_journal.h).
//
// Threads: as the handler's.

#include "world/requests/request_handler.h"
#include "world/requests/request_journal.h"

#include "avis/network/protocol/world_host/registration.h"

#include <format>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

namespace avis::world
{
    template<typename Request, typename Reply>
    class privilege_gate final : public message_handler<Request, Reply>
    {
    public:
        using privileged_switch = bool network::protocol::world_host::privileged_switches::*;

        privilege_gate(
            std::unique_ptr<message_handler<Request, Reply>> handler,
            const privileged_switch allowed,
            const run_access& access,
            request_journal& journal) noexcept :
            handler_{ std::move(handler) },
            allowed_{ allowed },
            access_{ access },
            journal_{ journal }
        {}

        std::string_view name() const noexcept override
        {
            return handler_->name();
        }

        std::optional<request_lane> lane_of(const Request& request) const override
        {
            return handler_->lane_of(request);
        }

        Reply reply_to(const Request& request) override
        {
            using network::protocol::world_host::request_status;
            Reply reply;
            const auto who = requester_of(access_, request.prefix, reply);
            if (!who)
            {
                return reply;
            }
            const auto& vehicle = who->view->vehicles[who->host];
            if (!vehicle)
            {
                return declined<Reply>(
                    request_status::invalid_request,
                    "prefix.host_id",
                    std::format("the host '{}' hasn't registered its vehicle", request.prefix.host_id));
            }
            if (!((*vehicle).privileged.*allowed_))
            {
                return declined<Reply>(
                    request_status::refused,
                    {},
                    std::format("the host setup of '{}' switches {} off", request.prefix.host_id, name()));
            }
            reply = handler_->reply_to(request);
            if (reply.status == request_status::ok && handler_->gave_something(reply))
            {
                journal_.use(
                    who->view->run.get(), who->host, request.prefix.host_id, who->loaded_host().vehicle, name());
            }
            return reply;
        }

    private:
        std::unique_ptr<message_handler<Request, Reply>> handler_;
        privileged_switch allowed_;
        const run_access& access_;
        request_journal& journal_;
    };
} // namespace avis::world

#endif
