#ifndef AVIS_WORLD_SENSORS_SAMPLE_PUBLISHER_H
#define AVIS_WORLD_SENSORS_SAMPLE_PUBLISHER_H

// The lockstep samples over Zenoh (docs/design/02a-world-host-protocol.md §5, 02 §2.1): one publisher per sensor key
// avis/{session}/world/{world_id}/sensor/{host_id}/{sensor_id}, reliable and blocking, its payloads in shared memory
// when zenoh.shared_memory.enabled is set. They're all declared when the run is wired, before its first sample. A
// sample that isn't published is logged on the "world" logger: the host's phase 2 waits for its sequence, and a retry
// publishes it again (02a §3.5).
//
// Threads: the step executor's.

#include "world/scene_sink.h"
#include "world/step_wiring.h"

#include "avis/error.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/network/publisher.h"
#include "avis/network/session.h"

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>

namespace avis::world::sensors
{
    class sample_publisher final : public sample_sink
    {
    public:
        // Every subscribed sensor's publisher; the session's declaration errors. The session outlives it.
        static result<std::unique_ptr<sample_publisher>> create(network::session& session, const wired_run& run);

        // A key that isn't one of the run's sensors' is logged and dropped
        void publish(std::string_view key, std::span<const std::byte> frame) override;

    private:
        explicit sample_publisher(network::session& session) noexcept : session_{ session } {}

        result<void> put(network::publisher& publisher, std::span<const std::byte> frame);

        network::session& session_;
        std::map<std::string, network::publisher, std::less<>> publishers_;
    };

    // The World's own choice of an image's encoding for a host (02a §5.4, D-234), the same pixels either way: raw for
    // a host on this machine, qoi across a LAN for the formats it has. For task 22's cameras; lidar points are always
    // their own encoding.
    network::protocol::world_host::image_encoding
        image_encoding_for(bool local_host, network::protocol::world_host::pixel_format format) noexcept;
} // namespace avis::world::sensors

#endif
