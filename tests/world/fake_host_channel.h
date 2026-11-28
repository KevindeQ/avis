#ifndef AVIS_TESTS_WORLD_FAKE_HOST_CHANNEL_H
#define AVIS_TESTS_WORLD_FAKE_HOST_CHANNEL_H

// A host_channel without a network (docs/tasks/19-world.md §19.8): each phase of a step follows a script, its outcome
// (a reply, a fault, silence, a lost host) after a delay, on a thread of its own, so phases of several hosts overlap as
// they do over Zenoh. Without a script a phase replies ok: advance with the vehicle at t_k (its x the host's index, so
// replies can be told apart), observe with the stream range [10·index, 10·index + 1). Every call is recorded.
// set_drive gives advance's vehicle state instead (a host driving); on_call runs a test's check at each phase.

#include "world/host_channel.h"

#include "avis/network/protocol/world_host/lockstep.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace avis::tests
{
    struct fake_phase_script
    {
        std::chrono::milliseconds delay{ 0 };
        // nullopt: the default reply; otherwise this outcome (an unresponsive one waits for retry_pending)
        std::optional<world::phase_outcome> outcome;
        // What retry_pending gives after it: nullopt is the default reply
        std::optional<world::phase_outcome> retry_outcome;
        std::chrono::milliseconds retry_delay{ 0 };
    };

    struct fake_channel_call
    {
        network::protocol::world_host::host_phase phase = network::protocol::world_host::host_phase::advance;
        std::uint64_t step = 0;
        bool retry = false;
        std::chrono::steady_clock::time_point completed; // when its completion ran
    };

    class fake_host_channel final : public world::host_channel
    {
    public:
        explicit fake_host_channel(std::uint8_t index, bool debug_mode = false);
        ~fake_host_channel() override; // joins the phases' threads

        void script(network::protocol::world_host::host_phase phase, std::uint64_t step, fake_phase_script script);

        // The vehicle state of advance k's default reply, from k and t_k; before the first phase
        using drive_model = std::function<network::protocol::vehicle_state(std::uint64_t step, std::int64_t time_ns)>;
        void set_drive(drive_model drive);

        // Runs on the caller's thread at each advance, observe and retry_pending, before the phase completes; before
        // the first phase
        using call_hook = std::function<void(network::protocol::world_host::host_phase phase, std::uint64_t step)>;
        void on_call(call_hook hook);

        void advance(network::protocol::world_host::advance_request request, world::phase_completion done) override;
        void observe(network::protocol::world_host::observe_request request, world::phase_completion done) override;
        void retry_pending(world::phase_completion done) override;
        world::host_channel_status status() const override;

        std::vector<fake_channel_call> calls() const;
        // The observe requests it got, in order
        std::vector<network::protocol::world_host::observe_request> observe_requests() const;

    private:
        void complete_later(
            std::size_t call,
            std::chrono::milliseconds delay,
            world::phase_completion done,
            world::phase_outcome outcome);
        world::phase_outcome default_outcome(
            network::protocol::world_host::host_phase phase, std::uint64_t step, std::int64_t time_ns) const;

        std::uint8_t index_;
        bool debug_mode_;
        drive_model drive_;
        call_hook on_call_;
        mutable std::mutex mutex_;
        std::map<std::pair<network::protocol::world_host::host_phase, std::uint64_t>, fake_phase_script> scripts_;
        std::vector<fake_channel_call> calls_;
        std::vector<network::protocol::world_host::observe_request> observes_;
        // The pending phase after an unresponsive outcome
        std::optional<std::pair<network::protocol::world_host::host_phase, std::uint64_t>> pending_;
        std::int64_t pending_time_ns_ = 0;
        std::vector<std::jthread> threads_;
    };
} // namespace avis::tests

#endif
