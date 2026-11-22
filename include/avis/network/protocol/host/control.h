#ifndef AVIS_NETWORK_PROTOCOL_HOST_CONTROL_H
#define AVIS_NETWORK_PROTOCOL_HOST_CONTROL_H

// Workbench → host configuration (docs/design/02-communication.md §5.8, §5.9; docs/tasks/13-network.md §13.11): load,
// unload, layers.

#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/connection.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/network/serializer.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace avis::network::protocol::host
{
    // ---- load (02 §5.8): bulk-request class, since it carries the vehicle's meshes

    struct load_request
    {
        static constexpr message_type type = message_type::host_load_request;

        std::string host_setup; // YAML text (04 §2.4)
        std::vector<std::uint8_t> contact_mesh; // glTF, checked against its pinned hash by the Workbench
        std::optional<std::vector<std::uint8_t>> display_model; // glTF
        std::string world_id; // the World to work with in this session
        std::uint8_t host_index = 0; // from the World's load
        std::uint64_t random_seed = 0; // SplitMix64(scenario seed, xxh3(host_id)) (03 §6)
        std::int64_t timestep_ns = 0;
        std::uint64_t step_count = 0;
        protocol::run_frame run_frame; // from the World's load reply
        entity_id vehicle_entity = no_entity; // from the World's load reply
        vehicle_state initial_state; // from the World's load reply
        std::optional<std::string> route; // the route the scenario assigns
        std::vector<std::string> enabled_layers; // the debug layers to publish

        template<typename View>
        void serialize(View& view)
        {
            view.field(host_setup);
            view.field(contact_mesh);
            view.field(display_model);
            view.field(world_id);
            view.field(host_index);
            view.field(random_seed);
            view.field(timestep_ns);
            view.field(step_count);
            view.field(run_frame);
            view.field(vehicle_entity);
            view.field(initial_state);
            view.field(route);
            view.field(enabled_layers);
        }
    };

    enum class load_status : std::uint8_t
    {
        ok,
        model_not_found,
        invalid_parameters,
        invalid_setup,
        world_refused,
        load_failed
    };

    constexpr enum_range<load_status> enum_values(load_status) noexcept
    {
        return { load_status::ok, load_status::load_failed };
    }

    // One effective subscription, as the World answered it (02a §4.5)
    struct loaded_sensor
    {
        std::string name; // the host setup's name for it
        std::uint32_t sensor_id = 0;
        std::string key; // its sample key
        world_host::sensor_kind kind = world_host::sensor_kind::camera;
        std::string model;
        std::string effective_parameters; // YAML text
        std::optional<world_host::camera_calibration> calibration; // cameras

        template<typename View>
        void serialize(View& view)
        {
            view.field(name);
            view.field(sensor_id);
            view.field(key);
            view.field(kind);
            view.field(model);
            view.field(effective_parameters);
            view.field(calibration);
        }
    };

    struct load_reply
    {
        static constexpr message_type type = message_type::host_load_reply;

        load_status status = load_status::ok;
        std::string message;
        std::vector<diagnostic> diagnostics; // paths such as host.model.parameters.target_speed
        std::string effective_parameters; // YAML text
        std::vector<loaded_sensor> sensors;
        std::vector<std::string> privileged; // the privileged requests switched on for this host

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(message);
            view.field(diagnostics);
            view.field(effective_parameters);
            view.field(sensors);
            view.field(privileged);
        }
    };

    // ---- unload (02 §5.8)

    using unload_request = basic_empty_request<message_type::host_unload_request>;
    using unload_reply = basic_status_reply<message_type::host_unload_reply>;

    // ---- layers (02 §5.9): allowed in every bound state, from the next step the host starts

    struct layers_request
    {
        static constexpr message_type type = message_type::layers_request;

        std::vector<std::string> enabled_layers;

        template<typename View>
        void serialize(View& view)
        {
            view.field(enabled_layers);
        }
    };

    struct layers_reply
    {
        static constexpr message_type type = message_type::layers_reply;

        reply_status status = reply_status::ok;
        std::vector<std::string> known_layers; // every layer the model has used so far in this run

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(known_layers);
        }
    };
} // namespace avis::network::protocol::host

#endif
