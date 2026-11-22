// The serializer and its views (docs/tasks/13-network.md §13.7, docs/design/02-communication.md §4)

#include "avis/network/byte_views.h"
#include "avis/network/error.h"
#include "avis/network/serializer.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace
{
    using namespace avis::network;

    enum class status : std::uint8_t
    {
        ok,
        busy,
        failed
    };

    constexpr enum_range<status> enum_values(status) noexcept
    {
        return { status::ok, status::failed };
    }

    enum class flags : std::uint16_t
    {
        none = 0,
        primary = 1,
        pickable = 2,
        hidden = 4
    };

    constexpr enum_flags<flags> enum_values(flags) noexcept
    {
        return { 0b111 };
    }

    enum class signed_kind : std::int8_t
    {
        below = -1,
        zero = 0,
        above = 1
    };

    constexpr enum_range<signed_kind> enum_values(signed_kind) noexcept
    {
        return { signed_kind::below, signed_kind::above };
    }

    // A struct with a free serialize, found by argument-dependent lookup
    struct named_point
    {
        std::string name;
        Eigen::Vector3d position = Eigen::Vector3d::Zero();

        bool operator==(const named_point&) const = default;
    };

    template<typename View>
    void serialize(named_point& point, View& view)
    {
        view.field(point.name);
        view.field(point.position);
    }

    // A packed struct that opts in to bulk copies
    struct rgba
    {
        std::uint8_t r = 0;
        std::uint8_t g = 0;
        std::uint8_t b = 0;
        std::uint8_t a = 0;

        bool operator==(const rgba&) const = default;
    };
} // namespace

template<>
struct avis::network::enable_bulk_serialization<rgba> : std::true_type
{};

namespace
{
    struct everything
    {
        std::uint8_t u8 = 0;
        std::uint16_t u16 = 0;
        std::uint32_t u32 = 0;
        std::uint64_t u64 = 0;
        std::int8_t i8 = 0;
        std::int16_t i16 = 0;
        std::int32_t i32 = 0;
        std::int64_t i64 = 0;
        float f32 = 0;
        double f64 = 0;
        bool flag = false;
        status state = status::ok;
        flags bits = flags::none;
        signed_kind kind = signed_kind::zero;
        std::string text;
        std::vector<std::uint32_t> numbers;
        std::vector<std::string> words;
        std::vector<named_point> points;
        std::vector<std::optional<std::int16_t>> maybe_numbers;
        std::vector<rgba> colors;
        std::vector<Eigen::Vector3f> positions;
        std::optional<std::int32_t> maybe;
        std::optional<std::string> maybe_text;
        std::optional<named_point> maybe_point;
        Eigen::Vector3f vector3f = Eigen::Vector3f::Zero();
        Eigen::Vector2i vector2i = Eigen::Vector2i::Zero();
        Eigen::Vector4d vector4d = Eigen::Vector4d::Zero();
        Eigen::Quaternionf quaternionf = Eigen::Quaternionf::Identity();
        Eigen::Quaterniond quaterniond = Eigen::Quaterniond::Identity();
        std::uint32_t row_count = 0;
        std::vector<std::uint16_t> rows; // a bulk block of row_count elements

        template<typename View>
        void serialize(View& view)
        {
            view.field(u8);
            view.field(u16);
            view.field(u32);
            view.field(u64);
            view.field(i8);
            view.field(i16);
            view.field(i32);
            view.field(i64);
            view.field(f32);
            view.field(f64);
            view.field(flag);
            view.field(state);
            view.field(bits);
            view.field(kind);
            view.field(text);
            view.field(numbers);
            view.field(words);
            view.field(points);
            view.field(maybe_numbers);
            view.field(colors);
            view.field(positions);
            view.field(maybe);
            view.field(maybe_text);
            view.field(maybe_point);
            view.field(vector3f);
            view.field(vector2i);
            view.field(vector4d);
            view.field(quaternionf);
            view.field(quaterniond);
            view.field(row_count);
            view.field(bulk_block{ rows, row_count });
        }

        bool operator==(const everything& other) const
        {
            return u8 == other.u8 && u16 == other.u16 && u32 == other.u32 && u64 == other.u64 && i8 == other.i8 &&
                   i16 == other.i16 && i32 == other.i32 && i64 == other.i64 && f32 == other.f32 && f64 == other.f64 &&
                   flag == other.flag && state == other.state && bits == other.bits && kind == other.kind &&
                   text == other.text && numbers == other.numbers && words == other.words && points == other.points &&
                   maybe_numbers == other.maybe_numbers && colors == other.colors && positions == other.positions &&
                   maybe == other.maybe && maybe_text == other.maybe_text && maybe_point == other.maybe_point &&
                   vector3f == other.vector3f && vector2i == other.vector2i && vector4d == other.vector4d &&
                   quaternionf.coeffs() == other.quaternionf.coeffs() &&
                   quaterniond.coeffs() == other.quaterniond.coeffs() && row_count == other.row_count &&
                   rows == other.rows;
        }
    };

    everything populated()
    {
        everything value;
        value.u8 = 0xab;
        value.u16 = 0xbeef;
        value.u32 = 0xdeadbeef;
        value.u64 = 0x0123456789abcdefULL;
        value.i8 = -12;
        value.i16 = -12345;
        value.i32 = std::numeric_limits<std::int32_t>::min();
        value.i64 = -1234567890123456789LL;
        value.f32 = 3.5f;
        value.f64 = -2.25e100;
        value.flag = true;
        value.state = status::failed;
        value.bits = static_cast<flags>(0b101);
        value.kind = signed_kind::below;
        value.text = "h\xc3\xa9llo";
        value.numbers = { 1, 2, 3, 0xffffffff };
        value.words = { "", "one", "two words" };
        value.points = { { "a", { 1, 2, 3 } }, { "", { -1, -2, -3 } } };
        value.maybe_numbers = { std::nullopt, 7, std::nullopt, -8 };
        value.colors = { { 1, 2, 3, 4 }, { 250, 251, 252, 253 } };
        value.positions = { { 1, 2, 3 }, { 4, 5, 6 } };
        value.maybe = 42;
        value.maybe_text = "";
        value.maybe_point = named_point{ "p", { 7, 8, 9 } };
        value.vector3f = { 0.5f, -0.5f, 1.5f };
        value.vector2i = { -3, 4 };
        value.vector4d = { 1, 2, 3, 4 };
        value.quaternionf = Eigen::Quaternionf{ 0.1f, 0.2f, 0.3f, 0.4f };
        value.quaterniond = Eigen::Quaterniond{ -0.4, 0.3, -0.2, 0.1 };
        value.row_count = 3;
        value.rows = { 10, 20, 30 };
        return value;
    }

    template<typename T>
    T round_trip(const T& value)
    {
        const auto bytes = to_bytes(value);
        REQUIRE(bytes.has_value());
        const auto size = serialized_size(value);
        REQUIRE(size.has_value());
        CHECK(*size == bytes->size());
        auto decoded = from_bytes<T>(*bytes);
        REQUIRE(decoded.has_value());
        return std::move(*decoded);
    }

    std::vector<std::byte> bytes_of(std::initializer_list<int> values)
    {
        std::vector<std::byte> bytes;
        for (const int value : values)
        {
            bytes.push_back(static_cast<std::byte>(value));
        }
        return bytes;
    }

    template<typename T>
    std::vector<std::byte> encoded(const T& value)
    {
        auto bytes = to_bytes(value);
        REQUIRE(bytes.has_value());
        return std::move(*bytes);
    }

    template<typename T>
    struct single
    {
        T value{};

        template<typename View>
        void serialize(View& view)
        {
            view.field(value);
        }
    };

    template<typename T>
    protocol_error_kind decode_error(const std::vector<std::byte>& bytes)
    {
        const auto decoded = from_bytes<T>(bytes);
        REQUIRE_FALSE(decoded.has_value());
        CHECK(decoded.error().domain == avis::error_domain::protocol);
        return static_cast<protocol_error_kind>(decoded.error().code);
    }
} // namespace

TEST_CASE("the serializer round-trips every supported type", "[network][unit]")
{
    SECTION("populated")
    {
        const everything value = populated();
        CHECK(round_trip(value) == value);
    }

    SECTION("empty strings and vectors, absent optionals")
    {
        const everything value;
        const everything decoded = round_trip(value);
        CHECK(decoded == value);
        CHECK_FALSE(decoded.maybe.has_value());
        CHECK_FALSE(decoded.maybe_text.has_value());
        CHECK_FALSE(decoded.maybe_point.has_value());
    }

    SECTION("a decoded value replaces what the target held")
    {
        const auto bytes = encoded(everything{});
        everything target = populated();
        byte_reader reader{ bytes };
        reader.field(target);
        REQUIRE(reader.finish().has_value());
        CHECK(target == everything{});
    }
}

TEST_CASE("scalars are little-endian, byte by byte", "[network][unit]")
{
    CHECK(encoded(std::uint16_t{ 0x0102 }) == bytes_of({ 0x02, 0x01 }));
    CHECK(encoded(std::int64_t{ -2 }) == bytes_of({ 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff }));
    CHECK(encoded(std::int64_t{ 0x0102030405060708 }) == bytes_of({ 8, 7, 6, 5, 4, 3, 2, 1 }));
    CHECK(encoded(1.0) == bytes_of({ 0, 0, 0, 0, 0, 0, 0xf0, 0x3f }));
    CHECK(encoded(-2.5) == bytes_of({ 0, 0, 0, 0, 0, 0, 0x04, 0xc0 }));
}

TEST_CASE("the encoding of each kind of field", "[network][unit]")
{
    CHECK(encoded(true) == bytes_of({ 1 }));
    CHECK(encoded(false) == bytes_of({ 0 }));
    CHECK(encoded(status::busy) == bytes_of({ 1 }));
    CHECK(encoded(flags::hidden) == bytes_of({ 4, 0 }));
    CHECK(encoded(std::string{ "ab" }) == bytes_of({ 2, 0, 0, 0, 'a', 'b' }));
    CHECK(encoded(std::string{}) == bytes_of({ 0, 0, 0, 0 }));
    CHECK(encoded(std::vector<std::uint16_t>{ 1, 2 }) == bytes_of({ 2, 0, 0, 0, 1, 0, 2, 0 }));
    CHECK(encoded(std::vector<std::string>{ "a" }) == bytes_of({ 1, 0, 0, 0, 1, 0, 0, 0, 'a' }));
    CHECK(encoded(std::optional<std::uint8_t>{}) == bytes_of({ 0 }));
    CHECK(encoded(std::optional<std::uint8_t>{ 9 }) == bytes_of({ 1, 9 }));
    CHECK(encoded(Eigen::Vector2i{ 1, -1 }) == bytes_of({ 1, 0, 0, 0, 0xff, 0xff, 0xff, 0xff }));

    SECTION("quaternions are w, x, y, z")
    {
        // 1, 2, 3 and 4 as f32: 0x3f800000, 0x40000000, 0x40400000, 0x40800000
        const Eigen::Quaternionf q{ 1.0f, 2.0f, 3.0f, 4.0f }; // Eigen's constructor takes w, x, y, z
        CHECK(encoded(q) == bytes_of({ 0, 0, 0x80, 0x3f, 0, 0, 0, 0x40, 0, 0, 0x40, 0x40, 0, 0, 0x80, 0x40 }));
        const auto decoded = from_bytes<Eigen::Quaternionf>(encoded(q));
        REQUIRE(decoded.has_value());
        CHECK(decoded->w() == 1.0f);
        CHECK(decoded->x() == 2.0f);
        CHECK(decoded->y() == 3.0f);
        CHECK(decoded->z() == 4.0f);
    }

    SECTION("a bulk block has no count of its own")
    {
        everything value;
        value.row_count = 2;
        value.rows = { 0x0102, 0x0304 };
        const auto bytes = encoded(value);
        const std::vector<std::byte> tail(bytes.end() - 8, bytes.end());
        CHECK(tail == bytes_of({ 2, 0, 0, 0, 0x02, 0x01, 0x04, 0x03 }));
    }
}

TEST_CASE("a bulk vector is copied in one block", "[network][unit]")
{
    std::vector<Eigen::Vector3f> positions(100'000);
    for (std::size_t index = 0; index < positions.size(); ++index)
    {
        const auto x = static_cast<float>(index);
        positions[index] = { x, x + 0.25f, -x };
    }

    std::vector<std::byte> bytes;
    byte_writer writer{ bytes };
    writer.field(positions);
    REQUIRE(writer.finish().has_value());
    CHECK(bytes.size() == 4 + 100'000 * 12);
    CHECK(writer.copies() == 2); // the count, then one block

    std::vector<Eigen::Vector3f> decoded;
    byte_reader reader{ bytes };
    reader.field(decoded);
    REQUIRE(reader.finish().has_value());
    CHECK(reader.copies() == 2);
    CHECK(decoded == positions);
}

TEST_CASE("the writer writes into a fixed buffer", "[network][unit]")
{
    const everything value = populated();
    const auto size = serialized_size(value);
    REQUIRE(size.has_value());

    SECTION("a message_buffer of the exact size")
    {
        message_buffer buffer{ *size };
        byte_writer writer{ buffer };
        writer.field(value);
        const auto written = writer.finish();
        REQUIRE(written.has_value());
        CHECK(*written == *size);
        const auto decoded = from_bytes<everything>(buffer.span());
        REQUIRE(decoded.has_value());
        CHECK(*decoded == value);
    }

    SECTION("a buffer one byte short is payload_too_large")
    {
        std::vector<std::byte> storage(*size - 1);
        byte_writer writer{ std::span<std::byte>{ storage } };
        writer.field(value);
        const auto written = writer.finish();
        REQUIRE_FALSE(written.has_value());
        CHECK(is_error(written.error(), protocol_error_kind::payload_too_large));
    }
}

TEST_CASE("every truncation point of a payload is truncated_payload", "[network][unit]")
{
    for (const everything& value : { populated(), everything{} })
    {
        const auto bytes = encoded(value);
        for (std::size_t length = 0; length < bytes.size(); ++length)
        {
            INFO("prefix of " << length << " bytes out of " << bytes.size());
            const std::span<const std::byte> prefix{ bytes.data(), length };
            const auto decoded = from_bytes<everything>(prefix);
            REQUIRE_FALSE(decoded.has_value());
            CHECK(is_error(decoded.error(), protocol_error_kind::truncated_payload));
        }
    }
}

TEST_CASE("a corrupt count fails without allocating", "[network][unit]")
{
    // 2^32 - 1 elements, and nothing after them. Allocating first would ask for gigabytes.
    const auto huge = bytes_of({ 0xff, 0xff, 0xff, 0xff, 1, 2, 3 });
    CHECK(decode_error<std::vector<std::uint32_t>>(huge) == protocol_error_kind::truncated_payload);
    CHECK(decode_error<std::vector<Eigen::Vector3d>>(huge) == protocol_error_kind::truncated_payload);
    CHECK(decode_error<std::vector<std::string>>(huge) == protocol_error_kind::truncated_payload);
    CHECK(decode_error<std::vector<named_point>>(huge) == protocol_error_kind::truncated_payload);
    CHECK(decode_error<std::string>(huge) == protocol_error_kind::truncated_payload);

    SECTION("a bulk block's length field")
    {
        std::vector<std::uint16_t> rows;
        const auto short_input = bytes_of({ 1, 2, 3 });
        byte_reader reader{ short_input };
        reader.field(bulk_block{ rows, std::size_t{ 0xffffffff } });
        const auto finished = reader.finish();
        REQUIRE_FALSE(finished.has_value());
        CHECK(is_error(finished.error(), protocol_error_kind::truncated_payload));
        CHECK(rows.empty());
    }
}

TEST_CASE("values outside their range are invalid_value", "[network][unit]")
{
    CHECK(decode_error<bool>(bytes_of({ 2 })) == protocol_error_kind::invalid_value);
    CHECK(decode_error<status>(bytes_of({ 3 })) == protocol_error_kind::invalid_value);
    CHECK(decode_error<flags>(bytes_of({ 8, 0 })) == protocol_error_kind::invalid_value);
    CHECK(decode_error<flags>(bytes_of({ 0, 1 })) == protocol_error_kind::invalid_value);
    CHECK(decode_error<signed_kind>(bytes_of({ 0xfe })) == protocol_error_kind::invalid_value); // -2
    CHECK(decode_error<std::optional<std::uint8_t>>(bytes_of({ 2, 0 })) == protocol_error_kind::invalid_value);

    const auto all_flags = from_bytes<flags>(bytes_of({ 7, 0 }));
    REQUIRE(all_flags.has_value());
    CHECK(*all_flags == static_cast<flags>(7));
    const auto below = from_bytes<signed_kind>(bytes_of({ 0xff }));
    REQUIRE(below.has_value());
    CHECK(*below == signed_kind::below);

    SECTION("the writer refuses them too")
    {
        const auto written = to_bytes(static_cast<status>(9));
        REQUIRE_FALSE(written.has_value());
        CHECK(is_error(written.error(), protocol_error_kind::invalid_value));

        everything mismatched;
        mismatched.row_count = 4;
        mismatched.rows = { 1, 2 };
        const auto block = to_bytes(mismatched);
        REQUIRE_FALSE(block.has_value());
        CHECK(is_error(block.error(), protocol_error_kind::invalid_value));
    }
}

TEST_CASE("the first error is kept and later fields are skipped", "[network][unit]")
{
    // A bool of 2, then a valid u32
    const auto bytes = bytes_of({ 2, 1, 0, 0, 0 });
    bool flag = false;
    std::uint32_t after = 99;
    std::uint64_t past_the_end = 99;
    byte_reader reader{ bytes };
    reader.field(flag);
    reader.field(after);
    reader.field(past_the_end);
    CHECK_FALSE(reader.ok());
    CHECK(after == 99);
    CHECK(past_the_end == 99);
    CHECK(reader.offset() == 1);
    const auto finished = reader.finish();
    REQUIRE_FALSE(finished.has_value());
    CHECK(is_error(finished.error(), protocol_error_kind::invalid_value));

    SECTION("a struct can record its own validation error")
    {
        byte_reader custom{ bytes };
        custom.fail(protocol_error_kind::invalid_value, "a check of the struct's own");
        custom.fail(protocol_error_kind::truncated_payload, "a later error");
        const auto custom_finished = custom.finish();
        REQUIRE_FALSE(custom_finished.has_value());
        CHECK(custom_finished.error().message == "a check of the struct's own");
    }
}

namespace
{
    // Version n of a message, and version n + 1 with a field appended
    struct message_v1
    {
        std::uint32_t id = 0;
        std::string name;

        template<typename View>
        void serialize(View& view)
        {
            view.field(id);
            view.field(name);
        }
    };

    struct message_v2
    {
        std::uint32_t id = 0;
        std::string name;
        std::optional<std::vector<double>> extra;

        template<typename View>
        void serialize(View& view)
        {
            view.field(id);
            view.field(name);
            view.field(extra);
        }
    };
} // namespace

TEST_CASE("a reader ignores fields appended by a newer version", "[network][unit]")
{
    const message_v2 newer{ .id = 7, .name = "seven", .extra = std::vector<double>{ 1.0, 2.0 } };
    const auto bytes = encoded(newer);

    byte_reader reader{ bytes };
    message_v1 older;
    reader.field(older);
    REQUIRE(reader.finish().has_value());
    CHECK(older.id == 7);
    CHECK(older.name == "seven");
    CHECK(reader.remaining() == 1 + 4 + 16); // the appended field, left unread

    // The writer writes exactly the fields it knows
    const auto older_bytes = encoded(older);
    CHECK(older_bytes.size() == 4 + 4 + 5);
    CHECK(std::vector<std::byte>(bytes.begin(), bytes.begin() + 13) == older_bytes);
}
