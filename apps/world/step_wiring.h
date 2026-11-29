#ifndef AVIS_WORLD_STEP_WIRING_H
#define AVIS_WORLD_STEP_WIRING_H

// What a run's steps are wired to (docs/design/05-world.md §2.2, §3): the step executor orders the pipeline and calls
// these, and nothing else. step_wiring makes them once per run, at step 0, when the hosts and their subscriptions are
// fixed; world_root's makes the Zenoh channels and sinks, a test's makes fakes (dependency inversion, abstract
// factory).
//
// - host_channel per host (host_channel.h), its timeouts on the executor's queue;
// - scene_sink and sample_sink (scene_sink.h);
// - contact_stage: step 3's contacts and drivable area (contacts.h's contact_checker). None: no contacts, every
//   vehicle on drivable ground;
// - sensor_stage: step 4's samples (sensors/sensor_producer.h). None: no sensor produces, so every subscribed
//   sensor's range is empty;
// - capture_stage: one-shot captures against the committed state (sensors/sensor_capturer.h), which shares the sensor
//   stage's GPU scene.
//
// Threads: the stages are called on the step executor's thread, one at a time.

#include "application/work_queue.h"
#include "world/composed_state.h"
#include "world/host_channel.h"
#include "world/run_loader.h"
#include "world/scene_sink.h"
#include "world/subscriptions.h"
#include "world/vehicle_registration.h"

#include "avis/error.h"
#include "avis/network/message_buffer.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/scene_stream.h"
#include "avis/network/protocol/world_host/capture.h"
#include "avis/network/protocol/world_host/lockstep.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/network/protocol/world_host/world_services.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world
{
    // ---- Step 3: contacts and the drivable area (05 §7)

    struct vehicle_contacts
    {
        std::vector<network::protocol::world_host::contact> contacts;
        bool on_drivable = true;
        bool no_ground = false; // a footprint corner has no ground
    };

    class contact_stage
    {
    public:
        virtual ~contact_stage() = default;

        // Every vehicle's contacts in `state` (its contacts still empty), in host-index order. Fails with a tile's
        // load error only: the step's data_error (05 §11).
        virtual result<std::vector<vehicle_contacts>> check(const composed_state& state) = 0;
    };

    // ---- Step 4: the lockstep sensors' samples at t_k (05 §8, 02a §5)

    struct produced_sample
    {
        std::string key; // the sensor's (run_sensor::key)
        network::message_buffer frame; // framed, its sample sequence in the header
    };

    struct sensor_step
    {
        // Per host in host-index order, every subscribed sensor's range of this step (first == end: no sample)
        std::vector<std::vector<network::protocol::world_host::sensor_range>> ranges;
        std::vector<produced_sample> samples; // in publication order
        std::vector<network::protocol::timeline_event_entry> events; // the sensors' markers
    };

    class sensor_stage
    {
    public:
        virtual ~sensor_stage() = default;

        // The samples due at state k; a failure is the step's world_fault (or data_error for a tile)
        virtual result<sensor_step> produce(const composed_state& state) = 0;
    };

    // ---- A one-shot capture (02a §9)

    struct captured_frame
    {
        network::protocol::world_host::sensor_sample_header header;
        network::message_buffer frame; // framed, of the kind's payload message, sequence 0
    };

    struct capture_outcome
    {
        network::protocol::world_host::request_status status = network::protocol::world_host::request_status::ok;
        std::vector<network::protocol::diagnostic> diagnostics;
        std::optional<captured_frame> sample; // with ok
        std::optional<captured_frame> recorded; // when asked for and there's one
    };

    class capture_stage
    {
    public:
        virtual ~capture_stage() = default;

        // Against a committed state; never changes what the steps give
        virtual capture_outcome
            capture(const network::protocol::world_host::capture_request& request, const composed_state& committed) = 0;
    };

    // ---- The run, as the wiring sees it

    struct wired_host
    {
        const run_host* host = nullptr; // the load's
        const registered_vehicle* vehicle = nullptr; // its registration
        std::span<const run_sensor> sensors; // its subscription
    };

    struct wired_run
    {
        std::string_view session_id;
        std::string_view world_id;
        const loaded_run* run = nullptr;
        std::span<const wired_host> hosts; // in host-index order
    };

    class step_wiring
    {
    public:
        virtual ~step_wiring() = default;

        virtual result<std::unique_ptr<host_channel>>
            host_channel_for(const wired_run& run, std::size_t host_index, application::work_queue& timers) = 0;
        virtual result<std::unique_ptr<scene_sink>> scene_sink_for(const wired_run& run) = 0;
        virtual result<std::unique_ptr<sample_sink>> sample_sink_for(const wired_run& run) = 0;

        // Null for none (above)
        virtual result<std::unique_ptr<contact_stage>> contact_stage_for(const wired_run& /*run*/)
        {
            return nullptr;
        }

        virtual result<std::unique_ptr<sensor_stage>> sensor_stage_for(const wired_run& /*run*/)
        {
            return nullptr;
        }

        // None: every capture fails
        virtual result<std::unique_ptr<capture_stage>> capture_stage_for(const wired_run& /*run*/)
        {
            return nullptr;
        }
    };
} // namespace avis::world

#endif
