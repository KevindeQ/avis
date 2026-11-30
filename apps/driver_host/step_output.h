#ifndef AVIS_DRIVER_HOST_STEP_OUTPUT_H
#define AVIS_DRIVER_HOST_STEP_OUTPUT_H

// The output side of a step, as the step executor sees it (docs/design/05a-driver-host.md §6, 02 §6): what a model
// wrote and drew through belief_writer, debug_draw, signal_sink and event_sink becomes the step's scene stream
// messages. The executor publishes them and keeps them for a repeat (02a §3.5). The host's implementation is
// belief_publisher.
//
// Threads: the step executor's, except known_layers.

#include "driver_host/scene_stream.h"

#include "avis/error.h"
#include "avis/network/protocol/common_types.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::driver_host
{
    class step_output
    {
    public:
        virtual ~step_output() = default;

        // A load, before the model is created: an empty scene. What the model writes from here on belongs to step 0.
        // host_id is the host's in the session, which its events name.
        virtual void
            start_run(std::string_view host_id, std::uint8_t host_index, network::protocol::entity_id vehicle) = 0;

        // The debug layers to publish: for the load, and then before each advance (02 §5.9)
        virtual void enable_layers(std::span<const std::string> layers) = 0;

        // Step `step`'s messages, after the model's observe: in 02 §6's order, framed with the sequences from
        // `first_sequence` on. An error is a mistake of the model's (non-finite numbers, indices out of range, an
        // entity that doesn't exist), which makes the step a host_fault.
        virtual result<std::vector<stream_frame>> finish_step(std::uint64_t step, std::uint64_t first_sequence) = 0;

        // Every layer name the model has used in this run. Any thread.
        virtual std::vector<std::string> known_layers() const = 0;
    };
} // namespace avis::driver_host

#endif
