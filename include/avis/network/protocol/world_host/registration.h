#ifndef AVIS_NETWORK_PROTOCOL_WORLD_HOST_REGISTRATION_H
#define AVIS_NETWORK_PROTOCOL_WORLD_HOST_REGISTRATION_H

// A host's registration with the World during its load (docs/design/02a-world-host-protocol.md §3.1, §4.5;
// docs/tasks/13-network.md §13.12): register_vehicle, then subscribe. Both are refused once step 0 has run.

#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/network/serializer.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace avis::network::protocol::world_host
{
    // ---- register_vehicle (02a §3.1)

    // The host setup's switches for the privileged requests (02a §6.1); a switched-off request is refused
    struct privileged_switches
    {
        bool world_geometry = true;
        bool ideal_objects = true;

        template<typename View>
        void serialize(View& view)
        {
            view.field(world_geometry);
            view.field(ideal_objects);
        }
    };

    // Bulk-request class: it carries the meshes
    struct register_vehicle_request
    {
        static constexpr message_type type = message_type::register_vehicle_request;

        std::string host_id; // the scenario's id
        std::uint16_t world_host_api_major = 0; // a major mismatch is refused (02a §8)
        std::uint16_t world_host_api_minor = 0;
        std::vector<std::uint8_t> contact_mesh; // glTF bytes: contacts, lidar and occlusion
        std::optional<std::vector<std::uint8_t>> display_model; // glTF bytes: the look for cameras
        privileged_switches privileged;

        template<typename View>
        void serialize(View& view)
        {
            view.field(host_id);
            view.field(world_host_api_major);
            view.field(world_host_api_minor);
            view.field(contact_mesh);
            view.field(display_model);
            view.field(privileged);
        }
    };

    enum class register_status : std::uint8_t
    {
        ok,
        version_mismatch,
        not_expected, // a host id the World's load didn't list, or registration after step 0
        invalid_mesh
    };

    constexpr enum_range<register_status> enum_values(register_status) noexcept
    {
        return { register_status::ok, register_status::invalid_mesh };
    }

    struct register_vehicle_reply
    {
        static constexpr message_type type = message_type::register_vehicle_reply;

        register_status status = register_status::ok;
        entity_id vehicle_entity = no_entity;
        std::vector<diagnostic> diagnostics;

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(vehicle_entity);
            view.field(diagnostics);
        }
    };

    // ---- subscribe (02a §4.5): every sensor of the host setup in one request, fixed for the run

    struct sensor_subscription
    {
        std::string name; // unique per host
        sensor_kind kind = sensor_kind::camera;
        std::string model; // from world_describe's sensor models
        world_host::pose_binding pose_binding = pose_binding::vehicle;
        pose mount; // relative to the binding target; the vehicle frame for vehicle
        std::optional<float> rate_hz; // absent: the model's default_rate_hz
        std::int64_t phase_ns = 0;
        world_host::kind_parameters kind_parameters; // the alternative of kind
        std::string parameters; // YAML text, validated by the model's schema

        template<typename View>
        void serialize(View& view)
        {
            view.field(name);
            view.field(kind);
            view.field(model);
            view.field(pose_binding);
            view.field(mount);
            view.field(rate_hz);
            view.field(phase_ns);
            field_kind_parameters(view, kind, kind_parameters);
            view.field(parameters);
        }
    };

    struct subscribe_request
    {
        static constexpr message_type type = message_type::subscribe_request;

        std::string host_id;
        std::vector<sensor_subscription> sensors; // may be empty: it still completes the registration

        template<typename View>
        void serialize(View& view)
        {
            view.field(host_id);
            view.field(sensors);
        }
    };

    enum class subscribe_status : std::uint8_t
    {
        ok,
        refused // an unknown model, missing world content, invalid parameters, or after step 0; fails the host's load
    };

    constexpr enum_range<subscribe_status> enum_values(subscribe_status) noexcept
    {
        return { subscribe_status::ok, subscribe_status::refused };
    }

    // What one sensor will actually deliver
    struct subscribed_sensor
    {
        std::string name; // the subscription's name
        std::uint32_t sensor_id = 0;
        std::string key; // keys::sensor
        std::string effective_parameters; // YAML text, including the effective rate
        std::optional<camera_calibration> calibration; // cameras only
        std::vector<diagnostic> diagnostics;

        template<typename View>
        void serialize(View& view)
        {
            view.field(name);
            view.field(sensor_id);
            view.field(key);
            view.field(effective_parameters);
            view.field(calibration);
            view.field(diagnostics);
        }
    };

    struct subscribe_reply
    {
        static constexpr message_type type = message_type::subscribe_reply;

        subscribe_status status = subscribe_status::ok;
        std::vector<subscribed_sensor> sensors; // in request order when ok, empty when refused
        std::vector<diagnostic> diagnostics; // why it was refused, with the sensor's path

        template<typename View>
        void serialize(View& view)
        {
            view.field(status);
            view.field(sensors);
            view.field(diagnostics);
        }
    };
} // namespace avis::network::protocol::world_host

#endif
