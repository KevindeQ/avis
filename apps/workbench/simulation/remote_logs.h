#ifndef AVIS_WORKBENCH_SIMULATION_REMOTE_LOGS_H
#define AVIS_WORKBENCH_SIMULATION_REMOTE_LOGS_H

// The World's and hosts' log records (docs/design/02-communication.md §5.12) for the Log panel (12 §11.4): a
// subscriber per process, best effort, each record tagged by its source ("world" or the host's id) and kept until the
// simulation thread takes it. Past `capacity` untaken records, the oldest go.
//
// Their telemetry too (tile residency and prefetch, memory, cumulative timings), for the World and host panels
// (12.26): only each source's latest is kept, and it wakes no one; the loop takes it at its next update.
//
// Threads: receive() runs on Zenoh's threads, take() on the simulation thread; `wake` is called (outside the lock)
// when the first record after a take arrives.

#include "avis/error.h"
#include "avis/network/protocol/diagnostics.h"
#include "avis/network/session.h"
#include "avis/network/subscriber.h"

#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::workbench::simulation
{
    struct remote_log
    {
        std::string source; // "world" or the host's id
        network::protocol::log_record record;
    };

    struct remote_telemetry
    {
        std::string source; // "world" or the host's id
        network::protocol::telemetry telemetry;
    };

    class remote_logs
    {
    public:
        static constexpr std::size_t default_capacity = 10'000;

        remote_logs(std::function<void()> wake, std::size_t capacity = default_capacity);
        ~remote_logs(); // the subscribers go first

        remote_logs(const remote_logs&) = delete;
        remote_logs& operator=(const remote_logs&) = delete;

        // Subscribes to the World's and each host's log and telemetry keys
        static result<std::unique_ptr<remote_logs>> subscribe(
            network::session& session,
            std::string_view session_id,
            std::string_view world_id,
            const std::vector<std::string>& host_ids,
            std::function<void()> wake);

        // A sample from `source`'s log key. A frame that doesn't decode is dropped (counted in dropped()).
        void receive(std::string_view source, std::span<const std::byte> frame);

        // What arrived since the last take, oldest first
        std::vector<remote_log> take();

        // A sample from `source`'s telemetry key; it replaces the last one not taken. One that doesn't decode is
        // dropped.
        void receive_telemetry(std::string_view source, std::span<const std::byte> frame);

        // Each source's latest telemetry since the last take
        std::vector<remote_telemetry> take_telemetry();

        // Frames that didn't decode, and records the capacity pushed out
        std::size_t dropped() const;

    private:
        std::function<void()> wake_;
        std::size_t capacity_;
        mutable std::mutex mutex_;
        std::deque<remote_log> pending_;
        std::size_t dropped_ = 0;
        std::vector<remote_telemetry> telemetry_; // one per source
        std::vector<network::subscriber> subscribers_;
    };
} // namespace avis::workbench::simulation

#endif
