#ifndef AVIS_WORLD_SENSORS_SENSOR_MODEL_REGISTRY_H
#define AVIS_WORLD_SENSORS_SENSOR_MODEL_REGISTRY_H

// The sensor models a World offers (docs/design/05-world.md §8, 02a §4.2): what describe advertises and what
// subscribe checks a subscription against. A model is added by registering its descriptor here, without touching the
// executor or the protocol (05 §2.2, open/closed).
//
// Task 19.6 needs only what subscribe checks: the model's catalogue entry, its parsed parameter schema and the radius
// of world it reads. Task 19.11 adds creating the model itself from a subscription.
//
// Threads: filled by world_root before the World starts; read-only afterwards, from any thread.

#include "avis/error.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/simulation/parameter_schema.h"

#include <functional>
#include <optional>
#include <string_view>
#include <vector>

namespace avis::world::sensors
{
    struct sensor_model_descriptor
    {
        network::protocol::world_host::sensor_model_info info; // as describe advertises it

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
