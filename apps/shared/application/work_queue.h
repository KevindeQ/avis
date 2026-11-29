#ifndef AVIS_SHARED_APPLICATION_WORK_QUEUE_H
#define AVIS_SHARED_APPLICATION_WORK_QUEUE_H

// A serial queue on one long-running thread of the runtime's pool (docs/design/05-world.md §2.1, 05a §10.1): the
// service threads and the step executors of the World and the Driver Host. Work runs in the order it's posted; timed
// work (post_after) runs once its time has come, before later untimed work. Timed work is for wall-clock duties only
// (heartbeats, timeouts), never for simulation logic (03 §6).
//
// An exception thrown by work is logged on the queue's logger and dropped; the queue goes on.

#include "avis/error.h"
#include "avis/threading/thread_handle.h"
#include "avis/threading/thread_pool.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

namespace avis::application
{
    class work_queue
    {
    public:
        using clock = std::chrono::steady_clock;
        using work = std::move_only_function<void()>;

        // Starts the queue's thread on `pool` under `name`; `logger` names the logger for work that throws. Fails with
        // the pool's errors (pool_exhausted, pool_stopping).
        static result<std::unique_ptr<work_queue>>
            start(threading::thread_pool& pool, std::string_view name, std::string_view logger);

        // Stops: the work running finishes, queued and timed work is dropped, and the thread is joined
        ~work_queue();

        work_queue(const work_queue&) = delete;
        work_queue& operator=(const work_queue&) = delete;

        // Any thread. Dropped once the queue is stopping.
        void post(work item);

        // Runs `item` after `delay`, unless cancel(id) comes first; returns the id. Any thread.
        std::uint64_t post_after(clock::duration delay, work item);
        void cancel(std::uint64_t id);

        // Runs `item` on the queue and waits for it; never from the queue's own thread
        void run(work item);

        // True on the queue's own thread
        bool on_queue_thread() const noexcept;

        // Stops taking work, drops what's queued, and joins the thread. Idempotent; never from the queue's thread.
        void stop();

    private:
        work_queue(std::string name, std::string logger);

        void loop(const std::stop_token& stop);

        std::string name_;
        std::string logger_;
        mutable std::mutex mutex_;
        std::condition_variable_any wake_;
        std::deque<work> ready_;
        std::multimap<clock::time_point, std::uint64_t> timed_order_;
        std::map<std::uint64_t, work> timed_;
        std::uint64_t next_id_ = 1;
        std::uint64_t timed_posts_ = 0; // counts post_after, so a wait sees a new earlier deadline
        bool stopping_ = false;
        std::thread::id thread_id_;
        threading::thread_handle thread_;
    };
} // namespace avis::application

#endif
