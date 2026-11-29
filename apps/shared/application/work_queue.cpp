#include "application/work_queue.h"

#include "avis/log.h"

#include <exception>
#include <future>
#include <utility>

namespace avis::application
{
    result<std::unique_ptr<work_queue>>
        work_queue::start(threading::thread_pool& pool, const std::string_view name, const std::string_view logger)
    {
        std::unique_ptr<work_queue> queue{ new work_queue{ std::string{ name }, std::string{ logger } } };
        work_queue* const self = queue.get();
        auto thread = pool.start(name, [self](const std::stop_token stop) { self->loop(stop); });
        if (!thread)
        {
            return std::unexpected{ std::move(thread).error() };
        }
        queue->thread_ = std::move(*thread);
        return queue;
    }

    work_queue::work_queue(std::string name, std::string logger) :
        name_{ std::move(name) },
        logger_{ std::move(logger) }
    {}

    work_queue::~work_queue()
    {
        stop();
    }

    void work_queue::post(work item)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            if (stopping_)
            {
                return;
            }
            ready_.push_back(std::move(item));
        }
        wake_.notify_one();
    }

    std::uint64_t work_queue::post_after(const clock::duration delay, work item)
    {
        std::uint64_t id = 0;
        {
            const std::scoped_lock lock{ mutex_ };
            id = next_id_++;
            if (stopping_)
            {
                return id;
            }
            timed_order_.emplace(clock::now() + delay, id);
            timed_.emplace(id, std::move(item));
            ++timed_posts_; // wakes a wait: it may now end sooner
        }
        wake_.notify_one();
        return id;
    }

    void work_queue::cancel(const std::uint64_t id)
    {
        const std::scoped_lock lock{ mutex_ };
        timed_.erase(id); // its entry in timed_order_ is skipped when it comes due
    }

    void work_queue::run(work item)
    {
        // The promise belongs to the posted work: work dropped by stop() breaks it, which ends the wait
        auto done = std::make_shared<std::promise<void>>();
        std::future<void> finished = done->get_future();
        post(
            [&item, done]
            {
                try
                {
                    item();
                    done->set_value();
                }
                catch (...)
                {
                    done->set_exception(std::current_exception());
                }
            });
        done.reset();
        try
        {
            finished.get();
        }
        catch (const std::future_error&)
        {
            // Dropped: the queue is stopping
        }
    }

    bool work_queue::on_queue_thread() const noexcept
    {
        const std::scoped_lock lock{ mutex_ };
        return thread_id_ == std::this_thread::get_id();
    }

    void work_queue::stop()
    {
        {
            const std::scoped_lock lock{ mutex_ };
            stopping_ = true;
        }
        wake_.notify_all();
        if (thread_)
        {
            thread_.request_stop();
            thread_.join();
            thread_ = threading::thread_handle{};
        }
        const std::scoped_lock lock{ mutex_ };
        ready_.clear();
        timed_.clear();
        timed_order_.clear();
    }

    void work_queue::loop(const std::stop_token& stop)
    {
        {
            const std::scoped_lock lock{ mutex_ };
            thread_id_ = std::this_thread::get_id();
        }
        std::unique_lock lock{ mutex_ };
        while (!stopping_ && !stop.stop_requested())
        {
            work item;
            const auto now = clock::now();
            // Timed work that's due goes first
            while (!timed_order_.empty() && timed_order_.begin()->first <= now)
            {
                const std::uint64_t id = timed_order_.begin()->second;
                timed_order_.erase(timed_order_.begin());
                if (auto found = timed_.find(id); found != timed_.end())
                {
                    item = std::move(found->second);
                    timed_.erase(found);
                    break;
                }
            }
            if (!item && !ready_.empty())
            {
                item = std::move(ready_.front());
                ready_.pop_front();
            }
            if (!item)
            {
                const std::uint64_t posts = timed_posts_;
                const auto has_work = [this, posts] { return stopping_ || !ready_.empty() || timed_posts_ != posts; };
                if (timed_order_.empty())
                {
                    wake_.wait(lock, stop, has_work);
                }
                else
                {
                    wake_.wait_until(lock, stop, timed_order_.begin()->first, has_work);
                }
                continue;
            }

            lock.unlock();
            try
            {
                item();
            }
            catch (const std::exception& exception)
            {
                log::get(logger_)->error("{}: work failed: {}", name_, exception.what());
            }
            catch (...)
            {
                log::get(logger_)->error("{}: work failed with an unknown exception", name_);
            }
            item = nullptr;
            lock.lock();
        }
    }
} // namespace avis::application
