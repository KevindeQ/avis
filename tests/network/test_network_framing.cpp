// Message framing and message types (docs/tasks/13-network.md §13.8, docs/design/02-communication.md §4)

#include "avis/network/byte_views.h"
#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/network/protocol/message_type.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using namespace avis::network;
    using protocol::message_class;
    using protocol::message_type;

    // Stand-ins for catalogue messages (13.10–13.12 define the real ones): a payload of bytes under a chosen type
    template<message_type Type>
    struct blob
    {
        static constexpr message_type type = Type;

        std::uint32_t id = 0;
        std::string name;
        std::vector<std::uint8_t> bytes;

        template<typename View>
        void serialize(View& view)
        {
            view.field(id);
            view.field(name);
            view.field(bytes);
        }
    };

    using step_blob = blob<message_type::step_request>;

    // A newer minor version of step_blob: one field appended
    struct step_blob_v1_1
    {
        static constexpr message_type type = message_type::step_request;

        std::uint32_t id = 0;
        std::string name;
        std::vector<std::uint8_t> bytes;
        std::uint64_t appended = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(id);
            view.field(name);
            view.field(bytes);
            view.field(appended);
        }
    };

    std::vector<std::byte> bytes_of(std::initializer_list<int> values)
    {
        std::vector<std::byte> bytes;
        for (const int value : values)
        {
            bytes.push_back(static_cast<std::byte>(value));
        }
        return bytes;
    }

    std::vector<std::byte> frame_of(const message_buffer& buffer)
    {
        return { buffer.span().begin(), buffer.span().end() };
    }

    // A frame with the given header fields and payload_size bytes of zero payload
    std::vector<std::byte> raw_frame(const frame_header& header, const std::size_t payload_bytes)
    {
        const auto encoded = encode_header(header);
        std::vector<std::byte> frame(encoded.begin(), encoded.end());
        frame.resize(frame_header_size + payload_bytes);
        return frame;
    }

    frame_header valid_header(const message_type type, const std::uint32_t payload_size)
    {
        return make_header(type, payload_size, 0);
    }

    protocol_error_kind header_error(const std::vector<std::byte>& frame)
    {
        const auto header = decode_header(frame);
        REQUIRE_FALSE(header.has_value());
        CHECK(header.error().domain == avis::error_domain::protocol);
        return static_cast<protocol_error_kind>(header.error().code);
    }

    // A blob whose payload is exactly payload_size bytes: u32 id, u32 name length, u32 count, then the bytes
    template<message_type Type>
    blob<Type> blob_of_payload(const std::size_t payload_size)
    {
        blob<Type> message;
        message.bytes.resize(payload_size - 12);
        return message;
    }
} // namespace

TEST_CASE("the frame header encodes to 02 §4's table", "[network][unit]")
{
    const frame_header header{
        .protocol_major = 1,
        .protocol_minor = 2,
        .message_type = message_type::step_request,
        .flags = 0,
        .payload_size = 0x11223344,
        .sequence = 0x0102030405060708,
    };
    const auto encoded = encode_header(header);
    const std::vector<std::byte> bytes(encoded.begin(), encoded.end());
    CHECK(bytes == bytes_of({ 'A',  'V',  'I',  'S', // magic
                              0x01, 0x00, // protocol_major
                              0x02, 0x00, // protocol_minor
                              0x09, 0x01, // message_type 0x0109
                              0x00, 0x00, // flags
                              0x44, 0x33, 0x22, 0x11, // payload_size
                              0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01 })); // sequence
    static_assert(frame_header_size == 24);
}

TEST_CASE("a message round-trips through its frame", "[network][unit]")
{
    const step_blob message{ .id = 7, .name = "seven", .bytes = { 1, 2, 3 } };
    const auto buffer = encode_message(0xfedcba9876543210ULL, message);
    REQUIRE(buffer.has_value());
    CHECK(buffer->size() == frame_header_size + 4 + 4 + 5 + 4 + 3);

    const auto decoded = decode_message<step_blob>(buffer->span());
    REQUIRE(decoded.has_value());
    const auto& [header, payload] = *decoded;
    CHECK(header.sequence == 0xfedcba9876543210ULL);
    CHECK(header.message_type == message_type::step_request);
    CHECK(header.protocol_major == workbench_world_protocol.major);
    CHECK(header.protocol_minor == workbench_world_protocol.minor);
    CHECK(header.payload_size == buffer->size() - frame_header_size);
    CHECK(payload.id == 7);
    CHECK(payload.name == "seven");
    CHECK(payload.bytes == std::vector<std::uint8_t>{ 1, 2, 3 });
}

TEST_CASE("the header carries the version of the message's catalogue", "[network][unit]")
{
    CHECK(make_header(message_type::step_request, 0, 0).protocol_major == workbench_world_protocol.major);
    CHECK(make_header(message_type::geometry_update, 0, 0).protocol_major == workbench_world_protocol.major);
    CHECK(make_header(message_type::log_record, 0, 0).protocol_major == workbench_world_protocol.major);
    CHECK(make_header(message_type::host_load_request, 0, 0).protocol_major == workbench_host_protocol.major);
    CHECK(make_header(message_type::advance_request, 0, 0).protocol_major == world_host_api.major);
    CHECK(make_header(message_type::lidar_points, 0, 0).protocol_major == world_host_api.major);
    CHECK(make_header(message_type::capture_reply, 0, 0).protocol_major == world_host_api.major);
    CHECK(workbench_world_protocol == protocol_version{ 1, 0 });
    CHECK(workbench_host_protocol == protocol_version{ 1, 0 });
    CHECK(world_host_api == protocol_version{ 1, 0 });
}

TEST_CASE("an encoder writes into a pre-allocated buffer", "[network][unit]")
{
    const step_blob message{ .id = 1, .name = "pre-allocated", .bytes = std::vector<std::uint8_t>(1000, 0x5a) };
    const auto size = encoded_size(message);
    REQUIRE(size.has_value());

    SECTION("of the exact size")
    {
        message_buffer buffer{ *size };
        REQUIRE(encode_message_into(buffer, 42, message).has_value());
        const auto heap = encode_message(42, message);
        REQUIRE(heap.has_value());
        CHECK(frame_of(buffer) == frame_of(*heap));
    }

    SECTION("of another size is payload_size_mismatch")
    {
        for (const std::size_t wrong : { *size - 1, *size + 1 })
        {
            message_buffer buffer{ wrong };
            const auto encoded = encode_message_into(buffer, 42, message);
            REQUIRE_FALSE(encoded.has_value());
            CHECK(is_error(encoded.error(), protocol_error_kind::payload_size_mismatch));
        }
    }
}

TEST_CASE("decoding rejects a bad header", "[network][unit]")
{
    const auto good = encode_message(3, step_blob{ .id = 1, .name = "x", .bytes = { 9 } });
    REQUIRE(good.has_value());
    const std::vector<std::byte> frame = frame_of(*good);
    REQUIRE(decode_header(frame).has_value());

    SECTION("a bad magic")
    {
        auto bad = frame;
        bad[3] = std::byte{ 'Z' };
        CHECK(header_error(bad) == protocol_error_kind::bad_magic);
    }

    SECTION("another major version")
    {
        for (const std::uint16_t major : { 0, 2, 0xffff })
        {
            auto header = valid_header(message_type::step_request, 0);
            header.protocol_major = major;
            CHECK(header_error(raw_frame(header, 0)) == protocol_error_kind::unsupported_major_version);
        }
    }

    SECTION("a higher minor version is accepted")
    {
        auto header = valid_header(message_type::step_request, 0);
        header.protocol_minor = 7;
        const auto decoded = decode_header(raw_frame(header, 0));
        REQUIRE(decoded.has_value());
        CHECK(decoded->protocol_minor == 7);
    }

    SECTION("an unknown type")
    {
        for (const std::uint16_t raw : { 0x0000, 0x0100, 0x010e, 0x0900, 0x01ff, 0xffff })
        {
            auto header = valid_header(message_type::step_request, 0);
            header.message_type = static_cast<message_type>(raw);
            CHECK(header_error(raw_frame(header, 0)) == protocol_error_kind::unknown_message_type);
        }
    }

    SECTION("reserved flags")
    {
        for (const std::uint16_t flags : { 0x0001, 0x0002, 0x8000 })
        {
            auto header = valid_header(message_type::step_request, 0);
            header.flags = flags;
            CHECK(header_error(raw_frame(header, 0)) == protocol_error_kind::invalid_value);
        }
    }

    SECTION("a payload size mismatch either way")
    {
        auto shorter = frame;
        shorter.pop_back();
        CHECK(header_error(shorter) == protocol_error_kind::payload_size_mismatch);
        auto longer = frame;
        longer.push_back(std::byte{ 0 });
        CHECK(header_error(longer) == protocol_error_kind::payload_size_mismatch);
    }

    SECTION("a frame shorter than a header")
    {
        CHECK(header_error({}) == protocol_error_kind::truncated_payload);
        CHECK(
            header_error(std::vector<std::byte>(frame.begin(), frame.begin() + 23)) ==
            protocol_error_kind::truncated_payload);
    }
}

TEST_CASE("each message class's size limit is checked on both sides", "[network][unit]")
{
    const auto check_class = []<message_type Type>(std::integral_constant<message_type, Type>)
    {
        const std::size_t limit = protocol::payload_limit(protocol::class_of(Type));
        INFO(protocol::to_string(Type) << ", limit " << limit);

        // At the limit: encodes and decodes
        const auto at_limit = encode_message(0, blob_of_payload<Type>(limit));
        REQUIRE(at_limit.has_value());
        CHECK(at_limit->size() == frame_header_size + limit);
        CHECK(decode_message<blob<Type>>(at_limit->span()).has_value());

        // One byte over: the encoder refuses it
        const auto over = encode_message(0, blob_of_payload<Type>(limit + 1));
        REQUIRE_FALSE(over.has_value());
        CHECK(is_error(over.error(), protocol_error_kind::payload_too_large));
        CHECK_FALSE(encoded_size(blob_of_payload<Type>(limit + 1)).has_value());

        // And the decoder, from a frame another encoder wrote
        CHECK(
            header_error(raw_frame(valid_header(Type, static_cast<std::uint32_t>(limit + 1)), limit + 1)) ==
            protocol_error_kind::payload_too_large);
    };

    CHECK(protocol::payload_limit(message_class::request_reply) == 1u << 20);
    CHECK(protocol::payload_limit(message_class::bulk_request) == 32u << 20);
    CHECK(protocol::payload_limit(message_class::bulk_reply) == 32u << 20);
    CHECK(protocol::payload_limit(message_class::stream) == 32u << 20);
    CHECK(protocol::payload_limit(message_class::sample) == 32u << 20);

    check_class(std::integral_constant<message_type, message_type::step_result>{}); // request/reply
    check_class(std::integral_constant<message_type, message_type::host_load_request>{}); // bulk request
    check_class(std::integral_constant<message_type, message_type::tile_payload>{}); // bulk reply
    check_class(std::integral_constant<message_type, message_type::geometry_update>{}); // stream
    check_class(std::integral_constant<message_type, message_type::lidar_points>{}); // sample
}

TEST_CASE("decode_message checks the type before the payload", "[network][unit]")
{
    // A step_result frame whose payload isn't a valid blob: decoding it as a blob would be truncated_payload
    const auto frame = raw_frame(valid_header(message_type::step_result, 2), 2);
    REQUIRE(decode_header(frame).has_value());

    const auto wrong_type = decode_message<step_blob>(frame);
    REQUIRE_FALSE(wrong_type.has_value());
    CHECK(is_error(wrong_type.error(), protocol_error_kind::unknown_message_type));

    const auto right_type = decode_message<blob<message_type::step_result>>(frame);
    REQUIRE_FALSE(right_type.has_value());
    CHECK(is_error(right_type.error(), protocol_error_kind::truncated_payload));
}

TEST_CASE("a reader skips fields a newer minor version appended", "[network][unit]")
{
    const step_blob_v1_1 newer{ .id = 5, .name = "new", .bytes = { 4 }, .appended = 99 };
    const auto buffer = encode_message(8, newer);
    REQUIRE(buffer.has_value());

    const auto decoded = decode_message<step_blob>(buffer->span());
    REQUIRE(decoded.has_value());
    CHECK(decoded->second.id == 5);
    CHECK(decoded->second.name == "new");
    CHECK(decoded->first.sequence == 8);
}

TEST_CASE("the message types are unique and in their catalogue's range", "[network][unit]")
{
    std::set<std::uint16_t> values;
    std::set<std::string_view> names;
    for (const protocol::message_type_info& info : protocol::message_types)
    {
        const auto raw = static_cast<std::uint16_t>(info.type);
        INFO(info.name);
        CHECK(values.insert(raw).second);
        CHECK(names.insert(info.name).second);
        CHECK(protocol::to_string(info.type) == info.name);
        CHECK(protocol::find_message_type(raw) == &info);

        const unsigned range = raw >> 8;
        CHECK(range >= 0x01);
        CHECK(range <= 0x08);
        CHECK((raw & 0xff) != 0);
        protocol::catalogue catalogue{};
        REQUIRE(protocol::catalogue_of_range(raw, catalogue));
        CHECK(catalogue == info.catalogue);
    }
    CHECK(protocol::to_string(static_cast<message_type>(0x0999)) == "unknown");

    // The fixed values of 02 §4's ranges and the classes of 02 §4's table
    CHECK(static_cast<std::uint16_t>(message_type::world_describe_request) == 0x0101);
    CHECK(static_cast<std::uint16_t>(message_type::host_describe_request) == 0x0201);
    CHECK(static_cast<std::uint16_t>(message_type::entity_update) == 0x0301);
    CHECK(static_cast<std::uint16_t>(message_type::world_status) == 0x0401);
    CHECK(static_cast<std::uint16_t>(message_type::advance_request) == 0x0501);
    CHECK(static_cast<std::uint16_t>(message_type::camera_image) == 0x0601);
    CHECK(static_cast<std::uint16_t>(message_type::world_info_request) == 0x0701);
    CHECK(static_cast<std::uint16_t>(message_type::capture_request) == 0x0801);
    CHECK(protocol::class_of(message_type::host_load_request) == message_class::bulk_request);
    CHECK(protocol::class_of(message_type::register_vehicle_request) == message_class::bulk_request);
    CHECK(protocol::class_of(message_type::host_load_reply) == message_class::request_reply);
    CHECK(protocol::class_of(message_type::register_vehicle_reply) == message_class::request_reply);
    CHECK(protocol::class_of(message_type::asset_reply) == message_class::bulk_reply);
    CHECK(protocol::class_of(message_type::tile_payload) == message_class::bulk_reply);
    CHECK(protocol::class_of(message_type::route_reply) == message_class::bulk_reply);
    CHECK(protocol::class_of(message_type::capture_reply) == message_class::bulk_reply);
    CHECK(protocol::class_of(message_type::ideal_objects_reply) == message_class::request_reply);
    CHECK(protocol::class_of(message_type::transform_update) == message_class::stream);
    CHECK(protocol::class_of(message_type::camera_image) == message_class::sample);
}
