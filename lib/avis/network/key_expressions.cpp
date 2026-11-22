#include "avis/network/key_expressions.h"

#include "avis/network/error.h"

#include <array>
#include <charconv>
#include <cstddef>
#include <format>
#include <limits>
#include <optional>
#include <random>
#include <vector>

namespace avis::network::keys
{
    namespace
    {
        constexpr std::array<std::string_view, 2> discovery_method_names{ "describe", "connect" };
        constexpr std::array<std::string_view, 12> world_method_names{
            "disconnect", "load",   "step",  "unload",         "register_vehicle", "subscribe",
            "world_info", "ground", "route", "world_geometry", "ideal_objects",    "capture",
        };
        constexpr std::array<std::string_view, 6> host_method_names{
            "disconnect", "load", "unload", "layers", "advance", "observe",
        };
        constexpr std::array<std::string_view, 7> world_scene_channel_names{
            "entity", "transform", "vehicle", "properties", "geometry", "tiles", "event",
        };
        constexpr std::array<std::string_view, 5> host_scene_channel_names{
            "entity", "transform", "properties", "geometry", "event",
        };
        constexpr std::array<std::string_view, 2> capture_part_names{ "sample", "recorded" };
        constexpr std::array<std::string_view, 4> tile_filter_names{ "ground", "drivable", "obstacle", "all" };

        template<typename E, std::size_t N>
        std::string_view name_of(const std::array<std::string_view, N>& names, const E value) noexcept
        {
            const auto index = static_cast<std::size_t>(value);
            return index < N ? names[index] : std::string_view{ "unknown" };
        }

        template<typename E, std::size_t N>
        std::optional<E> value_of(const std::array<std::string_view, N>& names, const std::string_view name) noexcept
        {
            for (std::size_t index = 0; index < N; ++index)
            {
                if (names[index] == name)
                {
                    return static_cast<E>(index);
                }
            }
            return std::nullopt;
        }

        avis::error invalid(std::string message)
        {
            return make_error(network_error_kind::invalid_key_expression, std::move(message));
        }

        using named = std::pair<std::string_view, std::string_view>;

        // Checks each named id; the first invalid one is the error
        template<typename... Ids>
        result<void> check_ids(const Ids&... ids)
        {
            result<void> checked;
            const auto check = [&](const std::pair<std::string_view, std::string_view>& id)
            {
                if (checked && !is_valid_id(id.second))
                {
                    checked = std::unexpected{ invalid(
                        std::format(
                            "the {} '{}' is empty or has a character outside [A-Za-z0-9_-]", id.first, id.second)) };
                }
            };
            (check(ids), ...);
            return checked;
        }

        std::string hex(const std::uint64_t hash)
        {
            return std::format("{:016x}", hash);
        }

        std::vector<std::string_view> split(const std::string_view key)
        {
            std::vector<std::string_view> parts;
            std::size_t begin = 0;
            while (true)
            {
                const std::size_t end = key.find('/', begin);
                parts.push_back(
                    key.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin));
                if (end == std::string_view::npos)
                {
                    return parts;
                }
                begin = end + 1;
            }
        }

        // Canonical decimal: digits only, no sign, no leading zero (except "0"), within T
        template<typename T>
        std::optional<T> parse_decimal(const std::string_view text) noexcept
        {
            if (text.empty() || (text.size() > 1 && text.front() == '0'))
            {
                return std::nullopt;
            }
            for (const char c : text)
            {
                if (c < '0' || c > '9')
                {
                    return std::nullopt;
                }
            }
            std::uint64_t value = 0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (error != std::errc{} || end != text.data() + text.size() || value > std::numeric_limits<T>::max())
            {
                return std::nullopt;
            }
            return static_cast<T>(value);
        }

        // Exactly 16 lowercase hex characters
        std::optional<std::uint64_t> parse_hash(const std::string_view text) noexcept
        {
            if (text.size() != 16)
            {
                return std::nullopt;
            }
            for (const char c : text)
            {
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
                {
                    return std::nullopt;
                }
            }
            std::uint64_t value = 0;
            std::from_chars(text.data(), text.data() + text.size(), value, 16);
            return value;
        }

        avis::error not_a(const std::string_view what, const std::string_view key)
        {
            return invalid(std::format("'{}' is not a {} key", key, what));
        }

        avis::error bad_part(const std::string_view part, const std::string_view text, const std::string_view key)
        {
            return invalid(std::format("'{}' in '{}' is not a valid {}", text, key, part));
        }
    } // namespace

    std::string_view to_string(const discovery_method method) noexcept
    {
        return name_of(discovery_method_names, method);
    }

    std::string_view to_string(const world_method method) noexcept
    {
        return name_of(world_method_names, method);
    }

    std::string_view to_string(const host_method method) noexcept
    {
        return name_of(host_method_names, method);
    }

    std::string_view to_string(const world_scene_channel channel) noexcept
    {
        return name_of(world_scene_channel_names, channel);
    }

    std::string_view to_string(const host_scene_channel channel) noexcept
    {
        return name_of(host_scene_channel_names, channel);
    }

    std::string_view to_string(const capture_part part) noexcept
    {
        return name_of(capture_part_names, part);
    }

    std::string_view to_string(const tile_filter filter) noexcept
    {
        return name_of(tile_filter_names, filter);
    }

    bool is_valid_id(const std::string_view id) noexcept
    {
        if (id.empty())
        {
            return false;
        }
        for (const char c : id)
        {
            const bool valid =
                (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
            if (!valid)
            {
                return false;
            }
        }
        return true;
    }

    std::string generate_session_id()
    {
        std::random_device device;
        const std::uint64_t value = (static_cast<std::uint64_t>(device()) << 32) | static_cast<std::uint32_t>(device());
        return hex(value);
    }

    // ---- Discovery

    result<std::string> world_liveliness(const std::string_view world_id)
    {
        if (auto checked = check_ids(named{ "world id", world_id }); !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return std::format("avis/world/{}", world_id);
    }

    result<std::string> host_liveliness(const std::string_view host_id)
    {
        if (auto checked = check_ids(named{ "host id", host_id }); !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return std::format("avis/host/{}", host_id);
    }

    result<std::string> world_rpc(const std::string_view world_id, const discovery_method method)
    {
        if (auto checked = check_ids(named{ "world id", world_id }); !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return std::format("avis/world/{}/rpc/{}", world_id, to_string(method));
    }

    result<std::string> host_rpc(const std::string_view host_id, const discovery_method method)
    {
        if (auto checked = check_ids(named{ "host id", host_id }); !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return std::format("avis/host/{}/rpc/{}", host_id, to_string(method));
    }

    std::string all_world_describe()
    {
        return "avis/world/*/rpc/describe";
    }

    std::string all_host_describe()
    {
        return "avis/host/*/rpc/describe";
    }

    std::string all_world_liveliness()
    {
        return "avis/world/*";
    }

    std::string all_host_liveliness()
    {
        return "avis/host/*";
    }

    // ---- Session

    result<std::string> workbench_liveliness(const std::string_view session)
    {
        if (auto checked = check_ids(named{ "session id", session }); !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return std::format("avis/{}/workbench", session);
    }

    result<std::string> session_host_liveliness(const std::string_view session, const std::string_view host_id)
    {
        if (auto checked = check_ids(named{ "session id", session }, named{ "host id", host_id }); !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return std::format("avis/{}/host/{}", session, host_id);
    }

    result<std::string> all_session_host_liveliness(const std::string_view session)
    {
        if (auto checked = check_ids(named{ "session id", session }); !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return std::format("avis/{}/host/*", session);
    }

    namespace
    {
        // avis/{session}/world/{world_id}/{rest}
        result<std::string> session_world_key(
            const std::string_view session, const std::string_view world_id, const std::string_view rest)
        {
            if (auto checked = check_ids(named{ "session id", session }, named{ "world id", world_id }); !checked)
            {
                return std::unexpected{ std::move(checked.error()) };
            }
            return std::format("avis/{}/world/{}/{}", session, world_id, rest);
        }

        // avis/{session}/host/{host_id}/{rest}
        result<std::string> session_host_key(
            const std::string_view session, const std::string_view host_id, const std::string_view rest)
        {
            if (auto checked = check_ids(named{ "session id", session }, named{ "host id", host_id }); !checked)
            {
                return std::unexpected{ std::move(checked.error()) };
            }
            return std::format("avis/{}/host/{}/{}", session, host_id, rest);
        }

        // avis/world/{world_id}/{rest}
        result<std::string> world_key(const std::string_view world_id, const std::string_view rest)
        {
            if (auto checked = check_ids(named{ "world id", world_id }); !checked)
            {
                return std::unexpected{ std::move(checked.error()) };
            }
            return std::format("avis/world/{}/{}", world_id, rest);
        }
    } // namespace

    result<std::string>
        session_world_rpc(const std::string_view session, const std::string_view world_id, const world_method method)
    {
        return session_world_key(session, world_id, std::format("rpc/{}", to_string(method)));
    }

    result<std::string>
        session_host_rpc(const std::string_view session, const std::string_view host_id, const host_method method)
    {
        return session_host_key(session, host_id, std::format("rpc/{}", to_string(method)));
    }

    // ---- Streams

    result<std::string>
        world_scene(const std::string_view session, const std::string_view world_id, const world_scene_channel channel)
    {
        return session_world_key(session, world_id, std::format("scene/{}", to_string(channel)));
    }

    result<std::string>
        host_scene(const std::string_view session, const std::string_view host_id, const host_scene_channel channel)
    {
        return session_host_key(session, host_id, std::format("scene/{}", to_string(channel)));
    }

    result<std::string> world_status(const std::string_view session, const std::string_view world_id)
    {
        return session_world_key(session, world_id, "status");
    }

    result<std::string> host_status(const std::string_view session, const std::string_view host_id)
    {
        return session_host_key(session, host_id, "status");
    }

    result<std::string> world_log(const std::string_view session, const std::string_view world_id)
    {
        return session_world_key(session, world_id, "log");
    }

    result<std::string> world_telemetry(const std::string_view session, const std::string_view world_id)
    {
        return session_world_key(session, world_id, "telemetry");
    }

    result<std::string> host_log(const std::string_view session, const std::string_view host_id)
    {
        return session_host_key(session, host_id, "log");
    }

    result<std::string> host_telemetry(const std::string_view session, const std::string_view host_id)
    {
        return session_host_key(session, host_id, "telemetry");
    }

    // ---- World ↔ host data

    result<std::string> sensor(
        const std::string_view session,
        const std::string_view world_id,
        const std::string_view host_id,
        const std::uint32_t sensor_id)
    {
        if (auto checked =
                check_ids(named{ "session id", session }, named{ "world id", world_id }, named{ "host id", host_id });
            !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return session_world_key(session, world_id, std::format("sensor/{}/{}", host_id, sensor_id));
    }

    result<std::string> all_host_sensors(
        const std::string_view session, const std::string_view world_id, const std::string_view host_id)
    {
        if (auto checked =
                check_ids(named{ "session id", session }, named{ "world id", world_id }, named{ "host id", host_id });
            !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return session_world_key(session, world_id, std::format("sensor/{}/*", host_id));
    }

    result<std::string>
        objects(const std::string_view session, const std::string_view world_id, const std::string_view host_id)
    {
        if (auto checked =
                check_ids(named{ "session id", session }, named{ "world id", world_id }, named{ "host id", host_id });
            !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return session_world_key(session, world_id, std::format("objects/{}", host_id));
    }

    result<std::string> capture_payload(
        const std::string_view session,
        const std::string_view world_id,
        const std::string_view capture_id,
        const capture_part part)
    {
        if (auto checked = check_ids(
                named{ "session id", session }, named{ "world id", world_id }, named{ "capture id", capture_id });
            !checked)
        {
            return std::unexpected{ std::move(checked.error()) };
        }
        return session_world_key(session, world_id, std::format("capture/{}/{}", capture_id, to_string(part)));
    }

    result<std::string> all_capture_payloads(const std::string_view session, const std::string_view world_id)
    {
        return session_world_key(session, world_id, "capture/*/*");
    }

    // ---- Session-independent

    result<std::string> world_asset_tile(
        const std::string_view world_id, const std::uint64_t tile_id, const std::uint8_t lod, const std::uint64_t hash)
    {
        return world_key(world_id, std::format("asset/{}/{}/{}", tile_id, unsigned{ lod }, hex(hash)));
    }

    result<std::string> world_asset_texture(const std::string_view world_id, const std::uint64_t hash)
    {
        return world_key(world_id, std::format("asset/texture/{}", hex(hash)));
    }

    result<std::string> world_tile(
        const std::string_view world_id,
        const std::uint64_t tile_id,
        const std::uint8_t lod,
        const std::uint64_t hash,
        const tile_filter filter)
    {
        return world_key(
            world_id, std::format("tile/{}/{}/{}/{}", tile_id, unsigned{ lod }, hex(hash), to_string(filter)));
    }

    result<std::string> all_world_asset_tiles(const std::string_view world_id)
    {
        return world_key(world_id, "asset/*/*/*");
    }

    result<std::string> all_world_asset_textures(const std::string_view world_id)
    {
        return world_key(world_id, "asset/texture/*");
    }

    result<std::string> all_world_tiles(const std::string_view world_id)
    {
        return world_key(world_id, "tile/*/*/*/*");
    }

    // ---- Parsers

    result<asset_tile_key> parse_world_asset_tile(const std::string_view key)
    {
        const auto parts = split(key);
        // avis/world/{world_id}/asset/{tile_id}/{lod}/{hash}
        if (parts.size() != 7 || parts[0] != "avis" || parts[1] != "world" || parts[3] != "asset")
        {
            return std::unexpected{ not_a("world asset tile", key) };
        }
        if (!is_valid_id(parts[2]))
        {
            return std::unexpected{ bad_part("world id", parts[2], key) };
        }
        const auto tile_id = parse_decimal<std::uint64_t>(parts[4]);
        if (!tile_id)
        {
            return std::unexpected{ bad_part("tile id", parts[4], key) };
        }
        const auto lod = parse_decimal<std::uint8_t>(parts[5]);
        if (!lod)
        {
            return std::unexpected{ bad_part("LOD", parts[5], key) };
        }
        const auto hash = parse_hash(parts[6]);
        if (!hash)
        {
            return std::unexpected{ bad_part("hash", parts[6], key) };
        }
        return asset_tile_key{ std::string{ parts[2] }, *tile_id, *lod, *hash };
    }

    result<asset_texture_key> parse_world_asset_texture(const std::string_view key)
    {
        const auto parts = split(key);
        // avis/world/{world_id}/asset/texture/{hash}
        if (parts.size() != 6 || parts[0] != "avis" || parts[1] != "world" || parts[3] != "asset" ||
            parts[4] != "texture")
        {
            return std::unexpected{ not_a("world asset texture", key) };
        }
        if (!is_valid_id(parts[2]))
        {
            return std::unexpected{ bad_part("world id", parts[2], key) };
        }
        const auto hash = parse_hash(parts[5]);
        if (!hash)
        {
            return std::unexpected{ bad_part("hash", parts[5], key) };
        }
        return asset_texture_key{ std::string{ parts[2] }, *hash };
    }

    result<tile_key> parse_world_tile(const std::string_view key)
    {
        const auto parts = split(key);
        // avis/world/{world_id}/tile/{tile_id}/{lod}/{hash}/{filter}
        if (parts.size() != 8 || parts[0] != "avis" || parts[1] != "world" || parts[3] != "tile")
        {
            return std::unexpected{ not_a("world tile", key) };
        }
        if (!is_valid_id(parts[2]))
        {
            return std::unexpected{ bad_part("world id", parts[2], key) };
        }
        const auto tile_id = parse_decimal<std::uint64_t>(parts[4]);
        if (!tile_id)
        {
            return std::unexpected{ bad_part("tile id", parts[4], key) };
        }
        const auto lod = parse_decimal<std::uint8_t>(parts[5]);
        if (!lod)
        {
            return std::unexpected{ bad_part("LOD", parts[5], key) };
        }
        const auto hash = parse_hash(parts[6]);
        if (!hash)
        {
            return std::unexpected{ bad_part("hash", parts[6], key) };
        }
        const auto filter = value_of<tile_filter>(tile_filter_names, parts[7]);
        if (!filter)
        {
            return std::unexpected{ bad_part("tile filter", parts[7], key) };
        }
        return tile_key{ std::string{ parts[2] }, *tile_id, *lod, *hash, *filter };
    }

    result<sensor_key> parse_sensor(const std::string_view key)
    {
        const auto parts = split(key);
        // avis/{session}/world/{world_id}/sensor/{host_id}/{sensor_id}
        if (parts.size() != 7 || parts[0] != "avis" || parts[2] != "world" || parts[4] != "sensor")
        {
            return std::unexpected{ not_a("sensor", key) };
        }
        if (!is_valid_id(parts[1]))
        {
            return std::unexpected{ bad_part("session id", parts[1], key) };
        }
        if (!is_valid_id(parts[3]))
        {
            return std::unexpected{ bad_part("world id", parts[3], key) };
        }
        if (!is_valid_id(parts[5]))
        {
            return std::unexpected{ bad_part("host id", parts[5], key) };
        }
        const auto sensor_id = parse_decimal<std::uint32_t>(parts[6]);
        if (!sensor_id)
        {
            return std::unexpected{ bad_part("sensor id", parts[6], key) };
        }
        return sensor_key{ std::string{ parts[1] }, std::string{ parts[3] }, std::string{ parts[5] }, *sensor_id };
    }

    result<capture_payload_key> parse_capture_payload(const std::string_view key)
    {
        const auto parts = split(key);
        // avis/{session}/world/{world_id}/capture/{capture_id}/{sample,recorded}
        if (parts.size() != 7 || parts[0] != "avis" || parts[2] != "world" || parts[4] != "capture")
        {
            return std::unexpected{ not_a("capture payload", key) };
        }
        if (!is_valid_id(parts[1]))
        {
            return std::unexpected{ bad_part("session id", parts[1], key) };
        }
        if (!is_valid_id(parts[3]))
        {
            return std::unexpected{ bad_part("world id", parts[3], key) };
        }
        if (!is_valid_id(parts[5]))
        {
            return std::unexpected{ bad_part("capture id", parts[5], key) };
        }
        const auto part = value_of<capture_part>(capture_part_names, parts[6]);
        if (!part)
        {
            return std::unexpected{ bad_part("capture part", parts[6], key) };
        }
        return capture_payload_key{ std::string{ parts[1] }, std::string{ parts[3] }, std::string{ parts[5] }, *part };
    }
} // namespace avis::network::keys
