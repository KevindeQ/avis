#ifndef AVIS_DRIVER_HOST_RUN_LOAD_H
#define AVIS_DRIVER_HOST_RUN_LOAD_H

// Loading a run (docs/design/02a-world-host-protocol.md §3.1, 02 §5.8, 05a §4): the host setup is parsed and checked,
// its model created with the merged parameters and reset to the initial state, the vehicle registered and the sensors
// subscribed with the World. Any failure leaves no run, and the instance made is destroyed.

#include "driver_host/model/context.h"
#include "driver_host/model/model.h"
#include "driver_host/model/registry.h"
#include "driver_host/run_executor.h"
#include "driver_host/sample_receiver.h"
#include "driver_host/scene_stream.h"
#include "driver_host/step_output.h"
#include "driver_host/tile_payload_cache.h"
#include "driver_host/world_connection.h"
#include "driver_host/zenoh_world_client.h"

#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/network/session.h"
#include "avis/simulation/run_files.h"

#include <stdexec/execution.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace avis::driver_host
{
    // Where a model's output goes; outlives the runs
    struct output_interfaces
    {
        model::belief_writer* belief = nullptr;
        model::debug_draw* debug = nullptr;
        model::signal_sink* signals = nullptr;
        model::event_sink* events = nullptr;
        step_output* steps = nullptr; // what the others wrote, by step
    };

    struct load_environment
    {
        network::session* session = nullptr;
        const model::model_registry* models = nullptr;
        output_interfaces output;
        tile_payload_cache* tiles = nullptr;
        std::vector<std::string> enabled_layers;
        unsigned suggested_thread_count = 1; // for a model's own threads (05a §5.1)
        stdexec::inplace_stop_token stop; // ends a World request in progress
    };

    // A run, the step executor's: at step 0 when loaded
    struct loaded_run
    {
        run_binding binding;
        world_connection world;
        simulation::host_setup setup;
        std::uint8_t host_index = 0;
        std::int64_t timestep_ns = 0;
        std::uint64_t step_count = 0;
        network::protocol::entity_id vehicle_entity = network::protocol::no_entity;
        network::protocol::vehicle_state initial_state;

        // In the setup's order
        std::vector<network::protocol::world_host::sensor_subscription> subscriptions;
        std::vector<network::protocol::world_host::subscribed_sensor> sensors;

        std::unique_ptr<sample_receiver> samples;
        std::optional<scene_stream> stream;

        network::protocol::vehicle_state last_state; // the step's last advanced; the initial one before step 0
        // What the last observe published, for a repeat (02a §3.5)
        std::vector<stream_frame> published;
        std::uint64_t published_step = 0;
        std::uint64_t next_sequence = 0; // of the stream

        // The model goes before its context, and that before the client it asks the World through
        std::unique_ptr<zenoh_world_client> client;
        std::unique_ptr<model::context> context;
        std::unique_ptr<model::driving_model> model;
    };

    struct load_outcome
    {
        network::protocol::host::load_reply reply;
        std::unique_ptr<loaded_run> run; // set when the reply's status is ok
    };

    // On the step executor: it calls the model and waits for the World
    load_outcome load_run(
        const run_binding& binding, network::protocol::host::load_request request, const load_environment& environment);
} // namespace avis::driver_host

#endif
