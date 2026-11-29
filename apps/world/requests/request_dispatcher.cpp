#include "world/requests/request_dispatcher.h"

#include "avis/log.h"

#include <exception>
#include <format>
#include <iterator>
#include <utility>

namespace avis::world
{
    result<std::unique_ptr<request_dispatcher>>
        request_dispatcher::start(threading::thread_pool& pool, const std::size_t threads)
    {
        std::unique_ptr<request_dispatcher> dispatcher{ new request_dispatcher };
        for (std::size_t i = 0; i < threads; ++i)
        {
            auto thread = pool.start(
                std::format("world request {}", i),
                [self = dispatcher.get()](const std::stop_token stop) { self->loop(stop); });
            if (!thread)
            {
                return std::unexpected{ std::move(thread).error() };
            }
            dispatcher->threads_.push_back(std::move(*thread));
        }
        return dispatcher;
    }

    request_dispatcher::~request_dispatcher()
    {
        stop();
    }

    void request_dispatcher::submit(request_handler& handler, const request& raw, completion done)
    {
        job work{ .handler = &handler,
                  .key = std::string{ raw.key },
                  .payload = { raw.payload.begin(), raw.payload.end() },
                  .lane = handler.lane(raw),
                  .done = std::move(done) };
        {
            const std::scoped_lock lock{ mutex_ };
            if (stopping_)
            {
                return;
            }
            jobs_.push_back(std::move(work));
        }
        wake_.notify_one();
    }

    void request_dispatcher::stop()
    {
        std::list<job> dropped;
        {
            const std::scoped_lock lock{ mutex_ };
            stopping_ = true;
            dropped.swap(jobs_);
        }
        wake_.notify_all();
        for (threading::thread_handle& thread : threads_)
        {
            thread.request_stop();
            thread.join();
        }
        threads_.clear();
    }

    // The oldest job that may run; for a lane, its first in order
    std::list<request_dispatcher::job>::iterator request_dispatcher::next_job()
    {
        for (auto candidate = jobs_.begin(); candidate != jobs_.end(); ++candidate)
        {
            if (!candidate->lane)
            {
                return candidate;
            }
            if (busy_lanes_.contains(candidate->lane->name))
            {
                continue;
            }
            auto first = candidate;
            for (auto other = std::next(candidate); other != jobs_.end(); ++other)
            {
                if (other->lane && other->lane->name == first->lane->name &&
                    other->lane->order() < first->lane->order())
                {
                    first = other;
                }
            }
            return first;
        }
        return jobs_.end();
    }

    void request_dispatcher::loop(const std::stop_token& stop)
    {
        std::unique_lock lock{ mutex_ };
        while (true)
        {
            auto found = jobs_.end();
            while (!stopping_ && !stop.stop_requested() && (found = next_job()) == jobs_.end())
            {
                wake_.wait(lock, stop, [&] { return stopping_ || next_job() != jobs_.end(); });
            }
            if (stopping_ || stop.stop_requested())
            {
                return;
            }
            job work = std::move(*found);
            jobs_.erase(found);
            if (work.lane)
            {
                busy_lanes_.insert(work.lane->name);
            }
            lock.unlock();
            run(work);
            lock.lock();
            if (work.lane)
            {
                busy_lanes_.erase(work.lane->name);
                wake_.notify_one();
            }
        }
    }

    void request_dispatcher::run(job& work)
    {
        const auto log = log::get("world");
        try
        {
            result<network::message_buffer> reply;
            try
            {
                reply = work.handler->answer({ .key = work.key, .payload = work.payload });
            }
            catch (const std::exception& e)
            {
                log->error("the {} request on {} threw: {}", work.handler->name(), work.key, e.what());
                reply = work.handler->internal_error(e.what());
            }
            catch (...)
            {
                log->error("the {} request on {} threw", work.handler->name(), work.key);
                reply = work.handler->internal_error("unknown exception");
            }
            work.done(std::move(reply));
        }
        catch (const std::exception& e)
        {
            log->error("the reply to {} on {} couldn't be sent: {}", work.handler->name(), work.key, e.what());
        }
    }
} // namespace avis::world
