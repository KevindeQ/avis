#include "helpers/fake_support.h"

#include "avis/log.h"
#include "avis/network/error.h"

#include <exec/start_detached.hpp>
#include <stdexec/execution.hpp>

#include <exception>
#include <type_traits>

namespace avis::tests
{
    std::string checked_key(result<std::string> key)
    {
        if (!key)
        {
            throw fake_error{ key.error().message };
        }
        return std::move(*key);
    }

    network::publisher
        make_publisher(network::session& session, const std::string& key, const network::publisher_options options)
    {
        auto declared = session.declare_publisher(key, options);
        if (!declared)
        {
            throw fake_error{ declared.error().message };
        }
        return std::move(*declared);
    }

    network::liveliness_token make_liveliness(network::session& session, const std::string& key)
    {
        auto declared = session.declare_liveliness(key);
        if (!declared)
        {
            throw fake_error{ declared.error().message };
        }
        return std::move(*declared);
    }

    network::subscriber
        make_subscriber(network::session& session, const std::string& key, network::message_handler handler)
    {
        auto declared = session.declare_subscriber(key, std::move(handler));
        if (!declared)
        {
            throw fake_error{ declared.error().message };
        }
        return std::move(*declared);
    }

    network::liveliness_watch
        make_liveliness_watch(network::session& session, const std::string& key, network::liveliness_handler handler)
    {
        auto declared = session.watch_liveliness(key, std::move(handler));
        if (!declared)
        {
            throw fake_error{ declared.error().message };
        }
        return std::move(*declared);
    }

    network::queryable make_posted_queryable(
        network::session& session,
        serial_queue& queue,
        const std::string& key,
        std::function<void(network::incoming_query)> handle)
    {
        auto declared = session.declare_queryable(
            key,
            [&queue, handle = std::move(handle)](network::incoming_query query)
            { queue.post([handle, query = std::move(query)]() mutable { handle(std::move(query)); }); });
        if (!declared)
        {
            throw fake_error{ declared.error().message };
        }
        return std::move(*declared);
    }

    std::int64_t steady_now_ns()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    std::uint32_t milliseconds_since(const std::chrono::steady_clock::time_point start)
    {
        return static_cast<std::uint32_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count());
    }

    std::uint64_t microseconds_since(const std::chrono::steady_clock::time_point start)
    {
        return static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count());
    }

    // ---- serial_queue

    serial_queue::serial_queue(std::string name) : name_{ std::move(name) }, thread_{ [this] { loop(); } } {}

    serial_queue::~serial_queue()
    {
        stop();
    }

    void serial_queue::post(std::move_only_function<void()> work)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            if (stopping_)
            {
                return;
            }
            work_.push_back(std::move(work));
        }
        wake_.notify_one();
    }

    void serial_queue::run(std::move_only_function<void()> work)
    {
        std::mutex done_mutex;
        std::condition_variable done_changed;
        bool done = false;
        post(
            [&]
            {
                try
                {
                    work();
                }
                catch (...)
                {
                    const std::scoped_lock lock{ done_mutex };
                    done = true;
                    done_changed.notify_all();
                    throw;
                }
                const std::scoped_lock lock{ done_mutex };
                done = true;
                done_changed.notify_all();
            });
        std::unique_lock lock{ done_mutex };
        done_changed.wait_for(lock, std::chrono::seconds{ 30 }, [&] { return done; });
    }

    void serial_queue::stop()
    {
        {
            const std::scoped_lock lock{ mutex_ };
            stopping_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id())
        {
            thread_.join();
        }
    }

    void serial_queue::loop()
    {
        for (;;)
        {
            std::move_only_function<void()> work;
            {
                std::unique_lock lock{ mutex_ };
                wake_.wait(lock, [&] { return stopping_ || !work_.empty(); });
                if (stopping_)
                {
                    return;
                }
                work = std::move(work_.front());
                work_.pop_front();
            }
            try
            {
                work();
            }
            catch (const std::exception& exception)
            {
                log::get("network")->error("{}: {}", name_, exception.what());
            }
            catch (...)
            {
                log::get("network")->error("{}: an unknown exception", name_);
            }
        }
    }

    // ---- heartbeat

    heartbeat::heartbeat(const std::chrono::milliseconds interval, std::function<void()> beat) :
        interval_{ interval },
        beat_{ std::move(beat) },
        thread_{ [this] { loop(); } }
    {}

    heartbeat::~heartbeat()
    {
        {
            const std::scoped_lock lock{ mutex_ };
            stopping_ = true;
        }
        wake_.notify_all();
        thread_.join();
    }

    void heartbeat::start()
    {
        {
            const std::scoped_lock lock{ mutex_ };
            active_ = true;
            silent_ = false;
            ++generation_;
        }
        wake_.notify_all();
    }

    void heartbeat::stop()
    {
        bool was_active = false;
        {
            const std::scoped_lock lock{ mutex_ };
            was_active = active_;
            active_ = false;
            silent_ = false;
            ++generation_;
        }
        wake_.notify_all();
        if (was_active)
        {
            const std::scoped_lock lock{ mutex_ };
            beat_();
        }
    }

    void heartbeat::silence(const bool silent)
    {
        const std::scoped_lock lock{ mutex_ };
        silent_ = silent;
    }

    void heartbeat::loop()
    {
        std::unique_lock lock{ mutex_ };
        for (;;)
        {
            wake_.wait(lock, [&] { return stopping_ || active_; });
            if (stopping_)
            {
                return;
            }
            const std::uint64_t generation = generation_;
            auto next = std::chrono::steady_clock::now();
            while (!stopping_ && active_ && generation == generation_)
            {
                if (!silent_)
                {
                    try
                    {
                        beat_();
                    }
                    catch (const std::exception& exception)
                    {
                        log::get("network")->error("a heartbeat failed: {}", exception.what());
                    }
                }
                next += interval_;
                wake_.wait_until(lock, next, [&] { return stopping_ || !active_ || generation != generation_; });
            }
        }
    }

    // ---- pending_reply

    std::shared_ptr<pending_reply> pending_reply::start(
        const network::session& session,
        const std::string& key,
        network::message_buffer payload,
        const std::chrono::milliseconds backstop)
    {
        auto state = std::make_shared<pending_reply>();
        exec::start_detached(
            session.query(key, std::move(payload), backstop) |
            stdexec::then([state](network::message_buffer reply) { state->finish(std::move(reply)); }) |
            stdexec::upon_error(
                [state]<typename Error>(Error&& error)
                {
                    if constexpr (std::is_same_v<std::decay_t<Error>, avis::error>)
                    {
                        state->finish(std::unexpected{ std::forward<Error>(error) });
                    }
                    else
                    {
                        state->finish(
                            std::unexpected{ network::make_error(
                                network::network_error_kind::query_failed, "the query failed with an exception") });
                    }
                }) |
            stdexec::upon_stopped(
                [state]
                {
                    state->finish(
                        std::unexpected{
                            network::make_error(network::network_error_kind::query_failed, "the query was stopped") });
                }));
        return state;
    }

    bool pending_reply::wait_for(const std::chrono::milliseconds timeout)
    {
        std::unique_lock lock{ mutex_ };
        return completed_.wait_for(lock, timeout, [&] { return outcome_.has_value(); });
    }

    bool pending_reply::done()
    {
        const std::scoped_lock lock{ mutex_ };
        return outcome_.has_value();
    }

    result<network::message_buffer> pending_reply::take()
    {
        const std::scoped_lock lock{ mutex_ };
        if (!outcome_)
        {
            return std::unexpected{ network::make_error(
                network::network_error_kind::query_failed, "the query hasn't completed") };
        }
        auto outcome = std::move(*outcome_);
        return outcome;
    }

    void pending_reply::finish(result<network::message_buffer> outcome)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            if (outcome_)
            {
                return;
            }
            outcome_ = std::move(outcome);
        }
        completed_.notify_all();
    }
} // namespace avis::tests
