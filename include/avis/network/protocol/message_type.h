#ifndef AVIS_NETWORK_PROTOCOL_MESSAGE_TYPE_H
#define AVIS_NETWORK_PROTOCOL_MESSAGE_TYPE_H

// Message types, their classes and catalogues (docs/design/02-communication.md §4, §5; 02a; docs/tasks/13-network.md
// §13.8).
//
// Every message type has a fixed u16 value, in a range per group:
//   0x01xx Workbench ↔ World           0x05xx World ↔ host lockstep and registration
//   0x02xx Workbench ↔ host            0x06xx sensor samples
//   0x03xx scene stream                0x07xx world services and privileged requests
//   0x04xx diagnostics                 0x08xx capture
// Values are fixed once released: new types are appended to their range, and none is ever renumbered or reused.
//
// The range also tells the catalogue whose version the frame header carries: 0x01xx, 0x03xx and 0x04xx the Workbench ↔
// World protocol, 0x02xx the Workbench ↔ host protocol, 0x05xx to 0x08xx the World ↔ host API. The scene stream and the
// diagnostics are published by the World and the hosts alike, and use the Workbench ↔ World version.
//
// Each type belongs to one message class, whose size limit the framing checks on both sides (02 §4).

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace avis::network::protocol
{
    enum class message_type : std::uint16_t
    {
        // Workbench ↔ World (02 §5.2–§5.7, §5.10)
        world_describe_request = 0x0101,
        world_describe_reply = 0x0102,
        world_connect_request = 0x0103,
        world_connect_reply = 0x0104,
        world_disconnect_request = 0x0105,
        world_disconnect_reply = 0x0106,
        world_load_request = 0x0107,
        world_load_reply = 0x0108,
        step_request = 0x0109,
        step_result = 0x010a,
        world_unload_request = 0x010b,
        world_unload_reply = 0x010c,
        asset_reply = 0x010d,

        // Workbench ↔ host (02 §5.3, §5.4, §5.8, §5.9)
        host_describe_request = 0x0201,
        host_describe_reply = 0x0202,
        host_connect_request = 0x0203,
        host_connect_reply = 0x0204,
        host_disconnect_request = 0x0205,
        host_disconnect_reply = 0x0206,
        host_load_request = 0x0207,
        host_load_reply = 0x0208,
        host_unload_request = 0x0209,
        host_unload_reply = 0x020a,
        layers_request = 0x020b,
        layers_reply = 0x020c,

        // Scene stream (02 §6)
        entity_update = 0x0301,
        transform_update = 0x0302,
        vehicle_state = 0x0303,
        entity_properties = 0x0304,
        geometry_update = 0x0305,
        world_tiles = 0x0306,
        timeline_event = 0x0307,

        // Diagnostics (02 §5.11, §5.12)
        world_status = 0x0401,
        log_record = 0x0402,
        telemetry = 0x0403,

        // World ↔ host lockstep and registration (02a §3)
        advance_request = 0x0501,
        advance_reply = 0x0502,
        observe_request = 0x0503,
        observe_reply = 0x0504,
        host_status = 0x0505,
        register_vehicle_request = 0x0506,
        register_vehicle_reply = 0x0507,
        subscribe_request = 0x0508,
        subscribe_reply = 0x0509,

        // Sensor samples (02a §5)
        camera_image = 0x0601,
        lidar_points = 0x0602,
        gnss_imu_record = 0x0603,

        // World services and privileged requests (02a §6, §7)
        world_info_request = 0x0701,
        world_info_reply = 0x0702,
        ground_request = 0x0703,
        ground_reply = 0x0704,
        route_request = 0x0705,
        route_reply = 0x0706,
        world_geometry_request = 0x0707,
        world_geometry_reply = 0x0708,
        tile_payload = 0x0709,
        ideal_objects_request = 0x070a,
        ideal_objects_reply = 0x070b,
        ideal_objects_record = 0x070c,

        // Capture (02a §9)
        capture_request = 0x0801,
        capture_reply = 0x0802,
    };

    // A message's class decides its size limit (02 §4)
    enum class message_class : std::uint8_t
    {
        request_reply, // control queries, world services, ideal_objects, and the diagnostics
        bulk_request, // host load and register_vehicle, which carry the vehicle's meshes
        bulk_reply, // tile and asset fetches, route replies (timed ones are large), capture results
        stream, // the scene stream
        sample // sensor samples
    };

    // The contract whose version a message's frame header carries
    enum class catalogue : std::uint8_t
    {
        workbench_world,
        workbench_host,
        world_host
    };

    struct message_type_info
    {
        message_type type;
        std::string_view name;
        protocol::message_class message_class;
        protocol::catalogue catalogue;
    };

    inline constexpr std::size_t request_reply_limit = std::size_t{ 1 } << 20; // 1 MiB
    inline constexpr std::size_t bulk_limit = std::size_t{ 32 } << 20; // 32 MiB

    // The largest payload (bytes after the frame header) of a class
    constexpr std::size_t payload_limit(const message_class kind) noexcept
    {
        return kind == message_class::request_reply ? request_reply_limit : bulk_limit;
    }

    // The catalogue of a message type, from its range; false when the range is none of the eight
    constexpr bool catalogue_of_range(const std::uint16_t raw, catalogue& result) noexcept
    {
        switch (raw >> 8)
        {
        case 0x01:
        case 0x03:
        case 0x04:
            result = catalogue::workbench_world;
            return true;
        case 0x02:
            result = catalogue::workbench_host;
            return true;
        case 0x05:
        case 0x06:
        case 0x07:
        case 0x08:
            result = catalogue::world_host;
            return true;
        default:
            return false;
        }
    }

    namespace detail
    {
        constexpr message_type_info
            info(const message_type type, const std::string_view name, const message_class kind) noexcept
        {
            catalogue owner{};
            catalogue_of_range(static_cast<std::uint16_t>(type), owner);
            return { type, name, kind, owner };
        }
    } // namespace detail

    // Every known message type
    inline constexpr std::array message_types{
        detail::info(message_type::world_describe_request, "world_describe_request", message_class::request_reply),
        detail::info(message_type::world_describe_reply, "world_describe_reply", message_class::request_reply),
        detail::info(message_type::world_connect_request, "world_connect_request", message_class::request_reply),
        detail::info(message_type::world_connect_reply, "world_connect_reply", message_class::request_reply),
        detail::info(message_type::world_disconnect_request, "world_disconnect_request", message_class::request_reply),
        detail::info(message_type::world_disconnect_reply, "world_disconnect_reply", message_class::request_reply),
        detail::info(message_type::world_load_request, "world_load_request", message_class::request_reply),
        detail::info(message_type::world_load_reply, "world_load_reply", message_class::request_reply),
        detail::info(message_type::step_request, "step_request", message_class::request_reply),
        detail::info(message_type::step_result, "step_result", message_class::request_reply),
        detail::info(message_type::world_unload_request, "world_unload_request", message_class::request_reply),
        detail::info(message_type::world_unload_reply, "world_unload_reply", message_class::request_reply),
        detail::info(message_type::asset_reply, "asset_reply", message_class::bulk_reply),

        detail::info(message_type::host_describe_request, "host_describe_request", message_class::request_reply),
        detail::info(message_type::host_describe_reply, "host_describe_reply", message_class::request_reply),
        detail::info(message_type::host_connect_request, "host_connect_request", message_class::request_reply),
        detail::info(message_type::host_connect_reply, "host_connect_reply", message_class::request_reply),
        detail::info(message_type::host_disconnect_request, "host_disconnect_request", message_class::request_reply),
        detail::info(message_type::host_disconnect_reply, "host_disconnect_reply", message_class::request_reply),
        detail::info(message_type::host_load_request, "host_load_request", message_class::bulk_request),
        detail::info(message_type::host_load_reply, "host_load_reply", message_class::request_reply),
        detail::info(message_type::host_unload_request, "host_unload_request", message_class::request_reply),
        detail::info(message_type::host_unload_reply, "host_unload_reply", message_class::request_reply),
        detail::info(message_type::layers_request, "layers_request", message_class::request_reply),
        detail::info(message_type::layers_reply, "layers_reply", message_class::request_reply),

        detail::info(message_type::entity_update, "entity_update", message_class::stream),
        detail::info(message_type::transform_update, "transform_update", message_class::stream),
        detail::info(message_type::vehicle_state, "vehicle_state", message_class::stream),
        detail::info(message_type::entity_properties, "entity_properties", message_class::stream),
        detail::info(message_type::geometry_update, "geometry_update", message_class::stream),
        detail::info(message_type::world_tiles, "world_tiles", message_class::stream),
        detail::info(message_type::timeline_event, "timeline_event", message_class::stream),

        detail::info(message_type::world_status, "world_status", message_class::request_reply),
        detail::info(message_type::log_record, "log_record", message_class::request_reply),
        detail::info(message_type::telemetry, "telemetry", message_class::request_reply),

        detail::info(message_type::advance_request, "advance_request", message_class::request_reply),
        detail::info(message_type::advance_reply, "advance_reply", message_class::request_reply),
        detail::info(message_type::observe_request, "observe_request", message_class::request_reply),
        detail::info(message_type::observe_reply, "observe_reply", message_class::request_reply),
        detail::info(message_type::host_status, "host_status", message_class::request_reply),
        detail::info(message_type::register_vehicle_request, "register_vehicle_request", message_class::bulk_request),
        detail::info(message_type::register_vehicle_reply, "register_vehicle_reply", message_class::request_reply),
        detail::info(message_type::subscribe_request, "subscribe_request", message_class::request_reply),
        detail::info(message_type::subscribe_reply, "subscribe_reply", message_class::request_reply),

        detail::info(message_type::camera_image, "camera_image", message_class::sample),
        detail::info(message_type::lidar_points, "lidar_points", message_class::sample),
        detail::info(message_type::gnss_imu_record, "gnss_imu_record", message_class::sample),

        detail::info(message_type::world_info_request, "world_info_request", message_class::request_reply),
        detail::info(message_type::world_info_reply, "world_info_reply", message_class::request_reply),
        detail::info(message_type::ground_request, "ground_request", message_class::request_reply),
        detail::info(message_type::ground_reply, "ground_reply", message_class::request_reply),
        detail::info(message_type::route_request, "route_request", message_class::request_reply),
        detail::info(message_type::route_reply, "route_reply", message_class::bulk_reply),
        detail::info(message_type::world_geometry_request, "world_geometry_request", message_class::request_reply),
        detail::info(message_type::world_geometry_reply, "world_geometry_reply", message_class::request_reply),
        detail::info(message_type::tile_payload, "tile_payload", message_class::bulk_reply),
        detail::info(message_type::ideal_objects_request, "ideal_objects_request", message_class::request_reply),
        detail::info(message_type::ideal_objects_reply, "ideal_objects_reply", message_class::request_reply),
        detail::info(message_type::ideal_objects_record, "ideal_objects_record", message_class::request_reply),

        detail::info(message_type::capture_request, "capture_request", message_class::request_reply),
        detail::info(message_type::capture_reply, "capture_reply", message_class::bulk_reply),
    };

    // The known type with this value, or nullptr
    constexpr const message_type_info* find_message_type(const std::uint16_t raw) noexcept
    {
        for (const message_type_info& info : message_types)
        {
            if (static_cast<std::uint16_t>(info.type) == raw)
            {
                return &info;
            }
        }
        return nullptr;
    }

    constexpr bool is_known(const message_type type) noexcept
    {
        return find_message_type(static_cast<std::uint16_t>(type)) != nullptr;
    }

    // The type's name, for example "step_request"; "unknown" for a value outside the table
    constexpr std::string_view to_string(const message_type type) noexcept
    {
        const message_type_info* const info = find_message_type(static_cast<std::uint16_t>(type));
        return info != nullptr ? info->name : std::string_view{ "unknown" };
    }

    // The class of a known type (request_reply for an unknown one)
    constexpr message_class class_of(const message_type type) noexcept
    {
        const message_type_info* const info = find_message_type(static_cast<std::uint16_t>(type));
        return info != nullptr ? info->message_class : message_class::request_reply;
    }
} // namespace avis::network::protocol

#endif
