#ifndef AVIS_WORLD_REQUESTS_RUN_ACCESS_H
#define AVIS_WORLD_REQUESTS_RUN_ACCESS_H

// What the request handlers see of the run (docs/design/05-world.md §2.2, §3.1): the interface they own and the step
// executor implements. A run_view is an immutable snapshot, replaced when the run loads, a host registers or the
// active radius is fixed; a handler that holds one keeps the run's data alive past an unload.
//
// Threads: any. capture's completion runs on the step executor's thread; it's destroyed without a call when the
// executor stops first.

#include "world/composed_state.h"
#include "world/run_loader.h"
#include "world/step_wiring.h"
#include "world/vehicle_registration.h"

#include "avis/network/protocol/world_host/capture.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world
{
    struct run_view
    {
        std::string session_id;
        std::shared_ptr<const loaded_run> run;
        // In host-index order; null until the host has registered
        std::vector<std::shared_ptr<const registered_vehicle>> vehicles;
        std::optional<double> active_radius_m; // R, once every host has subscribed

        // The host's index, or nullopt when the run doesn't have it
        std::optional<std::size_t> find(const std::string_view host_id) const noexcept
        {
            for (std::size_t i = 0; i < run->hosts.size(); ++i)
            {
                if (run->hosts[i].request.host_id == host_id)
                {
                    return i;
                }
            }
            return std::nullopt;
        }
    };

    class run_access
    {
    public:
        using capture_completion = std::move_only_function<void(capture_outcome)>;

        virtual ~run_access() = default;

        // Null without a run
        virtual std::shared_ptr<const run_view> view() const = 0;

        // The latest composed state (05 §3.1); null before step 0's
        virtual std::shared_ptr<const composed_state> latest_state() const = 0;

        // A one-shot capture against the last committed state (02a §9), between two stages of the step pipeline
        virtual void capture(network::protocol::world_host::capture_request request, capture_completion done) = 0;
    };
} // namespace avis::world

#endif
