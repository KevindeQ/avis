#ifndef AVIS_WORLD_REQUESTS_REQUEST_DISPATCHER_H
#define AVIS_WORLD_REQUESTS_REQUEST_DISPATCHER_H

// The World's request threads (docs/design/05-world.md §2.1): requests run in parallel on them in the order they come,
// except that the requests of one lane run one at a time (ideal_objects per host, in request-index order). An exception
// in a handler is answered with its internal_error and logged; the threads go on (05 §11).
//
// Threads: submit may be called from any thread. Completions run on the request threads.

#include "world/requests/request_handler.h"

#include "avis/error.h"
#include "avis/network/message_buffer.h"
#include "avis/threading/thread_handle.h"
#include "avis/threading/thread_pool.h"

#include <condition_variable>
#include <cstddef>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <vector>

namespace avis::world
{
    class request_dispatcher
    {
    public:
        using completion = std::move_only_function<void(result<network::message_buffer>)>;

        // Fails with the pool's errors
        static result<std::unique_ptr<request_dispatcher>> start(threading::thread_pool& pool, std::size_t threads = 2);

        ~request_dispatcher();

        request_dispatcher(const request_dispatcher&) = delete;
        request_dispatcher& operator=(const request_dispatcher&) = delete;

        // `handler` outlives the dispatcher's stop(). Dropped, its completion destroyed, once it's stopping.
        void submit(request_handler& handler, const request& raw, completion done);

        // The requests running finish, the waiting ones are dropped. Idempotent; never from a request thread.
        void stop();

    private:
        struct job
        {
            request_handler* handler = nullptr;
            std::string key;
            std::vector<std::byte> payload;
            std::optional<request_lane> lane;
            completion done;
        };

        request_dispatcher() = default;

        void loop(const std::stop_token& stop);
        std::list<job>::iterator next_job();
        static void run(job& work);

        std::mutex mutex_;
        std::condition_variable_any wake_;
        std::list<job> jobs_; // waiting, in arrival order
        std::set<std::string> busy_lanes_;
        bool stopping_ = false;
        std::vector<threading::thread_handle> threads_;
    };
} // namespace avis::world

#endif
