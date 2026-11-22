#ifndef AVIS_NETWORK_PROTOCOL_WORLD_HOST_SENSORS_H
#define AVIS_NETWORK_PROTOCOL_WORLD_HOST_SENSORS_H

// Sensor kinds, sensor models and camera calibrations (docs/design/02a-world-host-protocol.md §4;
// docs/tasks/13-network.md §13.11, §13.12). Part of the World ↔ host contract: nothing here includes protocol/world/ or
// protocol/host/. The Workbench's catalogues use these types too (world_describe's sensor models, a host load's
// effective sensors).

#include "avis/network/serializer.h"

#include <cstdint>
#include <string>
#include <vector>

namespace avis::network::protocol::world_host
{
    // The fixed set of sensor kinds (02a §4.1)
    enum class sensor_kind : std::uint8_t
    {
        camera,
        lidar,
        gnss_imu
    };

    constexpr enum_range<sensor_kind> enum_values(sensor_kind) noexcept
    {
        return { sensor_kind::camera, sensor_kind::gnss_imu };
    }

    // What a sensor's mount is relative to (02a §4.4)
    enum class pose_binding : std::uint8_t
    {
        vehicle, // the subscriber's own vehicle
        world // a fixed run-frame pose
    };

    constexpr enum_range<pose_binding> enum_values(pose_binding) noexcept
    {
        return { pose_binding::vehicle, pose_binding::world };
    }

    // What a sensor model needs from the world (02a §4.2)
    enum class world_content : std::uint8_t
    {
        mesh,
        textures,
        semantics,
        reflectivity,
        actors
    };

    constexpr enum_range<world_content> enum_values(world_content) noexcept
    {
        return { world_content::mesh, world_content::actors };
    }

    // A sensor model, as world_describe advertises it (02a §4.2)
    struct sensor_model_info
    {
        std::string name; // such as raycast_mesh
        std::string version;
        sensor_kind kind = sensor_kind::camera;
        std::vector<pose_binding> pose_bindings;
        std::vector<protocol::world_host::world_content> world_content;
        std::string parameters_schema; // YAML schema text (05a §4)
        bool privileged = false; // a model a real vehicle couldn't have
        float default_rate_hz = 0.0f; // when a subscription gives no rate

        template<typename View>
        void serialize(View& view)
        {
            view.field(name);
            view.field(version);
            view.field(kind);
            view.field(pose_bindings);
            view.field(world_content);
            view.field(parameters_schema);
            view.field(privileged);
            view.field(default_rate_hz);
        }
    };

    // ---- Camera calibrations (02a §4.1): the calibration a camera model actually uses

    enum class camera_model : std::uint8_t
    {
        pinhole, // with Brown–Conrady distortion
        mei // the unified omnidirectional model (KITTI-360's fisheye cameras)
    };

    constexpr enum_range<camera_model> enum_values(camera_model) noexcept
    {
        return { camera_model::pinhole, camera_model::mei };
    }

    // Intrinsics in pixels for the image size; every field is on the wire whatever the model
    struct camera_calibration
    {
        camera_model model = camera_model::pinhole;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        double fx = 0.0;
        double fy = 0.0;
        double cx = 0.0;
        double cy = 0.0;
        double xi = 0.0; // mei: the mirror parameter; 0 for pinhole
        double k1 = 0.0; // radial
        double k2 = 0.0;
        double k3 = 0.0; // pinhole only
        double p1 = 0.0; // tangential
        double p2 = 0.0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(model);
            view.field(width);
            view.field(height);
            view.field(fx);
            view.field(fy);
            view.field(cx);
            view.field(cy);
            view.field(xi);
            view.field(k1);
            view.field(k2);
            view.field(k3);
            view.field(p1);
            view.field(p2);
        }
    };
} // namespace avis::network::protocol::world_host

#endif
