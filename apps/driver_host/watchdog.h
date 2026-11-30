#ifndef AVIS_DRIVER_HOST_WATCHDOG_H
#define AVIS_DRIVER_HOST_WATCHDOG_H

// The hang watchdog (docs/design/05a-driver-host.md §8): once a model call has run for `watchdog.hang_dump_after`, it
// writes a minidump, one per call, and logs where. A hang isn't a fault: the call goes on, and host_status tells the
// World and the Workbench how long it takes.
//
// A call's start and end take a lock each and wake no thread. The watchdog's thread looks once per hang_dump_after, and
// when the call it saw running is due: a call that starts after a look is due after the next one.

#include "application/work_queue.h"
#include "driver_host/driver_host_configuration.h"

#include "avis/error.h"
#include "avis/threading/thread_pool.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>

namespace avis::driver_host
{
    class watchdog
    {
    public:
        // Starts the watchdog's thread on `pool`; dumps go into `directory`. nullptr in debug mode, where a call that
        // takes long is a breakpoint (05a §9). Fails with the pool's errors.
        static result<std::unique_ptr<watchdog>> start(
            threading::thread_pool& pool,
            const driver_host_configuration& configuration,
            std::filesystem::path directory);

        // After the calls; waits for a dump in progress
        ~watchdog();

        watchdog(const watchdog&) = delete;
        watchdog& operator=(const watchdog&) = delete;

        // A call in progress, one at a time. Does nothing without a watchdog. The names outlive it.
        class watched_call
        {
        public:
            watched_call(watchdog* calls, std::string_view model, std::string_view call);
            ~watched_call();

            watched_call(const watched_call&) = delete;
            watched_call& operator=(const watched_call&) = delete;

        private:
            watchdog* calls_;
        };

    private:
        using clock = std::chrono::steady_clock;

        struct running_call
        {
            std::string_view model;
            std::string_view call;
            clock::time_point start;
            bool dumped = false;
        };

        watchdog(std::chrono::milliseconds after, std::filesystem::path directory);

        // On the watchdog's thread
        void look();
        void dump(std::string_view model, std::string_view call) const;

        std::chrono::milliseconds after_;
        std::filesystem::path directory_;
        std::mutex mutex_;
        std::optional<running_call> running_;
        std::unique_ptr<application::work_queue> queue_;
    };
} // namespace avis::driver_host

#endif
