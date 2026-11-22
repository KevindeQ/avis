// Key expressions (docs/tasks/13-network.md §13.9, docs/design/02-communication.md §3,
// docs/design/02a-world-host-protocol.md §2)

#include "avis/network/error.h"
#include "avis/network/key_expressions.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <set>
#include <string>
#include <string_view>

namespace
{
    using namespace avis::network;
    using namespace avis::network::keys;

    constexpr std::string_view session = "0123456789abcdef";

    template<typename T>
    void check_invalid(const avis::result<T>& built)
    {
        REQUIRE_FALSE(built.has_value());
        CHECK(is_error(built.error(), network_error_kind::invalid_key_expression));
    }

    std::string value(const avis::result<std::string>& built)
    {
        REQUIRE(built.has_value());
        return *built;
    }
} // namespace

TEST_CASE("Discovery keys match 02 §3", "[network][unit]")
{
    CHECK(value(world_liveliness("local-world")) == "avis/world/local-world");
    CHECK(value(host_liveliness("driver_host-1")) == "avis/host/driver_host-1");
    CHECK(value(world_rpc("w1", discovery_method::describe)) == "avis/world/w1/rpc/describe");
    CHECK(value(world_rpc("w1", discovery_method::connect)) == "avis/world/w1/rpc/connect");
    CHECK(value(host_rpc("h1", discovery_method::describe)) == "avis/host/h1/rpc/describe");
    CHECK(value(host_rpc("h1", discovery_method::connect)) == "avis/host/h1/rpc/connect");
    CHECK(all_world_describe() == "avis/world/*/rpc/describe");
    CHECK(all_host_describe() == "avis/host/*/rpc/describe");
    CHECK(all_world_liveliness() == "avis/world/*");
    CHECK(all_host_liveliness() == "avis/host/*");
}

TEST_CASE("Session keys match 02 §3 and 02a §2", "[network][unit]")
{
    CHECK(value(workbench_liveliness(session)) == "avis/0123456789abcdef/workbench");
    CHECK(value(session_host_liveliness(session, "ego")) == "avis/0123456789abcdef/host/ego");
    CHECK(value(all_session_host_liveliness(session)) == "avis/0123456789abcdef/host/*");

    const std::pair<world_method, std::string_view> world_methods[] = {
        { world_method::disconnect, "disconnect" },
        { world_method::load, "load" },
        { world_method::step, "step" },
        { world_method::unload, "unload" },
        { world_method::register_vehicle, "register_vehicle" },
        { world_method::subscribe, "subscribe" },
        { world_method::world_info, "world_info" },
        { world_method::ground, "ground" },
        { world_method::route, "route" },
        { world_method::world_geometry, "world_geometry" },
        { world_method::ideal_objects, "ideal_objects" },
        { world_method::capture, "capture" },
    };
    for (const auto& [method, name] : world_methods)
    {
        CHECK(
            value(session_world_rpc(session, "w1", method)) ==
            std::string{ "avis/0123456789abcdef/world/w1/rpc/" } + std::string{ name });
    }

    const std::pair<host_method, std::string_view> host_methods[] = {
        { host_method::disconnect, "disconnect" }, { host_method::load, "load" },
        { host_method::unload, "unload" },         { host_method::layers, "layers" },
        { host_method::advance, "advance" },       { host_method::observe, "observe" },
    };
    for (const auto& [method, name] : host_methods)
    {
        CHECK(
            value(session_host_rpc(session, "ego", method)) ==
            std::string{ "avis/0123456789abcdef/host/ego/rpc/" } + std::string{ name });
    }
}

TEST_CASE("Stream keys match 02 §3", "[network][unit]")
{
    const std::pair<world_scene_channel, std::string_view> world_channels[] = {
        { world_scene_channel::entity, "entity" },     { world_scene_channel::transform, "transform" },
        { world_scene_channel::vehicle, "vehicle" },   { world_scene_channel::properties, "properties" },
        { world_scene_channel::geometry, "geometry" }, { world_scene_channel::tiles, "tiles" },
        { world_scene_channel::event, "event" },
    };
    for (const auto& [channel, name] : world_channels)
    {
        CHECK(
            value(world_scene(session, "w1", channel)) ==
            std::string{ "avis/0123456789abcdef/world/w1/scene/" } + std::string{ name });
    }

    const std::pair<host_scene_channel, std::string_view> host_channels[] = {
        { host_scene_channel::entity, "entity" },         { host_scene_channel::transform, "transform" },
        { host_scene_channel::properties, "properties" }, { host_scene_channel::geometry, "geometry" },
        { host_scene_channel::event, "event" },
    };
    for (const auto& [channel, name] : host_channels)
    {
        CHECK(
            value(host_scene(session, "ego", channel)) ==
            std::string{ "avis/0123456789abcdef/host/ego/scene/" } + std::string{ name });
    }

    CHECK(value(world_status(session, "w1")) == "avis/0123456789abcdef/world/w1/status");
    CHECK(value(host_status(session, "ego")) == "avis/0123456789abcdef/host/ego/status");
    CHECK(value(world_log(session, "w1")) == "avis/0123456789abcdef/world/w1/log");
    CHECK(value(world_telemetry(session, "w1")) == "avis/0123456789abcdef/world/w1/telemetry");
    CHECK(value(host_log(session, "ego")) == "avis/0123456789abcdef/host/ego/log");
    CHECK(value(host_telemetry(session, "ego")) == "avis/0123456789abcdef/host/ego/telemetry");
}

TEST_CASE("World ↔ host data keys match 02a §2", "[network][unit]")
{
    CHECK(value(sensor(session, "w1", "ego", 3)) == "avis/0123456789abcdef/world/w1/sensor/ego/3");
    CHECK(
        value(sensor(session, "w1", "ego", 4'294'967'295u)) == "avis/0123456789abcdef/world/w1/sensor/ego/4294967295");
    CHECK(value(all_host_sensors(session, "w1", "ego")) == "avis/0123456789abcdef/world/w1/sensor/ego/*");
    CHECK(value(objects(session, "w1", "ego")) == "avis/0123456789abcdef/world/w1/objects/ego");
    CHECK(
        value(capture_payload(session, "w1", "c7", capture_part::sample)) ==
        "avis/0123456789abcdef/world/w1/capture/c7/sample");
    CHECK(
        value(capture_payload(session, "w1", "c7", capture_part::recorded)) ==
        "avis/0123456789abcdef/world/w1/capture/c7/recorded");
    CHECK(value(all_capture_payloads(session, "w1")) == "avis/0123456789abcdef/world/w1/capture/*/*");
}

TEST_CASE("Session-independent keys match 02 §3 and 02a §2", "[network][unit]")
{
    CHECK(value(world_asset_tile("w1", 42, 2, 0x00ab'cdef'0123'4567)) == "avis/world/w1/asset/42/2/00abcdef01234567");
    CHECK(value(world_asset_texture("w1", 0xffff'ffff'ffff'ffff)) == "avis/world/w1/asset/texture/ffffffffffffffff");
    CHECK(
        value(world_tile("w1", 0, 255, 1, tile_filter::ground)) == "avis/world/w1/tile/0/255/0000000000000001/ground");
    CHECK(value(world_tile("w1", 7, 0, 1, tile_filter::drivable)).ends_with("/drivable"));
    CHECK(value(world_tile("w1", 7, 0, 1, tile_filter::obstacle)).ends_with("/obstacle"));
    CHECK(value(world_tile("w1", 7, 0, 1, tile_filter::all)).ends_with("/all"));
    CHECK(value(all_world_asset_tiles("w1")) == "avis/world/w1/asset/*/*/*");
    CHECK(value(all_world_asset_textures("w1")) == "avis/world/w1/asset/texture/*");
    CHECK(value(all_world_tiles("w1")) == "avis/world/w1/tile/*/*/*/*");
}

TEST_CASE("Ids with reserved or other characters are rejected", "[network][unit]")
{
    CHECK(is_valid_id("Abc_09-z"));
    for (const std::string_view id : { "", "a/b", "*", "a*", "**", "$x", "a#b", "a?b", "a b", "a.b", "é" })
    {
        CAPTURE(id);
        CHECK_FALSE(is_valid_id(id));
        check_invalid(world_liveliness(id));
        check_invalid(host_rpc(id, discovery_method::describe));
        check_invalid(workbench_liveliness(id));
        check_invalid(session_world_rpc(id, "w1", world_method::step));
        check_invalid(session_world_rpc(session, id, world_method::step));
        check_invalid(session_host_rpc(session, id, host_method::advance));
        check_invalid(host_scene(session, id, host_scene_channel::entity));
        check_invalid(sensor(id, "w1", "ego", 1));
        check_invalid(sensor(session, id, "ego", 1));
        check_invalid(sensor(session, "w1", id, 1));
        check_invalid(objects(session, "w1", id));
        check_invalid(capture_payload(session, "w1", id, capture_part::sample));
        check_invalid(world_tile(id, 1, 0, 1, tile_filter::all));
    }

    // The error names the part
    const auto built = session_host_liveliness(session, "a/b");
    REQUIRE_FALSE(built.has_value());
    CHECK(built.error().message.find("host id") != std::string::npos);
}

TEST_CASE("Session ids are 16 lowercase hex characters and differ", "[network][unit]")
{
    std::set<std::string> seen;
    for (int i = 0; i < 1000; ++i)
    {
        const std::string id = generate_session_id();
        REQUIRE(id.size() == 16);
        for (const char c : id)
        {
            REQUIRE(((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')));
        }
        CHECK(is_valid_id(id));
        seen.insert(id);
    }
    CHECK(seen.size() == 1000);
}

TEST_CASE("Parsers read back the keys the builders make", "[network][unit]")
{
    SECTION("Asset tiles and textures")
    {
        const auto tile = parse_world_asset_tile(value(world_asset_tile("w1", 18'446'744'073'709'551'615u, 255, 0xab)));
        REQUIRE(tile.has_value());
        CHECK(*tile == asset_tile_key{ "w1", 18'446'744'073'709'551'615u, 255, 0xab });

        const auto texture = parse_world_asset_texture(value(world_asset_texture("w1", 0x0123'4567'89ab'cdef)));
        REQUIRE(texture.has_value());
        CHECK(*texture == asset_texture_key{ "w1", 0x0123'4567'89ab'cdef });

        // A texture key isn't a tile key and the other way round
        check_invalid(parse_world_asset_tile(value(world_asset_texture("w1", 1))));
        check_invalid(parse_world_asset_texture(value(world_asset_tile("w1", 1, 0, 1))));
    }

    SECTION("Tiles")
    {
        const auto tile = parse_world_tile(value(world_tile("w1", 9, 3, 0xdead'beef, tile_filter::obstacle)));
        REQUIRE(tile.has_value());
        CHECK(*tile == tile_key{ "w1", 9, 3, 0xdead'beef, tile_filter::obstacle });
    }

    SECTION("Sensors and captures")
    {
        const auto parsed_sensor = parse_sensor(value(sensor(session, "w1", "ego", 12)));
        REQUIRE(parsed_sensor.has_value());
        CHECK(*parsed_sensor == sensor_key{ std::string{ session }, "w1", "ego", 12 });

        const auto capture = parse_capture_payload(value(capture_payload(session, "w1", "c7", capture_part::recorded)));
        REQUIRE(capture.has_value());
        CHECK(*capture == capture_payload_key{ std::string{ session }, "w1", "c7", capture_part::recorded });
    }
}

TEST_CASE("Parsers reject keys of another shape or with invalid parts", "[network][unit]")
{
    // Hashes: exactly 16 lowercase hex characters
    check_invalid(parse_world_asset_tile("avis/world/w1/asset/1/0/abc"));
    check_invalid(parse_world_asset_tile("avis/world/w1/asset/1/0/00000000000000000"));
    check_invalid(parse_world_asset_tile("avis/world/w1/asset/1/0/00000000000000AB"));
    check_invalid(parse_world_asset_tile("avis/world/w1/asset/1/0/000000000000000g"));
    check_invalid(parse_world_asset_texture("avis/world/w1/asset/texture/xyz"));

    // Tile ids and LODs: canonical decimal within range
    check_invalid(parse_world_asset_tile("avis/world/w1/asset/01/0/0000000000000001"));
    check_invalid(parse_world_asset_tile("avis/world/w1/asset/-1/0/0000000000000001"));
    check_invalid(parse_world_asset_tile("avis/world/w1/asset/+1/0/0000000000000001"));
    check_invalid(parse_world_asset_tile("avis/world/w1/asset/18446744073709551616/0/0000000000000001"));
    check_invalid(parse_world_asset_tile("avis/world/w1/asset/1/256/0000000000000001"));
    check_invalid(parse_world_asset_tile("avis/world/w1/asset/1//0000000000000001"));
    check_invalid(parse_world_tile("avis/world/w1/tile/1/0/0000000000000001/roads"));
    check_invalid(parse_sensor("avis/s/world/w1/sensor/ego/4294967296"));
    check_invalid(parse_sensor("avis/s/world/w1/sensor/ego/x"));

    // Ids
    check_invalid(parse_world_asset_tile("avis/world/w*/asset/1/0/0000000000000001"));
    check_invalid(parse_world_tile("avis/world//tile/1/0/0000000000000001/all"));
    check_invalid(parse_sensor("avis/s$/world/w1/sensor/ego/1"));
    check_invalid(parse_capture_payload("avis/s/world/w1/capture/c?/sample"));
    check_invalid(parse_capture_payload("avis/s/world/w1/capture/c7/other"));

    // Shapes
    check_invalid(parse_world_tile(""));
    check_invalid(parse_world_tile("avis/world/w1/tile/1/0/0000000000000001/all/extra"));
    check_invalid(parse_world_tile("avis/world/w1/asset/1/0/0000000000000001/all"));
    check_invalid(parse_sensor("avis/s/host/w1/sensor/ego/1"));
    check_invalid(parse_capture_payload("avis/s/world/w1/capture/c7"));
}

TEST_CASE("Key segment names", "[network][unit]")
{
    CHECK(to_string(world_method::register_vehicle) == "register_vehicle");
    CHECK(to_string(host_method::observe) == "observe");
    CHECK(to_string(world_scene_channel::tiles) == "tiles");
    CHECK(to_string(host_scene_channel::event) == "event");
    CHECK(to_string(capture_part::recorded) == "recorded");
    CHECK(to_string(tile_filter::drivable) == "drivable");
    CHECK(to_string(discovery_method::connect) == "connect");
    CHECK(to_string(static_cast<world_method>(200)) == "unknown");
}
