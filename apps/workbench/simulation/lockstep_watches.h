#ifndef AVIS_WORKBENCH_SIMULATION_LOCKSTEP_WATCHES_H
#define AVIS_WORKBENCH_SIMULATION_LOCKSTEP_WATCHES_H

// What the lockstep coordinator hears besides replies, over the network layer (docs/design/02-communication.md §5.11,
// §8; docs/tasks/12-workbench.md §12.19): the World's world_status, each host's host_status, and their liveliness:
// the World's token (avis/world/{world_id}) and each host's session token (avis/{session}/host/{host_id}, under its
// scenario id). Everything is forwarded to the coordinator's report_* calls on Zenoh's threads.

#include "simulation/lockstep_coordinator.h"

#include "avis/error.h"
#include "avis/network/liveliness.h"
#include "avis/network/session.h"
#include "avis/network/subscriber.h"

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::workbench::simulation
{
    class lockstep_watches
    {
    public:
        // host_ids: the scenario's ids, in the coordinator's order. The session and the coordinator outlive the
        // watches. invalid_key_expression for ids that make no key, and the session's declaration errors.
        static result<std::unique_ptr<lockstep_watches>> declare(
            network::session& session,
            std::string_view session_id,
            std::string_view world_id,
            std::span<const std::string> host_ids,
            lockstep_coordinator& coordinator);

        lockstep_watches(const lockstep_watches&) = delete;
        lockstep_watches& operator=(const lockstep_watches&) = delete;

    private:
        lockstep_watches() = default;

        std::vector<network::subscriber> subscribers_;
        std::vector<network::liveliness_watch> watches_;
    };
} // namespace avis::workbench::simulation

#endif
