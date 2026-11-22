#ifndef AVIS_NETWORK_PROTOCOL_WORLD_HOST_SENSORS_H
#define AVIS_NETWORK_PROTOCOL_WORLD_HOST_SENSORS_H

// Sensor kinds, sensor models, camera calibrations, image and point formats, and the kind-level parameters of a
// subscription (docs/design/02a-world-host-protocol.md §4; docs/tasks/13-network.md §13.11, §13.12). Part of the
// World ↔ host contract: nothing here includes protocol/world/ or protocol/host/. The Workbench's catalogues use these
// types too (world_describe's sensor models, a host load's effective sensors).

#include "avis/network/protocol/common_types.h"
#include "avis/network/serializer.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>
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

    // ---- Image formats and encodings (02a §4.1, §5.4)

    enum class pixel_format : std::uint8_t
    {
        rgb8,
        rgba8,
        gray8,
        depth_f32, // metres along the optical axis
        label_u16 // a class id per pixel
    };

    constexpr enum_range<pixel_format> enum_values(pixel_format) noexcept
    {
        return { pixel_format::rgb8, pixel_format::label_u16 };
    }

    constexpr std::size_t bytes_per_pixel(const pixel_format format) noexcept
    {
        switch (format)
        {
        case pixel_format::rgb8:
            return 3;
        case pixel_format::rgba8:
        case pixel_format::depth_f32:
            return 4;
        case pixel_format::gray8:
            return 1;
        case pixel_format::label_u16:
            return 2;
        }
        return 0;
    }

    enum class image_encoding : std::uint8_t
    {
        raw, // rows of row_stride bytes
        qoi, // lossless, rgb8 and rgba8 only (avis/network/qoi.h)
        png, // recorded frames, forwarded as stored
        jpeg // lossy, only when a host setup asks for it
    };

    constexpr enum_range<image_encoding> enum_values(image_encoding) noexcept
    {
        return { image_encoding::raw, image_encoding::jpeg };
    }

    // ---- Point formats (02a §4.1, §5.5)

    enum class lidar_encoding : std::uint8_t
    {
        float32, // f32x3 positions
        quantized16 // i16x3 positions × scale
    };

    constexpr enum_range<lidar_encoding> enum_values(lidar_encoding) noexcept
    {
        return { lidar_encoding::float32, lidar_encoding::quantized16 };
    }

    // The optional per-point channels. Their blocks follow the positions in bit order.
    enum class lidar_channels : std::uint8_t
    {
        none = 0,
        intensity = 1 << 0, // u8
        ring = 1 << 1, // u8
        color = 1 << 2, // protocol::color
        time_offset = 1 << 3, // i32 ns from capture_time_ns
        label = 1 << 4 // u16 class id
    };

    constexpr enum_flags<lidar_channels> enum_values(lidar_channels) noexcept
    {
        return { 0x1f };
    }

    constexpr lidar_channels operator|(const lidar_channels a, const lidar_channels b) noexcept
    {
        return static_cast<lidar_channels>(std::to_underlying(a) | std::to_underlying(b));
    }

    constexpr lidar_channels operator&(const lidar_channels a, const lidar_channels b) noexcept
    {
        return static_cast<lidar_channels>(std::to_underlying(a) & std::to_underlying(b));
    }

    constexpr bool has_flag(const lidar_channels channels, const lidar_channels flag) noexcept
    {
        return (channels & flag) == flag && flag != lidar_channels::none;
    }

    // Every channel, in bit order
    inline constexpr lidar_channels all_lidar_channels[]{ lidar_channels::intensity,
                                                          lidar_channels::ring,
                                                          lidar_channels::color,
                                                          lidar_channels::time_offset,
                                                          lidar_channels::label };

    // ---- Kind-level parameters of a subscription or capture (02a §4.3): understood by every model of the kind.
    // An absent value is the model's choice; the subscription's reply gives what it will actually deliver.

    struct camera_kind_parameters
    {
        std::optional<std::uint32_t> width;
        std::optional<std::uint32_t> height;
        std::optional<pixel_format> format;
        std::optional<image_encoding> encoding; // absent: raw or qoi as the World chooses (02a §5.4)
        std::optional<camera_calibration> calibration; // the requested calibration
        float max_distance = 500.0f; // m; sizes the cameras' far ring (05 §5.2)
        bool see_own_vehicle = false; // renders skip the sensor's own vehicle unless set (D-243)

        template<typename View>
        void serialize(View& view)
        {
            view.field(width);
            view.field(height);
            view.field(format);
            view.field(encoding);
            view.field(calibration);
            view.field(max_distance);
            view.field(see_own_vehicle);
        }
    };

    struct lidar_kind_parameters
    {
        std::optional<lidar_encoding> encoding;
        std::optional<lidar_channels> channels; // the channels wanted
        bool see_own_vehicle = false; // rays skip the sensor's own vehicle unless set (D-243)

        template<typename View>
        void serialize(View& view)
        {
            view.field(encoding);
            view.field(channels);
            view.field(see_own_vehicle);
        }
    };

    // The kind parameters, one alternative per sensor_kind in its order (gnss_imu has none). On the wire only the
    // alternative follows: the sensor's kind field names it.
    using kind_parameters = std::variant<camera_kind_parameters, lidar_kind_parameters, no_fields>;

    static_assert(std::variant_size_v<kind_parameters> == std::to_underlying(sensor_kind::gnss_imu) + 1);

    // The empty kind parameters of a kind
    inline kind_parameters default_kind_parameters(const sensor_kind kind)
    {
        switch (kind)
        {
        case sensor_kind::camera:
            return camera_kind_parameters{};
        case sensor_kind::lidar:
            return lidar_kind_parameters{};
        case sensor_kind::gnss_imu:
            return no_fields{};
        }
        return no_fields{};
    }

    // Writes or reads parameters as the alternative of kind; writing parameters of another kind is invalid_value
    template<typename View>
    void field_kind_parameters(View& view, const sensor_kind kind, kind_parameters& parameters)
    {
        field_alternative(view, parameters, std::to_underlying(kind));
    }
} // namespace avis::network::protocol::world_host

#endif
