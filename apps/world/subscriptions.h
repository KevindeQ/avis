#ifndef AVIS_WORLD_SUBSCRIPTIONS_H
#define AVIS_WORLD_SUBSCRIPTIONS_H

// A host's subscribe (docs/design/02a-world-host-protocol.md §4.5, 05 §4 step 6): every sensor of the host setup
// checked against the sensor-model registry and the world, with its effective parameters, capture schedule, id, key
// and seed. No thread, no network (the key is only a string).

#include "world/sensors/capture_schedule.h"
#include "world/sensors/sensor_model_registry.h"

#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/world_host/registration.h"
#include "avis/world_asset/manifest.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace avis::world
{
    // A subscribed sensor, fixed for the run (D-232)
    struct run_sensor
    {
        std::string name;
        std::uint32_t sensor_id = 0; // its index in the subscribe request
        std::string key; // network::keys::sensor
        network::protocol::world_host::sensor_kind kind = network::protocol::world_host::sensor_kind::camera;
        std::string model;
        network::protocol::world_host::pose_binding pose_binding = network::protocol::world_host::pose_binding::vehicle;
        network::protocol::pose mount;
        network::protocol::world_host::kind_parameters kind_parameters;
        std::string parameters; // the model's effective parameters (validate_parameters' effective_yaml)
        std::string effective_parameters; // what the reply says (effective_parameters_text)
        sensors::capture_schedule schedule;
        std::uint64_t seed = 0; // simulation::sensor_seed(host seed, name) (14.7)
        std::optional<network::protocol::world_host::camera_calibration> calibration; // cameras: the effective one
        // The world it reads around itself (05 §5.2): a lidar's range from its model, a camera's max_distance (the
        // far ring's, uncapped); nullopt for a sensor that reads no tiles
        std::optional<double> radius_m;
    };

    struct subscription_context
    {
        std::string session_id;
        std::string world_id; // the World's id, in the sensor keys
        std::string host_id;
        std::uint64_t host_seed = 0; // simulation::host_seed(random_seed, host_id)
        std::int64_t step_ns = 0; // the run's Δt
        const sensors::sensor_model_registry* registry = nullptr;
        const world_asset::manifest* world = nullptr; // the loaded world, for the content a model needs
    };

    struct subscription_outcome
    {
        network::protocol::world_host::subscribe_reply reply;
        std::vector<run_sensor> sensors; // in request order when ok; empty when refused
    };

    // Checks every sensor (02a §4.5): a unique, non-empty name; a known model of the sensor's kind serving its pose
    // binding; the world content the model needs (02a §4.2); a unit mount orientation; a positive rate (the model's
    // default_rate_hz when none is given); camera kind parameters with a positive max_distance; the parameters
    // against the model's schema (15.7); whether the model can deliver it at all. Then the effective parameters, the
    // capture schedule (a rate above the step rate is clamped, with a warning, A-91), sensor_id (the request index),
    // the key and the seed. Any error refuses the whole subscription, with every error's diagnostic; warnings stay on
    // their sensor.
    subscription_outcome subscribe_sensors(
        const network::protocol::world_host::subscribe_request& request, const subscription_context& context);

    // effective_parameters as the reply gives it: the capture schedule as it will be, then the model's effective
    // parameters under `parameters`:
    //   rate_hz: 50
    //   phase_ns: 0
    //   parameters:
    //     range: 120
    std::string effective_parameters_text(const sensors::capture_schedule& schedule, std::string_view parameters);
} // namespace avis::world

#endif
