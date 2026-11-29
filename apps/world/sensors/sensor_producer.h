#ifndef AVIS_WORLD_SENSORS_SENSOR_PRODUCER_H
#define AVIS_WORLD_SENSORS_SENSOR_PRODUCER_H

// Step 4 of 05 §3, the lockstep samples at t_k: sensor_producer is the step executor's sensor_stage (step_wiring.h). It
// creates every subscribed sensor's model from the registry once per run, and each step produces the samples whose
// capture is due (capture_schedule.h) at the pose their binding gives (02a §4.4), in host-index and then sensor order.
//
// - It fills each sample's header (02a §5.1) and frames it with its sensor's sample sequence, from 0 in each run; the
//   ranges list every subscribed sensor (02a §5.2). A capture that gives nothing is published as no_data.
// - The GPU models of every host record into one submission.
// - Markers: a model's warnings (warning), and a sensor whose status becomes degraded or no_data (sensor_degraded,
//   sensor_no_data), each named after the sensor.
//
// A failing model fails the step, and no sequence moves.
//
// Thread: the step executor's.

#include "world/sensors/sensor_model.h"
#include "world/sensors/sensor_model_registry.h"
#include "world/step_wiring.h"
#include "world/subscriptions.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace avis::world::sensors
{
    class sensor_producer final : public sensor_stage
    {
    public:
        // The run's models. Fails with logic_error for a model the registry doesn't have or can't create, and for a
        // GPU model without `gpu`; with the model's error otherwise.
        static result<std::unique_ptr<sensor_producer>> create(
            const sensor_model_registry& registry, const wired_run& run, std::shared_ptr<sensor_gpu> gpu = nullptr);

        // The steps in order, one call each
        result<sensor_step> produce(const composed_state& state) override;

    private:
        struct producing_sensor
        {
            run_sensor subscription;
            sensor_model model;
            std::uint64_t next_sequence = 0;
            network::protocol::world_host::sample_status status = network::protocol::world_host::sample_status::ok;
        };

        explicit sensor_producer(std::shared_ptr<sensor_gpu> gpu) noexcept : gpu_{ std::move(gpu) } {}

        std::shared_ptr<sensor_gpu> gpu_; // null without GPU models
        std::vector<std::vector<producing_sensor>> hosts_; // in host-index order
        std::optional<composed_state> previous_; // the last produced state
    };

    // The sensor frame in the run frame: a vehicle's mount at the vehicle's pose, or a world mount itself
    geo::rigid_transform sensor_pose(const run_sensor& sensor, const network::protocol::pose& vehicle);
} // namespace avis::world::sensors

#endif
