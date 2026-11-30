#ifndef AVIS_SHARED_APPLICATION_DIAGNOSTICS_PUBLISHER_H
#define AVIS_SHARED_APPLICATION_DIAGNOSTICS_PUBLISHER_H

// The World's and the Driver Host's logs and telemetry for the Workbench (docs/design/02-communication.md §5.12,
// 13 §7), while the process is bound: every logger's records of info and above on …/log, tagged with the step in
// progress, and telemetry every interval on …/telemetry. Best effort: puts that fail aren't reported, records above
// log_capacity between two flushes are dropped (and counted in a record of their own), and nothing waits for either.
//
// Threads: a log record is queued on the thread that logs and published on the publisher's own thread (a long-running
// pool thread), which also reads the telemetry; records logged there aren't published, so publishing can't feed
// itself. bind, unbind, step_started and step_ended are the service's.

#include "application/session_endpoints.h"
#include "application/work_queue.h"

#include "avis/error.h"
#include "avis/network/protocol/diagnostics.h"
#include "avis/network/publisher.h"
#include "avis/network/session.h"
#include "avis/threading/thread_pool.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::application
{
    struct diagnostics_options
    {
        // Where each goes, by session and the process's id in it (network::keys::world_log, host_log, ...)
        result<std::string> (*log_key)(std::string_view session, std::string_view id) = nullptr;
        result<std::string> (*telemetry_key)(std::string_view session, std::string_view id) = nullptr;
        std::string logger; // the application's, for the publisher's own records
        // The counters of a telemetry message, on the publisher's thread; none: no telemetry
        std::function<std::vector<network::protocol::telemetry_counter>()> telemetry;
        std::chrono::milliseconds telemetry_interval{ 1'000 };
        std::size_t log_capacity = 1'024;
    };

    class diagnostics_publisher final : public session_endpoints
    {
    public:
        // Fails with the pool's errors, or when logging isn't initialised
        static result<std::unique_ptr<diagnostics_publisher>>
            create(network::session& session, threading::thread_pool& pool, diagnostics_options options);

        ~diagnostics_publisher() override;

        diagnostics_publisher(const diagnostics_publisher&) = delete;
        diagnostics_publisher& operator=(const diagnostics_publisher&) = delete;

        result<void> bind(std::string_view session_id, std::string_view id) override;
        void unbind() override;
        void step_started(std::uint64_t step) override;
        void step_ended() override;

    private:
        class log_sink;

        diagnostics_publisher(network::session& session, diagnostics_options options);

        void flush_log();
        void publish_telemetry();

        network::session& session_;
        const diagnostics_options options_;
        std::atomic<std::uint64_t> step_{ network::protocol::no_step };
        std::shared_ptr<log_sink> sink_;
        // The publisher's thread's
        std::optional<network::publisher> log_;
        std::optional<network::publisher> telemetry_;
        std::uint64_t log_sequence_ = 0;
        std::uint64_t telemetry_sequence_ = 0;
        std::optional<std::uint64_t> telemetry_timer_;
        std::unique_ptr<application::work_queue> queue_; // stopped first
    };
} // namespace avis::application

#endif
