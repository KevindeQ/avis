#include "avis/network/query.h"

#include "avis/io/detail/registered_operation.h"
#include "avis/io/io_context.h"
#include "avis/log.h"
#include "avis/network/declaration.h"
#include "avis/network/error.h"
#include "avis/network/message_buffer_storage.h"
#include "avis/network/posted_completion.h"
#include "avis/network/session_state.h"
#include "avis/network/zenoh_glue.h"
#include "avis/network/zenoh_log.h"

#include <asio/steady_timer.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <exception>
#include <format>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace avis::network::detail
{
    namespace
    {
        // Zenoh's own timeout for the get, after ours: a backstop that ends a get Zenoh would otherwise keep open
        constexpr std::chrono::milliseconds zenoh_timeout_margin{ 1000 };

        // An error reply's payload as text when it reads as text, its size otherwise
        std::string describe_error_payload(const std::span<const std::byte> payload)
        {
            constexpr std::size_t shown = 200;
            const bool printable = std::ranges::all_of(
                payload,
                [](const std::byte value)
                {
                    const auto character = static_cast<unsigned char>(value);
                    return std::isprint(character) != 0 || character == '\n' || character == '\t';
                });
            if (payload.empty())
            {
                return "an empty payload";
            }
            if (!printable)
            {
                return std::format("{} bytes", payload.size());
            }
            const std::string_view text{ reinterpret_cast<const char*>(payload.data()),
                                         std::min(payload.size(), shown) };
            return std::format("'{}{}'", text, payload.size() > shown ? "..." : "");
        }
    } // namespace

    // A query's completion core: its key, the timeout timer and the Zenoh get's cancellation token
    struct query_core final : posted_completion<message_buffer>
    {
        query_core(io::io_context& context, std::string key_in, const std::chrono::milliseconds timeout_in) :
            posted_completion{ context, std::format("query on '{}'", key_in) },
            key{ std::move(key_in) },
            timeout{ timeout_in },
            timer{ std::in_place, context.native() }
        {}

        const std::string key;
        const std::chrono::milliseconds timeout;
        zenoh::CancellationToken cancellation;
        std::optional<asio::steady_timer> timer; // only used on the strand

        std::shared_ptr<query_core> shared() noexcept
        {
            return std::static_pointer_cast<query_core>(shared_from_this());
        }

        // A stop or a timeout: end the Zenoh get, whose late replies are then ignored. Its drop callback comes next.
        void stop_underlying() noexcept override
        {
            const zenoh_error_capture capture;
            zenoh::ZResult status = Z_OK;
            cancellation.cancel(&status);
        }

        void release_on_strand() noexcept override
        {
            timer.reset();
        }

        // On the strand, after the get went out
        void arm_timer() noexcept
        {
            if (!timer)
            {
                return; // already completed
            }
            timer->expires_after(timeout);
            timer->async_wait(
                [self = shared()](const std::error_code& code)
                {
                    if (code)
                    {
                        return; // cancelled: the query completed first
                    }
                    self->finish(
                        std::unexpected{ make_error(
                            network_error_kind::query_timeout,
                            std::format(
                                "no reply to the query on '{}' within {} ms", self->key, self->timeout.count())) },
                        true);
                });
        }

        void on_reply(const zenoh::Reply& reply) noexcept
        {
            try
            {
                std::vector<std::byte> gathered;
                if (reply.is_ok())
                {
                    const auto payload = contiguous_payload(reply.get_ok().get_payload(), gathered);
                    finish(message_buffer::copy_of(payload));
                }
                else
                {
                    const auto payload = contiguous_payload(reply.get_err().get_payload(), gathered);
                    finish(
                        std::unexpected{ make_error(
                            network_error_kind::query_failed,
                            std::format(
                                "the queryable on '{}' replied with an error: {}",
                                key,
                                describe_error_payload(payload))) });
                }
            }
            catch (const std::exception& failure)
            {
                finish(
                    std::unexpected{ make_error(
                        network_error_kind::query_failed,
                        std::format("reading the reply to the query on '{}' failed: {}", key, failure.what())) });
            }
        }

        void on_drop() noexcept
        {
            finish(
                std::unexpected{
                    make_error(network_error_kind::no_reply, std::format("the query on '{}' got no reply", key)) });
        }
    };

    query_operation::query_operation() noexcept = default;
    query_operation::~query_operation() = default;

    bool query_operation::prepare(
        std::shared_ptr<session_state> session,
        io::io_context& context,
        const std::string& key,
        const std::chrono::milliseconds timeout) noexcept
    {
        try
        {
            bool closed = session == nullptr;
            if (!closed)
            {
                const std::scoped_lock lock{ session->mutex };
                closed = session->closed;
            }
            if (closed)
            {
                complete(
                    std::unexpected{
                        make_error(network_error_kind::declaration_failed, "query: the session is closed") });
                return false;
            }
            if (auto expression = make_key_expression(key); !expression)
            {
                complete(std::unexpected{ std::move(expression).error() });
                return false;
            }

            core_ = std::make_shared<query_core>(context, key, timeout);
            if (!core_->attach(*this))
            {
                core_.reset();
                complete_stopped(); // the context is stopping
                return false;
            }
            session_ = std::move(session);
            return true;
        }
        catch (...)
        {
            if (core_)
            {
                core_->detach();
                core_.reset();
            }
            complete(std::unexpected{ avis::make_error(std::current_exception()) });
            return false;
        }
    }

    void query_operation::submit(message_buffer payload) noexcept
    {
        // Once submitted, the operation can complete (and be destroyed) at any time: only locals from here on
        const std::shared_ptr<query_core> core = core_;
        const std::shared_ptr<session_state> session = std::move(session_);

        if (core->begin())
        {
            return; // a stop came between prepare() and here; nothing was sent
        }

        try
        {
            auto expression = make_key_expression(core->key);
            zenoh::Session::GetOptions options = zenoh::Session::GetOptions::create_default();
            options.payload = message_buffer_access::into_bytes(std::move(payload));
            // No consolidation: Zenoh's default (latest per key) holds every reply back until the queryable finishes
            // the query, so a held query's reply would only arrive when the query is dropped
            options.consolidation = zenoh::QueryConsolidation{ zenoh::ConsolidationMode::Z_CONSOLIDATION_MODE_NONE };
            options.timeout_ms = static_cast<std::uint64_t>((core->timeout + zenoh_timeout_margin).count());
            options.cancellation_token = core->cancellation;

            const zenoh_error_capture capture;
            zenoh::ZResult status = Z_OK;
            session->session.get(
                *expression,
                "",
                [core](const zenoh::Reply& reply) { core->on_reply(reply); },
                [core] { core->on_drop(); },
                std::move(options),
                &status);
            if (status != Z_OK)
            {
                core->finish(
                    std::unexpected{ make_error(
                        network_error_kind::query_failed,
                        capture.describe(std::format("Zenoh refused the query on '{}'", core->key))) });
                return;
            }
            core->post([core] { core->arm_timer(); });
        }
        catch (...)
        {
            core->finish(std::unexpected{ avis::make_error(std::current_exception()) });
        }
    }

    void query_operation::request_cancel() noexcept
    {
        // The stop callback runs while the operation is alive: its reset() in complete() waits for it
        core_->request_stop();
    }
} // namespace avis::network::detail
