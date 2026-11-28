#ifndef AVIS_WORLD_HOST_COORDINATOR_H
#define AVIS_WORLD_HOST_COORDINATOR_H

// The lockstep's phases across every host (docs/design/02a-world-host-protocol.md §3, §3.5, 02 §7.2, §8): a phase runs
// for every host concurrently, and the replies are combined in host-index order, never arrival order (03 §6). Each
// host's last outcome of the phase is kept, so a retry after host_unresponsive re-sends the pending phase to the
// silent hosts only; the others keep their results. waiting_for() feeds world_status (02 §5.11).
//
// Threads: the step executor starts at most one phase (advance, observe, retry) at a time and the next only after the
// previous one's completion. The completion runs on whichever thread completed the last host's phase. waiting_for()
// and pending() may be called from any thread.

#include "world/host_channel.h"

#include "avis/network/protocol/diagnostics.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world_host/lockstep.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace avis::world
{
    struct coordinated_host
    {
        std::string host_id; // the scenario's
        host_channel* channel = nullptr; // not owned; outlives the coordinator
    };

    // One host's part of a phase, in host-index order
    struct host_phase_result
    {
        phase_outcome outcome;
        network::protocol::world::step_status status = network::protocol::world::step_status::ok; // as below
        std::string message; // why, when status isn't ok
    };

    // A phase across every host
    struct phase_result
    {
        network::protocol::world_host::host_phase phase = network::protocol::world_host::host_phase::advance;
        std::uint64_t step = 0;
        // ok when every host replied ok for the step; otherwise the first host in host-index order that didn't:
        // - host_fault: its reply's host_fault, out_of_order or a step_index that isn't the step's, or a failed
        //   phase (a reply that doesn't decode, a failed query);
        // - host_unresponsive: silent for host_communication_timeout (resume() re-sends to it);
        // - host_lost: its session token disappeared.
        network::protocol::world::step_status status = network::protocol::world::step_status::ok;
        std::string host_id; // that host's
        std::string message;
        std::vector<host_phase_result> hosts; // in host-index order

        // The replies, in host-index order; only when status is ok
        std::vector<network::protocol::world_host::advance_reply> advance_replies() const;
        std::vector<network::protocol::world_host::observe_reply> observe_replies() const;
    };

    using phase_result_completion = std::move_only_function<void(phase_result)>;

    class host_coordinator
    {
    public:
        // The hosts in host-index order
        explicit host_coordinator(std::vector<coordinated_host> hosts);

        host_coordinator(const host_coordinator&) = delete;
        host_coordinator& operator=(const host_coordinator&) = delete;

        std::size_t host_count() const noexcept
        {
            return hosts_.size();
        }

        // advance k to every host. Without hosts it completes at once with ok.
        void advance(const network::protocol::world_host::advance_request& request, phase_result_completion done);

        // observe k to every host; requests[i] is host i's (its sensor ranges and contacts)
        void
            observe(std::vector<network::protocol::world_host::observe_request> requests, phase_result_completion done);

        // The pending phase again after a host_unresponsive result (02a §3.5): re-sent to the hosts that were
        // unresponsive only; every other host keeps its outcome. Without a pending phase, a world_fault result.
        void resume(phase_result_completion done);

        // The last phase's step and kind while it may be resumed: some host was unresponsive
        std::optional<std::pair<network::protocol::world_host::host_phase, std::uint64_t>> pending() const;

        // The hosts the phase in progress (or the pending one) waits for, in host-index order
        std::vector<network::protocol::waiting_host> waiting_for() const;

    private:
        void start(std::vector<std::size_t> hosts, bool retry);
        void finish_host(std::uint64_t generation, std::size_t index, phase_outcome outcome);

        std::vector<coordinated_host> hosts_;

        mutable std::mutex mutex_;
        std::uint64_t generation_ = 0; // a phase's completions from an earlier phase are dropped
        network::protocol::world_host::host_phase phase_ = network::protocol::world_host::host_phase::advance;
        std::uint64_t step_ = 0;
        bool running_ = false;
        bool resumable_ = false;
        std::vector<std::optional<phase_outcome>> outcomes_; // per host, in host-index order
        std::vector<bool> in_flight_;
        std::size_t remaining_ = 0;
        phase_result_completion done_;
        // What each host was sent, for the waiting_for phase
        std::vector<network::protocol::world_host::observe_request> observe_requests_;
        network::protocol::world_host::advance_request advance_request_;
    };

    // How a host's outcome reads in the step's status (phase_result's rules), and why
    host_phase_result
        judge(const phase_outcome& outcome, network::protocol::world_host::host_phase phase, std::uint64_t step);
} // namespace avis::world

#endif
