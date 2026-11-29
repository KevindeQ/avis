#ifndef AVIS_DRIVER_HOST_SAMPLE_RECEIVER_H
#define AVIS_DRIVER_HOST_SAMPLE_RECEIVER_H

// A run's lockstep samples (docs/design/02a-world-host-protocol.md §3.3, §5.2): a subscriber per sensor key stages what
// arrives by its sequence, and wait_for takes a step's ranges once they're complete. A sequence already staged or taken
// is a retry's duplicate and dropped.
//
// Threads: the handlers run on Zenoh's and only copy and stage; everything else is the step executor's.

#include "avis/error.h"
#include "avis/network/liveliness.h"
#include "avis/network/message_buffer.h"
#include "avis/network/protocol/world_host/lockstep.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/network/session.h"
#include "avis/network/subscriber.h"

#include <stdexec/execution.hpp>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::driver_host
{
    struct received_sample
    {
        std::size_t sensor = 0; // its index in the subscriptions
        std::uint64_t sequence = 0;
        network::message_buffer frame;
    };

    class sample_receiver
    {
    public:
        static constexpr std::chrono::milliseconds backstop = std::chrono::minutes{ 10 }; // like a World request's

        // Watches the World and declares the subscribers, in the order of `sensors` (the World's answer to
        // `subscribe`). Fails with the session's declaration errors. The session outlives it.
        static result<std::unique_ptr<sample_receiver>> start(
            network::session& session,
            std::string_view world_id,
            std::span<const network::protocol::world_host::subscribed_sensor> sensors);

        sample_receiver(const sample_receiver&) = delete;
        sample_receiver& operator=(const sample_receiver&) = delete;

        // Waits until every sample of `ranges` has arrived and takes them: in the order of the sensors, then by
        // sequence. A sensor without a range has no sample. What's staged before a range is dropped.
        //
        // Fails with protocol_error_kind::invalid_value for ranges that can't be (an unknown or repeated sensor, an
        // end before the first, samples taken already) and, with samples missing, for a frame that arrived damaged;
        // with network_error_kind::no_reply when the World is gone, or the samples haven't come within `timeout`; with
        // generic_error_kind::cancelled.
        result<std::vector<received_sample>> wait_for(
            std::span<const network::protocol::world_host::sensor_range> ranges,
            const stdexec::inplace_stop_token& stop,
            std::chrono::milliseconds timeout = backstop);

    private:
        struct staged_sensor
        {
            std::string name;
            std::uint32_t id = 0;
            std::uint64_t next = 0; // the first sequence not taken yet
            std::map<std::uint64_t, network::message_buffer> frames; // by sequence
        };

        sample_receiver() = default;

        void stage(std::size_t sensor, const network::message_view& sample);

        std::mutex mutex_;
        std::condition_variable changed_;
        std::vector<staged_sensor> sensors_;
        std::optional<std::string> damage_; // the first frame that couldn't be read: its sequence may never come
        bool world_gone_ = false;

        // Last: their handlers use the rest
        std::vector<network::subscriber> subscribers_;
        std::optional<network::liveliness_watch> watch_;
    };
} // namespace avis::driver_host

#endif
