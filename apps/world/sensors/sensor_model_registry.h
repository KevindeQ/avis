#ifndef AVIS_WORLD_SENSORS_SENSOR_MODEL_REGISTRY_H
#define AVIS_WORLD_SENSORS_SENSOR_MODEL_REGISTRY_H

// The sensor models a World offers (docs/design/05-world.md §8, 02a §4.2): what describe advertises and what
// subscribe checks a subscription against. A model is added by registering its descriptor here, without touching the
// executor or the protocol (05 §2.2, open/closed). The built-in ones are built_in_models.h's.
//
// Threads: filled by world_root before the World starts; read-only afterwards, from any thread.

#include "world/sensors/sensor_model.h"

#include "avis/error.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/simulation/parameter_schema.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world::sensors
{
    // What a model will actually deliver for a subscription (02a §4.3)
    struct effective_sensor
    {
        std::string parameters; // its effective parameters (YAML text)
        std::optional<network::protocol::world_host::camera_calibration> calibration; // cameras
        std::vector<std::string> warnings; // what it can't honour, and what it delivers instead
        std::vector<std::string> errors; // why it can't deliver at all: the subscription is refused
    };

    // The recorded frame a capture asks for (02a §9)
    struct recorded_request
    {
        const loaded_run& run;
        std::int64_t simulation_time_ns = 0;
        geo::rigid_transform pose; // the capture's: the recorded sensor is the one measuring nearest to it
        const network::protocol::world_host::kind_parameters& kind_parameters;
    };

    struct sensor_model_descriptor
    {
        network::protocol::world_host::sensor_model_info info; // as describe advertises it

        // The subscription as the model will deliver it on `world`, from its kind parameters and its parameters with
        // the schema's defaults filled in (YAML text). It may read files, nothing else. Empty for a model that honours
        // whatever its schema accepts; a camera's calibration is then the requested one.
        std::function<effective_sensor(
            const network::protocol::world_host::kind_parameters& kind_parameters,
            std::string_view parameters,
            const world_asset::manifest& world)>
            resolve;

        // The model, for a run (sensor_model.h). Empty for a catalogue entry without one (tests).
        std::function<result<sensor_model>(const sensor_creation& creation)> create;

        // For a model that serves recordings: the recorded frame of its kind, whose payload is empty when the recording
        // has none then. Fails when there's no recording. Empty otherwise.
        std::function<result<sensor_output>(const recorded_request& request)> recorded;

        // The radius of world around the sensor that its samples read (05 §8, its tile radius), from its effective
        // parameters (YAML text, the schema's fields filled in): a lidar's range. It sizes the active set (05 §5.2).
        // Empty, or nullopt, for a model that reads no tiles. A camera's comes from its kind parameter max_distance.
        std::function<std::optional<double>(std::string_view effective_parameters)> tile_radius;
    };

    class sensor_model_registry
    {
    public:
        struct entry
        {
            sensor_model_descriptor descriptor;
            simulation::parameter_schema schema; // descriptor.info.parameters_schema, parsed (15.7)
        };

        // Fails with generic_error_kind::invalid_configuration for an empty name, already_exists for a duplicate, and
        // with the schema's parse error (an empty schema is a model without parameters)
        result<void> add(sensor_model_descriptor descriptor);

        // nullptr when there's no model of that name
        const entry* find(std::string_view name) const noexcept;

        // By name
        std::span<const entry> entries() const noexcept
        {
            return entries_;
        }

        // describe's sensor models, by name
        std::vector<network::protocol::world_host::sensor_model_info> catalogue() const;

        bool empty() const noexcept
        {
            return entries_.empty();
        }

    private:
        std::vector<entry> entries_; // sorted by name
    };
} // namespace avis::world::sensors

#endif
