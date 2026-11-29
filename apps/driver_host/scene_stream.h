#ifndef AVIS_DRIVER_HOST_SCENE_STREAM_H
#define AVIS_DRIVER_HOST_SCENE_STREAM_H

// The host's scene stream over Zenoh (docs/design/02-communication.md §3, §6): one publisher per channel
// avis/{session}/host/{host_id}/scene/{channel}, reliable and blocking, declared with the run. A put that fails is
// logged: the Workbench's commit waits for the missing sequence, and a retry publishes it again (02 §7.3).
//
// Threads: the step executor's.

#include "driver_host/run_executor.h"

#include "avis/error.h"
#include "avis/network/key_expressions.h"
#include "avis/network/message_buffer.h"
#include "avis/network/publisher.h"
#include "avis/network/session.h"

#include <span>
#include <vector>

namespace avis::driver_host
{
    // One message of the stream
    struct stream_frame
    {
        network::keys::host_scene_channel channel = network::keys::host_scene_channel::entity;
        network::message_buffer frame; // framed, its stream sequence in the header
    };

    class scene_stream
    {
    public:
        // invalid_key_expression for ids that make no key, and the session's declaration errors. The session outlives
        // it.
        static result<scene_stream> create(network::session& session, const run_binding& binding);

        // In order. The frames stay the caller's, so a repeat publishes the same bytes.
        void publish(std::span<const stream_frame> frames);

    private:
        scene_stream() = default;

        std::vector<network::publisher> publishers_; // by channel
    };
} // namespace avis::driver_host

#endif
