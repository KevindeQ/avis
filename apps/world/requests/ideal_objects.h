#ifndef AVIS_WORLD_REQUESTS_IDEAL_OBJECTS_H
#define AVIS_WORLD_REQUESTS_IDEAL_OBJECTS_H

// ideal_objects (docs/design/02a-world-host-protocol.md §6.3, D-229): the actors and the other hosted vehicles of the
// host's visibility group, from the latest composed state (k−1 in phase 1 of step k, k in phase 2).
//
// - A box within the range counts, its centre from the origin.
// - occlusion mesh: rays from the origin to the box's sample points (a 3×3×3 grid over nine tenths of it, without its
//   centre); one arrives when it meets nothing nearer than its point, or the object itself. The own vehicle never
//   hides anything; without an origin the rays start at the top of its contact mesh's bounds. The range is at most the
//   active radius R, with a diagnostic when more was asked for (D-245).
// - A track_id is the object's entity id: unique in the run, and the same for the run. A hosted vehicle's box is its
//   contact mesh's bounds, its class car. An added actor counts as a stationary one.
// - Velocity and acceleration are over ground, along the frame's axes; a recorded actor's are its track's (motion_of).
// - Noise is seeded by the host's seed, the step, the request index and the object, so it depends on no other object;
//   the size bias by the host's seed and the object only. Confidence is 1 − dropout_probability with it.
//
// Every answer is recorded for the step (request_journal.h); a request whose prefix isn't of the step in progress isn't
// answered.
//
// Threads: the request threads, one request per host at a time.

#include "world/requests/request_handler.h"
#include "world/requests/request_journal.h"
#include "world/step_bvh.h"

#include "avis/network/protocol/world_host/privileged.h"

#include <array>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>

namespace avis::world
{
    // The answer alone, for a host of the run; `bvh` is the state's
    network::protocol::world_host::ideal_objects_reply ideal_objects_of(
        const network::protocol::world_host::ideal_objects_request& request,
        const run_view& view,
        std::size_t host_index,
        const composed_state& state,
        const geometry::two_level_bvh& bvh);

    class ideal_objects_handler final :
        public message_handler<
            network::protocol::world_host::ideal_objects_request,
            network::protocol::world_host::ideal_objects_reply>
    {
    public:
        ideal_objects_handler(const run_access& access, request_journal& journal) noexcept :
            access_{ access },
            journal_{ journal }
        {}

        std::string_view name() const noexcept override
        {
            return "ideal_objects";
        }

        std::optional<request_lane> lane_of(const request_type& request) const override;

        reply_type reply_to(const request_type& request) override;

    private:
        std::shared_ptr<const geometry::two_level_bvh>
            bvh_of(const std::shared_ptr<const run_view>& view, const std::shared_ptr<const composed_state>& state);

        const run_access& access_;
        request_journal& journal_;

        std::mutex mutex_;
        // The run's shapes and the last state's BVH, kept alive by what they're of
        std::shared_ptr<const run_view> shapes_of_;
        step_shapes shapes_;
        std::shared_ptr<const composed_state> bvh_state_;
        std::shared_ptr<const geometry::two_level_bvh> bvh_;
    };
} // namespace avis::world

#endif
