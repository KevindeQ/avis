#ifndef AVIS_NETWORK_POSTED_COMPLETION_H
#define AVIS_NETWORK_POSTED_COMPLETION_H

// Private: the shared part of the network layer's sender operations (query, scout). Finishing is a claim: the first
// of the Zenoh callbacks, a timer, a stop request or the IO context's registry takes it and posts the completion to a
// strand of the IO context; later ones do nothing.
//
// The core is shared with Zenoh's callbacks, which may hold it after the operation has completed and after the IO
// context is gone. So every asio part (the strand, and a derived core's timers) is released on the strand when the
// completion is delivered, and a late callback never touches the context.

#include "avis/io/detail/registered_operation.h"
#include "avis/io/io_context.h"
#include "avis/log.h"
#include "avis/network/detail/completion_target.h"

#include <asio/post.hpp>
#include <asio/strand.hpp>

#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace avis::network::detail
{
    template<typename Value>
    class posted_completion :
        public io::detail::registered_operation,
        public std::enable_shared_from_this<posted_completion<Value>>
    {
    public:
        using strand_type = asio::strand<asio::io_context::executor_type>;

        // `what` names the operation in log messages, for example "query on 'avis/world/w/rpc/describe'"
        posted_completion(io::io_context& context, std::string what_in) :
            what{ std::move(what_in) },
            registry_{ io::detail::find_operation_registry(context.native()) },
            strand_{ std::in_place, asio::make_strand(context.native()) }
        {}

        virtual ~posted_completion() = default;

        posted_completion(const posted_completion&) = delete;
        posted_completion& operator=(const posted_completion&) = delete;

        const std::string what;

        // Sets the target and registers with the IO context's registry. False when the context is stopping; the
        // caller then completes with set_stopped.
        bool attach(completion_target<Value>& target) noexcept
        {
            const std::scoped_lock lock{ mutex_ };
            if (registry_ != nullptr)
            {
                if (!io::detail::add_operation(*registry_, *this))
                {
                    return false;
                }
                registered_ = true;
            }
            target_ = &target;
            return true;
        }

        // Undoes attach() when the start fails afterwards; the caller completes inline
        void detach() noexcept
        {
            bool was_registered = false;
            {
                const std::scoped_lock lock{ mutex_ };
                target_ = nullptr;
                finished_ = true;
                was_registered = std::exchange(registered_, false);
            }
            if (was_registered)
            {
                io::detail::remove_operation(*registry_, *this);
            }
        }

        // Called by submit() before it starts the Zenoh work. True when a stop came first: the operation has then
        // been finished as stopped, and nothing must be started.
        bool begin() noexcept
        {
            bool stopped = false;
            {
                const std::scoped_lock lock{ mutex_ };
                submitted_ = true;
                stopped = cancel_requested_;
            }
            if (stopped)
            {
                finish(std::nullopt);
            }
            return stopped;
        }

        // Posts to the strand unless the operation has completed (the strand is released then)
        template<typename Handler>
        void post(Handler&& handler) noexcept
        {
            try
            {
                const std::scoped_lock lock{ mutex_ };
                if (strand_)
                {
                    asio::post(*strand_, std::forward<Handler>(handler));
                }
            }
            catch (const std::exception& failure)
            {
                // Posting allocates; if it fails the operation can't complete on the context
                log::get("network")->critical("{}: posting to the IO context failed: {}", what, failure.what());
            }
        }

        // Claims the completion; nullopt is a stop. stop_work calls stop_underlying() (a stop, a timeout): never from
        // a Zenoh callback of the same operation, where Zenoh's cancel would wait for that callback. False when another
        // source finished first.
        bool finish(std::optional<result<Value>> outcome, const bool stop_work = false) noexcept
        {
            {
                const std::scoped_lock lock{ mutex_ };
                if (finished_)
                {
                    return false;
                }
                finished_ = true;
                outcome_ = std::move(outcome);
            }
            if (stop_work)
            {
                stop_underlying();
            }
            post([self = this->shared_from_this()] { self->deliver(); });
            return true;
        }

        // The stop callback, on any thread
        void request_stop() noexcept
        {
            {
                const std::scoped_lock lock{ mutex_ };
                if (!submitted_)
                {
                    cancel_requested_ = true; // begin() finishes it
                    return;
                }
            }
            finish(std::nullopt, true);
        }

        // The registry, when the IO context stops: only posts
        void cancel() noexcept override
        {
            request_stop();
        }

        bool is_finished() const noexcept
        {
            const std::scoped_lock lock{ mutex_ };
            return finished_;
        }

    protected:
        // Ends the Zenoh work (cancels a get). Not called with the core's lock held.
        virtual void stop_underlying() noexcept {}

        // Releases the derived core's asio parts (timers), on the strand, before the completion
        virtual void release_on_strand() noexcept {}

    private:
        // On the strand: releases the asio parts, unregisters, then completes the target
        void deliver() noexcept
        {
            release_on_strand();
            completion_target<Value>* target = nullptr;
            std::optional<result<Value>> delivered;
            bool was_registered = false;
            std::optional<strand_type> released; // the running handler keeps the strand's implementation alive
            {
                const std::scoped_lock lock{ mutex_ };
                target = std::exchange(target_, nullptr);
                delivered = std::move(outcome_);
                was_registered = std::exchange(registered_, false);
                released.swap(strand_);
            }
            if (was_registered)
            {
                io::detail::remove_operation(*registry_, *this);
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

        io::detail::operation_registry* registry_; // null for a context that isn't an avis::io::io_context

        mutable std::mutex mutex_; // guards the fields below
        std::optional<strand_type> strand_;
        completion_target<Value>* target_ = nullptr; // until the completion is delivered
        bool registered_ = false;
        bool submitted_ = false;
        bool cancel_requested_ = false; // a stop before begin()
        bool finished_ = false;
        std::optional<result<Value>> outcome_; // empty: stopped
    };
} // namespace avis::network::detail

#endif
