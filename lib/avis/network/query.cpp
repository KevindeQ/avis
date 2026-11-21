#include "avis/network/query.h"

#include "avis/io/detail/registered_operation.h"
#include "avis/io/io_context.h"
#include "avis/log.h"
#include "avis/network/declaration.h"
#include "avis/network/error.h"
#include "avis/network/message_buffer_storage.h"
#include "avis/network/session_state.h"
#include "avis/network/zenoh_glue.h"
#include "avis/network/zenoh_log.h"

#include <asio/post.hpp>
#include <asio/steady_timer.hpp>
#include <asio/strand.hpp>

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
        using strand_type = asio::strand<asio::io_context::executor_type>;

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

    // Finishing is a claim: the first of a reply, the drop of the get, the timer, a stop request or the registry's
    // cancel takes it, and posts the completion to the strand. Later ones do nothing.
    struct query_core final : io::detail::registered_operation, std::enable_shared_from_this<query_core>
    {
        query_core(io::io_context& context_in, std::string key_in, const std::chrono::milliseconds timeout_in) :
            context{ &context_in },
            registry{ io::detail::find_operation_registry(context_in.native()) },
            key{ std::move(key_in) },
            timeout{ timeout_in },
            strand{ std::in_place, asio::make_strand(context_in.native()) },
            timer{ std::in_place, context_in.native() }
        {}

        io::io_context* context;
        io::detail::operation_registry* registry; // null for a context that isn't an avis::io::io_context
        std::string key;
        std::chrono::milliseconds timeout;
        zenoh::CancellationToken cancellation;

        // The asio parts are released on the strand when the query completes, so a late Zenoh callback holding the
        // core never touches the context, which may be gone by then
        std::optional<strand_type> strand;
        std::optional<asio::steady_timer> timer; // only used on the strand

        std::mutex mutex; // guards the fields below
        query_operation* owner = nullptr; // until the completion is delivered
        bool registered = false;
        bool submitted = false;
        bool cancel_requested = false; // a stop before submit()
        bool finished = false;
        std::optional<result<message_buffer>> outcome; // empty: stopped

        // Posts to the strand unless the query has completed (the strand is released then)
        template<typename Handler>
        void post(Handler&& handler) noexcept
        {
            try
            {
                const std::scoped_lock lock{ mutex };
                if (strand)
                {
                    asio::post(*strand, std::forward<Handler>(handler));
                }
            }
            catch (const std::exception& failure)
            {
                // Posting allocates; if it fails the operation can't complete on the context
                log::get("network")->critical(
                    "query on '{}': posting to the IO context failed: {}", key, failure.what());
            }
        }

        // Claims the completion. nullopt is a stop. cancel_get ends the Zenoh get (a stop, a timeout), whose late
        // replies are then ignored; never from a Zenoh callback, where the cancel would wait for that same callback.
        // False when another source finished first.
        bool finish(std::optional<result<message_buffer>> result_in, const bool cancel_get = false) noexcept
        {
            {
                const std::scoped_lock lock{ mutex };
                if (finished)
                {
                    return false;
                }
                finished = true;
                outcome = std::move(result_in);
            }

            if (cancel_get)
            {
                const zenoh_error_capture capture;
                zenoh::ZResult status = Z_OK;
                cancellation.cancel(&status);
            }
            post([self = shared_from_this()] { self->deliver(); });
            return true;
        }

        // On the strand: releases the asio parts, unregisters, then completes the operation
        void deliver() noexcept
        {
            timer.reset();
            query_operation* target = nullptr;
            std::optional<result<message_buffer>> delivered;
            bool was_registered = false;
            std::optional<strand_type> released; // the running handler keeps the strand's implementation alive
            {
                const std::scoped_lock lock{ mutex };
                target = std::exchange(owner, nullptr);
                delivered = std::move(outcome);
                was_registered = std::exchange(registered, false);
                released.swap(strand);
            }
            if (was_registered && registry != nullptr)
            {
                io::detail::remove_operation(*registry, *this);
            }
            if (target == nullptr)
            {
                return;
            }
            if (delivered)
            {
                target->complete(std::move(*delivered));
            }
            else
            {
                target->complete_stopped();
            }
        }

        // Stop callback, any thread
        void request_stop() noexcept
        {
            {
                const std::scoped_lock lock{ mutex };
                if (!submitted)
                {
                    cancel_requested = true;
                    return;
                }
            }
            finish(std::nullopt, true);
        }

        // Registry, when the IO context stops: only posts
        void cancel() noexcept override
        {
            request_stop();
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
                [self = shared_from_this()](const std::error_code& code)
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
            core_->owner = this;
            if (core_->registry != nullptr)
            {
                if (!io::detail::add_operation(*core_->registry, *core_))
                {
                    core_->owner = nullptr;
                    core_.reset();
                    complete_stopped(); // the context is stopping
                    return false;
                }
                core_->registered = true;
            }
            session_ = std::move(session);
            return true;
        }
        catch (...)
        {
            if (core_)
            {
                if (core_->registered)
                {
                    io::detail::remove_operation(*core_->registry, *core_);
                }
                core_->owner = nullptr;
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

        bool stopped_early = false;
        {
            const std::scoped_lock lock{ core->mutex };
            core->submitted = true;
            stopped_early = core->cancel_requested;
        }
        if (stopped_early)
        {
            core->finish(std::nullopt); // a stop came between prepare() and here; nothing was sent
            return;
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
