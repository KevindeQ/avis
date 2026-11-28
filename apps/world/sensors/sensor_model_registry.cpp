#include "world/sensors/sensor_model_registry.h"

#include <algorithm>
#include <format>
#include <string>
#include <utility>

namespace avis::world::sensors
{
    result<void> sensor_model_registry::add(sensor_model_descriptor descriptor)
    {
        const std::string& name = descriptor.info.name;
        if (name.empty())
        {
            return std::unexpected{ make_error(
                generic_error_kind::invalid_configuration, "a sensor model needs a name") };
        }
        const auto at = std::ranges::lower_bound(
            entries_,
            name,
            std::ranges::less{},
            [](const entry& e) -> const std::string& { return e.descriptor.info.name; });
        if (at != entries_.end() && at->descriptor.info.name == name)
        {
            return std::unexpected{ make_error(
                generic_error_kind::already_exists, std::format("the sensor model '{}' is registered twice", name)) };
        }
        simulation::parameter_schema schema;
        if (!descriptor.info.parameters_schema.empty())
        {
            auto parsed = simulation::parse_parameter_schema(descriptor.info.parameters_schema);
            if (!parsed)
            {
                error failure = std::move(parsed).error();
                failure.message = std::format("the sensor model '{}': {}", name, failure.message);
                return std::unexpected{ std::move(failure) };
            }
            schema = std::move(*parsed);
        }
        entries_.insert(at, entry{ .descriptor = std::move(descriptor), .schema = std::move(schema) });
        return {};
    }

    const sensor_model_registry::entry* sensor_model_registry::find(const std::string_view name) const noexcept
    {
        const auto at = std::ranges::lower_bound(
            entries_,
            name,
            std::ranges::less{},
            [](const entry& e) -> std::string_view { return e.descriptor.info.name; });
        return at != entries_.end() && at->descriptor.info.name == name ? &*at : nullptr;
    }

    std::vector<network::protocol::world_host::sensor_model_info> sensor_model_registry::catalogue() const
    {
        std::vector<network::protocol::world_host::sensor_model_info> models;
        models.reserve(entries_.size());
        for (const entry& e : entries_)
        {
            models.push_back(e.descriptor.info);
        }
        return models;
    }
} // namespace avis::world::sensors
