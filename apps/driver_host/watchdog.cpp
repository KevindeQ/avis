#include "driver_host/watchdog.h"

#include "application/crash_handler.h"
#include "application/executable.h"

#include "avis/log.h"

#include <string>
#include <utility>

namespace avis::driver_host
{
    result<std::unique_ptr<watchdog>> watchdog::start(
        threading::thread_pool& pool, const driver_host_configuration& configuration, std::filesystem::path directory)
    {
        if (configuration.debug.enabled)
        {
            return nullptr;
        }
        std::unique_ptr<watchdog> started{ new watchdog{ configuration.watchdog.hang_dump_after,
                                                         std::move(directory) } };
        auto queue = application::work_queue::start(pool, "watchdog", "driver_host");
        if (!queue)
        {
            return std::unexpected{ std::move(queue).error() };
        }
        started->queue_ = std::move(*queue);
        started->queue_->post([self = started.get()] { self->look(); });
        return started;
    }

    watchdog::watchdog(const std::chrono::milliseconds after, std::filesystem::path directory) :
        after_{ after },
        directory_{ std::move(directory) }
    {}

    watchdog::~watchdog()
    {
        if (queue_)
        {
            queue_->stop();
        }
    }

    void watchdog::look()
    {
        std::string model;
        std::string call; // the one that's due
        clock::duration next = after_;
        {
            const std::scoped_lock lock{ mutex_ };
            if (running_ && !running_->dumped)
            {
                const clock::duration left = running_->start + after_ - clock::now();
                if (left > clock::duration::zero())
                {
                    next = left;
                }
                else
                {
                    running_->dumped = true;
                    model = running_->model;
                    call = running_->call;
                }
            }
        }
        if (!call.empty())
        {
            dump(model, call);
            next = clock::duration::zero(); // the dump took a while, and another call may have started
        }
        queue_->post_after(next, [this] { look(); });
    }

    void watchdog::dump(const std::string_view model, const std::string_view call) const
    {
        const auto written = application::write_minidump(directory_, "driver_host_hang");
        log::get("driver_host")
            ->warn(
                "the model '{}' has been in {} for {} s; {}",
                model,
                call,
                std::chrono::duration<double>{ after_ }.count(),
                written ? "minidump written to " + application::utf8(*written) :
                          "no minidump: " + written.error().message);
    }

    watchdog::watched_call::watched_call(
        watchdog* const calls, const std::string_view model, const std::string_view call) :
        calls_{ calls }
    {
        if (calls_ != nullptr)
        {
            const std::scoped_lock lock{ calls_->mutex_ };
            calls_->running_ = running_call{ .model = model, .call = call, .start = clock::now() };
        }
    }

    watchdog::watched_call::~watched_call()
    {
        if (calls_ != nullptr)
        {
            const std::scoped_lock lock{ calls_->mutex_ };
            calls_->running_.reset();
        }
    }
} // namespace avis::driver_host
