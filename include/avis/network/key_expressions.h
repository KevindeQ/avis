#ifndef AVIS_NETWORK_KEY_EXPRESSIONS_H
#define AVIS_NETWORK_KEY_EXPRESSIONS_H

// Key expressions (docs/design/02-communication.md §3, docs/design/02a-world-host-protocol.md §2;
// docs/tasks/13-network.md §13.9).
//
// Every key Avis declares or queries is built here, so the strings live in one place. A builder checks each part:
//   - ids (world, host, session, capture) are non-empty and use only [A-Za-z0-9_-], since Zenoh reserves '/', '*',
//     '$', '#' and '?';
//   - numbers (tile ids, LODs, sensor ids) are written in decimal and hashes as 16 lowercase hex characters, so they
//     are always valid when built; the parsers, for queryables that receive such keys, check them.
// An invalid part is network_error_kind::invalid_key_expression.
//
// In session-scoped keys {host_id} is the host's id in the session, the scenario's (02 §5.4); in the discovery keys it
// is the process's own id.

#include "avis/error.h"
#include "avis/network/serializer.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace avis::network::keys
{
    // The queryables a World or a host declares for discovery and binding (02 §5.2–§5.4)
    enum class discovery_method : std::uint8_t
    {
        describe,
        connect
    };

    // The session-scoped queryables of a World: Workbench control (02 §5.5–§5.7), host registration, world services
    // and privileged requests (02a §2), and capture (02a §9)
    enum class world_method : std::uint8_t
    {
        disconnect,
        load,
        step,
        unload,
        register_vehicle,
        subscribe,
        world_info,
        ground,
        route,
        world_geometry,
        ideal_objects,
        capture
    };

    // The session-scoped queryables of a host: Workbench configuration (02 §5.8, §5.9) and the lockstep (02a §3)
    enum class host_method : std::uint8_t
    {
        disconnect,
        load,
        unload,
        layers,
        advance,
        observe
    };

    // The channels of the World's scene stream (02 §6)
    enum class world_scene_channel : std::uint8_t
    {
        entity,
        transform,
        vehicle,
        properties,
        geometry,
        tiles,
        event
    };

    // The channels of a host's scene stream (02 §6): no vehicle state and no tiles
    enum class host_scene_channel : std::uint8_t
    {
        entity,
        transform,
        properties,
        geometry,
        event
    };

    // The two payloads of a capture (02a §9)
    enum class capture_part : std::uint8_t
    {
        sample,
        recorded
    };

    // The class filters of a tile payload (02a §7.2)
    enum class tile_filter : std::uint8_t
    {
        ground,
        drivable,
        obstacle,
        all
    };

    // tile_filter is also a field of world_geometry_request (02a §7.1)
    constexpr enum_range<tile_filter> enum_values(tile_filter) noexcept
    {
        return { tile_filter::ground, tile_filter::all };
    }

    // The key segment of each value, for example "register_vehicle"
    std::string_view to_string(discovery_method method) noexcept;
    std::string_view to_string(world_method method) noexcept;
    std::string_view to_string(host_method method) noexcept;
    std::string_view to_string(world_scene_channel channel) noexcept;
    std::string_view to_string(host_scene_channel channel) noexcept;
    std::string_view to_string(capture_part part) noexcept;
    std::string_view to_string(tile_filter filter) noexcept;

    // True when id is non-empty and uses only [A-Za-z0-9_-]
    bool is_valid_id(std::string_view id) noexcept;

    // 16 random lowercase hex characters from std::random_device (02 §2): the Workbench's session id
    std::string generate_session_id();

    // ---- Discovery (02 §3): not session-scoped

    // avis/world/{world_id}
    result<std::string> world_liveliness(std::string_view world_id);
    // avis/host/{host_id}
    result<std::string> host_liveliness(std::string_view host_id);
    // avis/world/{world_id}/rpc/{describe,connect}
    result<std::string> world_rpc(std::string_view world_id, discovery_method method);
    // avis/host/{host_id}/rpc/{describe,connect}
    result<std::string> host_rpc(std::string_view host_id, discovery_method method);

    // avis/world/*/rpc/describe, avis/host/*/rpc/describe: the Workbench's describe queries
    std::string all_world_describe();
    std::string all_host_describe();
    // avis/world/*, avis/host/*: every World's and host's presence
    std::string all_world_liveliness();
    std::string all_host_liveliness();

    // ---- Session (02 §3, 02a §2)

    // avis/{session}/workbench
    result<std::string> workbench_liveliness(std::string_view session);
    // avis/{session}/host/{host_id}
    result<std::string> session_host_liveliness(std::string_view session, std::string_view host_id);
    // avis/{session}/host/*: every bound host's presence in the session, for host_lost (02 §8)
    result<std::string> all_session_host_liveliness(std::string_view session);
    // avis/{session}/world/{world_id}/rpc/{method}
    result<std::string> session_world_rpc(std::string_view session, std::string_view world_id, world_method method);
    // avis/{session}/host/{host_id}/rpc/{method}
    result<std::string> session_host_rpc(std::string_view session, std::string_view host_id, host_method method);

    // ---- Streams (02 §3)

    // avis/{session}/world/{world_id}/scene/{channel}
    result<std::string> world_scene(std::string_view session, std::string_view world_id, world_scene_channel channel);
    // avis/{session}/host/{host_id}/scene/{channel}
    result<std::string> host_scene(std::string_view session, std::string_view host_id, host_scene_channel channel);
    // avis/{session}/world/{world_id}/status
    result<std::string> world_status(std::string_view session, std::string_view world_id);
    // avis/{session}/host/{host_id}/status
    result<std::string> host_status(std::string_view session, std::string_view host_id);
    // avis/{session}/world/{world_id}/log, …/telemetry
    result<std::string> world_log(std::string_view session, std::string_view world_id);
    result<std::string> world_telemetry(std::string_view session, std::string_view world_id);
    // avis/{session}/host/{host_id}/log, …/telemetry
    result<std::string> host_log(std::string_view session, std::string_view host_id);
    result<std::string> host_telemetry(std::string_view session, std::string_view host_id);

    // ---- World ↔ host data (02a §2)

    // avis/{session}/world/{world_id}/sensor/{host_id}/{sensor_id}
    result<std::string>
        sensor(std::string_view session, std::string_view world_id, std::string_view host_id, std::uint32_t sensor_id);
    // avis/{session}/world/{world_id}/sensor/{host_id}/*: every sensor of a host, for the Workbench's observer
    result<std::string> all_host_sensors(std::string_view session, std::string_view world_id, std::string_view host_id);
    // avis/{session}/world/{world_id}/objects/{host_id}
    result<std::string> objects(std::string_view session, std::string_view world_id, std::string_view host_id);
    // avis/{session}/world/{world_id}/capture/{capture_id}/{sample,recorded}
    result<std::string> capture_payload(
        std::string_view session, std::string_view world_id, std::string_view capture_id, capture_part part);
    // avis/{session}/world/{world_id}/capture/*/*: the World's queryable for every capture payload
    result<std::string> all_capture_payloads(std::string_view session, std::string_view world_id);

    // ---- Session-independent (02 §5.10, 02a §7.2)

    // avis/world/{world_id}/asset/{tile_id}/{lod}/{hash}
    result<std::string>
        world_asset_tile(std::string_view world_id, std::uint64_t tile_id, std::uint8_t lod, std::uint64_t hash);
    // avis/world/{world_id}/asset/texture/{hash}
    result<std::string> world_asset_texture(std::string_view world_id, std::uint64_t hash);
    // avis/world/{world_id}/tile/{tile_id}/{lod}/{hash}/{filter}
    result<std::string> world_tile(
        std::string_view world_id, std::uint64_t tile_id, std::uint8_t lod, std::uint64_t hash, tile_filter filter);

    // The World's queryables for them: avis/world/{world_id}/asset/*/*/*, …/asset/texture/*, …/tile/*/*/*/*.
    // The tile glTF pattern doesn't match texture keys, which have one segment fewer.
    result<std::string> all_world_asset_tiles(std::string_view world_id);
    result<std::string> all_world_asset_textures(std::string_view world_id);
    result<std::string> all_world_tiles(std::string_view world_id);

    // ---- Parsers, for queryables and subscribers on the patterns above. A key of another shape, or a part that isn't
    // valid (an id with a reserved character, a hash that isn't 16 lowercase hex characters, a number that isn't
    // canonical decimal or is out of range), is invalid_key_expression.

    struct asset_tile_key
    {
        std::string world_id;
        std::uint64_t tile_id = 0;
        std::uint8_t lod = 0;
        std::uint64_t hash = 0;

        bool operator==(const asset_tile_key&) const = default;
    };

    struct asset_texture_key
    {
        std::string world_id;
        std::uint64_t hash = 0;

        bool operator==(const asset_texture_key&) const = default;
    };

    struct tile_key
    {
        std::string world_id;
        std::uint64_t tile_id = 0;
        std::uint8_t lod = 0;
        std::uint64_t hash = 0;
        tile_filter filter = tile_filter::all;

        bool operator==(const tile_key&) const = default;
    };

    struct sensor_key
    {
        std::string session;
        std::string world_id;
        std::string host_id;
        std::uint32_t sensor_id = 0;

        bool operator==(const sensor_key&) const = default;
    };

    struct capture_payload_key
    {
        std::string session;
        std::string world_id;
        std::string capture_id;
        capture_part part = capture_part::sample;

        bool operator==(const capture_payload_key&) const = default;
    };

    result<asset_tile_key> parse_world_asset_tile(std::string_view key);
    result<asset_texture_key> parse_world_asset_texture(std::string_view key);
    result<tile_key> parse_world_tile(std::string_view key);
    result<sensor_key> parse_sensor(std::string_view key);
    result<capture_payload_key> parse_capture_payload(std::string_view key);
} // namespace avis::network::keys

#endif
