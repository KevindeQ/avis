#ifndef AVIS_WORLD_ZENOH_HOST_CHANNEL_H
#define AVIS_WORLD_ZENOH_HOST_CHANNEL_H

// host_channel over Zenoh (docs/design/02a-world-host-protocol.md §2, §3, 02 §7.2 rule 5, §8, §8.1): the advance and
// observe queries to avis/{session}/host/{host_id}/rpc/*, a host_status subscriber, a subscriber on the host's scene
// stream and a watch on the host's session token.
//
// Inactivity, not a step timeout: the timer restarts on every host_status, phase reply and stream message from the
// host, and silence for host_communication_timeout completes the phase with unresponsive. The query stays out: a late
// reply is kept for retry_pending. A host in debug mode never times out, and its token disappearing reads
// "suspended?" while the phase waits on. Outside debug mode a disappearing token completes the phase with lost.
// The Zenoh query timeout (60 s) is only a backstop: a query that times out while the host is still active (or in
// debug mode) is sent again, and the host answers the repeat of a phase in progress with the same result (02a §3.5).
//
// Threads: the queries complete on the runtime's IO context, the subscribers on Zenoh's threads, the inactivity checks
// on `timers`; the state is under one mutex and no completion runs under it. Destruction cancels the queries and
// waits for them; `timers` must outlive the channel.

#include "application/work_queue.h"
#include "world/host_channel.h"

#include "avis/error.h"
#include "avis/network/session.h"

#include <chrono>
#include <memory>
#include <string>

namespace avis::world
{
    struct zenoh_host_channel_options
    {
        std::string session_id;
        std::string host_id; // the scenario's
        bool debug_mode = false; // the load request's (02 §5.5)
        std::chrono::milliseconds host_communication_timeout{ 5'000 }; // world.yaml lockstep
        std::chrono::milliseconds query_backstop{ 60'000 };
        // In debug mode, how long to wait before sending a query again that found no queryable (a suspended host)
        std::chrono::milliseconds suspended_retry{ 1'000 };
    };

    class zenoh_host_channel final : public host_channel
    {
    public:
        // Declares the subscribers and the watch. Fails with invalid_key_expression for ids that make no key, and
        // the session's declaration errors.
        static result<std::unique_ptr<zenoh_host_channel>>
            create(network::session& session, application::work_queue& timers, zenoh_host_channel_options options);

        ~zenoh_host_channel() override;

        zenoh_host_channel(const zenoh_host_channel&) = delete;
        zenoh_host_channel& operator=(const zenoh_host_channel&) = delete;

        void advance(network::protocol::world_host::advance_request request, phase_completion done) override;
        void observe(network::protocol::world_host::observe_request request, phase_completion done) override;
        void retry_pending(phase_completion done) override;
        host_channel_status status() const override;

    private:
        struct core;

        explicit zenoh_host_channel(std::shared_ptr<core> state) noexcept;

        std::shared_ptr<core> core_;
    };
} // namespace avis::world

#endif
