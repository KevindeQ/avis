#ifndef AVIS_WORLD_SENSORS_SENSOR_MODEL_H
#define AVIS_WORLD_SENSORS_SENSOR_MODEL_H

// What a sensor model is to the World (docs/design/05-world.md §8): created from a subscription and its validated
// parameters, it produces a sample for a pose and state k. Its world-content needs, its tile radius and what it will
// actually deliver are its descriptor's (sensor_model_registry.h): subscribe needs them before a model exists.
//
// A model is one of two:
// - cpu_sensor_model produces its sample at once;
// - gpu_sensor_model records its work into the step's one submission (sensor_gpu) and reads its sample back once the
//   submission has completed.
// It fills only its payload, its status and, when it isn't the capture's, its pose: the sensor_producer sets the
// sample's header, its sequence and the markers.
//
// A sample depends on the subscription, the composed states and the sensor's seed, never on how often the model was
// called before (02a §4.5). A model may remember what it warned about, so a lasting disagreement is one marker.
//
// Threads: the step executor's, one call at a time.

#include "world/composed_state.h"

#include "avis/error.h"
#include "avis/geo/frames.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/rhi/types.h"
#include "avis/world_asset/manifest.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace avis::rhi
{
    template<queue_type>
    class command_recorder;
} // namespace avis::rhi

namespace avis::world
{
    struct loaded_run; // run_loader.h
    struct run_sensor; // subscriptions.h
} // namespace avis::world

namespace avis::world::sensors
{
    // What a model is created from; the references outlive the creation only
    struct sensor_creation
    {
        const run_sensor& sensor; // its subscription: effective parameters, kind parameters, mount, seed
        const geo::run_frame& frame;
        const world_asset::manifest& world;
        const loaded_run& run; // its window and routes, for what was recorded
        std::int64_t timestep_ns = 0;
    };

    // A capture that's due
    struct sensor_capture
    {
        const composed_state& state; // k
        const composed_state* previous = nullptr; // k−1; null at step 0
        // The subscriber's vehicle in state.vehicles; past them for a one-shot capture, which has no host (02a §9) and
        // whose binding is world
        std::size_t host_index = 0;
        geo::rigid_transform pose; // the sensor frame in the run frame
    };

    using sample_payload = std::variant<
        network::protocol::world_host::camera_image,
        network::protocol::world_host::lidar_points,
        network::protocol::world_host::gnss_imu_record>;

    struct sensor_output
    {
        // Of the model's kind, without its header; nullopt: the capture gave nothing (no_data, 02a §5.2)
        std::optional<sample_payload> payload;
        network::protocol::world_host::sample_status status = network::protocol::world_host::sample_status::ok;
        std::string status_message;
        std::vector<std::string> warnings; // each a `warning` marker
        // The header's sensor_pose, for a sample that wasn't measured at the capture's
        std::optional<geo::rigid_transform> pose;
    };

    class cpu_sensor_model
    {
    public:
        virtual ~cpu_sensor_model() = default;

        virtual result<sensor_output> produce(const sensor_capture& capture) = 0;
    };

    using sensor_recorder = rhi::command_recorder<rhi::queue_type::compute>;

    // What a GPU model records with: an open command list, and the step's top level, built earlier in the list and
    // readable by compute shaders (acceleration_scene.h)
    struct sensor_pass
    {
        sensor_recorder& commands;
        rhi::bindless_index top_level; // SRV
        rhi::bindless_index instances; // SRV of the instance records, by instance id
    };

    class gpu_sensor_model
    {
    public:
        virtual ~gpu_sensor_model() = default;

        virtual result<void> record_gpu_work(const sensor_capture& capture, const sensor_pass& pass) = 0;

        // After the submission with the recorded work has completed
        virtual result<sensor_output> finish(const sensor_capture& capture) = 0;
    };

    using sensor_model = std::variant<std::unique_ptr<cpu_sensor_model>, std::unique_ptr<gpu_sensor_model>>;

    // The step's one GPU submission, shared by the GPU models of every host (05 §3): acceleration_scene
    class sensor_gpu
    {
    public:
        using record_function = std::function<result<void>(const sensor_pass& pass)>;

        virtual ~sensor_gpu() = default;

        // Opens a command list, builds the state's top level and records into it, submits it and waits for it. The
        // step's list isn't submitted when `record` fails.
        virtual result<void> submit(const composed_state& state, const record_function& record) = 0;
    };
} // namespace avis::world::sensors

#endif
