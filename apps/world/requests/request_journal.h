#ifndef AVIS_WORLD_REQUESTS_REQUEST_JOURNAL_H
#define AVIS_WORLD_REQUESTS_REQUEST_JOURNAL_H

// What the hosts' requests add to a step (docs/design/02a-world-host-protocol.md §6.1, §6.3): the privileged_use
// markers and the ideal_objects records. The request handlers write it, the step executor takes it when it publishes
// the step's scene stream, so both lie inside the step's range.
//
// - A use outside a step (a mesh fetched while loading, or between two steps) is marked in the next one.
// - A record needs its step in progress: an answer that comes too late for its step isn't given.
// - The order a step's entries come out in is the hosts' and the requests', never the arrival's.
//
// Threads: any. begin_step and end_step are the step executor's.

#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world_host/privileged.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::world
{
    struct loaded_run;

    struct step_requests
    {
        // One per host and privileged request it used, in host-index and then name order
        std::vector<network::protocol::timeline_event_entry> events;
        // In host-index and then request-index order
        std::vector<network::protocol::world_host::ideal_objects_record> objects;
    };

    class request_journal
    {
    public:
        // A new run, or none: everything is dropped. Entries of another run than this one are ignored.
        void reset(const loaded_run* run);

        void begin_step(std::uint64_t step);

        // Closes the step in progress and takes its entries
        step_requests end_step();

        // The step between begin_step and end_step
        std::optional<std::uint64_t> step_in_progress(const loaded_run* run) const;

        // The host used a privileged request; `host_index` is the run's
        void
            use(const loaded_run* run,
                std::size_t host_index,
                std::string_view host_id,
                network::protocol::entity_id vehicle,
                std::string_view request);

        // False, and nothing recorded, unless the record's step is in progress
        bool record(
            const loaded_run* run, std::size_t host_index, network::protocol::world_host::ideal_objects_record record);

    private:
        mutable std::mutex mutex_;
        const loaded_run* run_ = nullptr; // an identity, never read
        std::optional<std::uint64_t> step_;
        std::map<std::pair<std::size_t, std::string>, network::protocol::timeline_event_entry> uses_;
        // By host and request index; a request sent twice keeps both records
        std::multimap<std::pair<std::size_t, std::uint32_t>, network::protocol::world_host::ideal_objects_record>
            objects_;
    };
} // namespace avis::world

#endif
