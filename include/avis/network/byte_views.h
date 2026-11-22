#ifndef AVIS_NETWORK_BYTE_VIEWS_H
#define AVIS_NETWORK_BYTE_VIEWS_H

// The serializer's views (docs/design/02-communication.md §4; docs/tasks/13-network.md §13.7): byte_writer encodes a
// struct's fields, byte_reader decodes them, both through the struct's one serialize function (serializer.h).
//
// The encoding:
// - fixed-width scalars are little-endian, bool is a u8 (0 or 1);
// - enums go through their underlying type, and only their declared values are accepted (enum_values, serializer.h);
// - std::string is a u32 byte length and the bytes (UTF-8, not validated);
// - std::vector<T> is a u32 count and the elements; bulk elements (bulk_serializable: arithmetic types, Eigen
//   fixed-size matrices of them, and types that opt in) are written as one contiguous block;
// - std::optional<T> is a u8 presence byte (0 or 1), then the value when present;
// - Eigen fixed-size matrices and vectors are their coefficients in storage order, quaternions are w, x, y, z;
// - bulk_block<T> is a block of elements whose count comes from another field, with no count of its own.
//
// Errors are sticky: the first one is kept and every later field is skipped, so a serialize function never checks
// as it goes, and finish() reports it. The reader's errors are truncated_payload (the payload ended inside a field,
// or a count is larger than the remaining bytes could hold, checked before allocating) and invalid_value (a bool,
// presence byte or enum value outside its range). The writer's are payload_too_large (the output buffer is full, or a
// length doesn't fit a u32) and invalid_value (an undeclared enum value, a bulk_block whose length field disagrees).
//
// Forward compatibility: fields are only ever appended. The reader ignores trailing bytes after the last field it
// knows; the writer never writes any.

#include "avis/error.h"
#include "avis/network/error.h"
#include "avis/network/message_buffer.h"
#include "avis/network/serializer.h"

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace avis::network
{
    static_assert(
        std::endian::native == std::endian::little,
        "the wire format is little-endian and the views copy scalars and bulk blocks as they are in memory");

    // Opt-in for a trivially copyable struct whose memory layout is its wire layout (no padding, little-endian
    // fields), so a std::vector of it is copied as one block. Specialize to std::true_type.
    template<typename T>
    struct enable_bulk_serialization : std::false_type
    {};

    namespace detail
    {
        template<typename T>
        struct is_eigen_fixed_matrix : std::false_type
        {};

        template<typename Scalar, int Rows, int Columns, int Options, int MaxRows, int MaxColumns>
            requires(Rows > 0 && Columns > 0)
        struct is_eigen_fixed_matrix<Eigen::Matrix<Scalar, Rows, Columns, Options, MaxRows, MaxColumns>> :
            std::bool_constant<
                std::is_arithmetic_v<Scalar> && !std::is_same_v<Scalar, bool> &&
                sizeof(Eigen::Matrix<Scalar, Rows, Columns, Options, MaxRows, MaxColumns>) ==
                    sizeof(Scalar) * Rows * Columns>
        {};

        template<typename T>
        struct is_eigen_quaternion : std::false_type
        {};

        template<typename Scalar, int Options>
        struct is_eigen_quaternion<Eigen::Quaternion<Scalar, Options>> : std::true_type
        {};

        template<typename T>
        struct is_vector : std::false_type
        {};

        template<typename T, typename Allocator>
        struct is_vector<std::vector<T, Allocator>> : std::true_type
        {};

        template<typename T>
        struct is_optional : std::false_type
        {};

        template<typename T>
        struct is_optional<std::optional<T>> : std::true_type
        {};
    } // namespace detail

    // Elements a std::vector or bulk_block copies as one block: their memory layout is their wire layout
    template<typename T>
    concept bulk_serializable =
        (std::is_arithmetic_v<T> && !std::is_same_v<T, bool>) || detail::is_eigen_fixed_matrix<T>::value ||
        (enable_bulk_serialization<T>::value && std::is_trivially_copyable_v<T>);

    // A block of count elements with no count of its own: its length comes from other fields (lidar channels, image
    // rows). Writing checks elements.size() == count; reading resizes elements to count.
    template<bulk_serializable T>
    struct bulk_block
    {
        std::vector<T>& elements;
        std::size_t count;
    };

    template<typename T>
    bulk_block(std::vector<T>&, std::size_t) -> bulk_block<T>;

    namespace detail
    {
        template<typename T>
        struct is_bulk_block : std::false_type
        {};

        template<typename T>
        struct is_bulk_block<bulk_block<T>> : std::true_type
        {};

        template<typename T>
        std::span<const std::byte> object_bytes(const T& value) noexcept
        {
            return { reinterpret_cast<const std::byte*>(&value), sizeof(T) };
        }

        template<typename T>
        std::span<std::byte> object_bytes(T& value) noexcept
        {
            return { reinterpret_cast<std::byte*>(&value), sizeof(T) };
        }

        template<bulk_serializable T>
        std::span<const std::byte> block_bytes(const T* elements, const std::size_t count) noexcept
        {
            return { reinterpret_cast<const std::byte*>(elements), count * sizeof(T) };
        }

        template<bulk_serializable T>
        std::span<std::byte> block_bytes(T* elements, const std::size_t count) noexcept
        {
            return { reinterpret_cast<std::byte*>(elements), count * sizeof(T) };
        }
    } // namespace detail

    // Encodes fields: appended to a std::vector, into a fixed buffer (a message_buffer of known size, for shared
    // memory), or only counted, to size that buffer
    class byte_writer
    {
    public:
        static constexpr bool is_reader = false;

        // Counts the bytes without writing them
        byte_writer() noexcept = default;

        // Appends to output
        explicit byte_writer(std::vector<std::byte>& output) noexcept;

        // Writes from the start of output; more than output.size() bytes is payload_too_large
        explicit byte_writer(std::span<std::byte> output) noexcept;
        explicit byte_writer(message_buffer& output) noexcept;

        byte_writer(const byte_writer&) = delete;
        byte_writer& operator=(const byte_writer&) = delete;

        template<typename T>
        void field(const T& value);

        // Raw bytes, as one copy
        void write_bytes(std::span<const std::byte> bytes);

        // Records an error unless one is already recorded; later fields are skipped
        void fail(protocol_error_kind kind, std::string message);

        bool ok() const noexcept
        {
            return !error_.has_value();
        }

        // Bytes written (or counted) so far
        std::size_t size() const noexcept
        {
            return size_;
        }

        // Copy operations so far: one per scalar, string or bulk block (for tests and diagnostics)
        std::size_t copies() const noexcept
        {
            return copies_;
        }

        // The bytes written, or the first error
        result<std::size_t> finish() const;

    private:
        template<typename U>
        void write_scalar(U value)
        {
            write_bytes(detail::object_bytes(value));
        }

        bool write_count(std::size_t count, const char* what);

        std::vector<std::byte>* vector_ = nullptr;
        std::span<std::byte> span_;
        bool counting_ = true;
        std::size_t size_ = 0;
        std::size_t copies_ = 0;
        std::optional<avis::error> error_;
    };

    // Decodes fields, bounds-checked
    class byte_reader
    {
    public:
        static constexpr bool is_reader = true;

        explicit byte_reader(std::span<const std::byte> input) noexcept : input_{ input } {}

        byte_reader(const byte_reader&) = delete;
        byte_reader& operator=(const byte_reader&) = delete;

        template<typename T>
        void field(T& value);

        // A bulk_block written in place: view.field(bulk_block{ elements, count }) in a serialize function
        template<typename T>
        void field(bulk_block<T>&& block)
        {
            field(block);
        }

        // Fills output from the input; false (and truncated_payload) when fewer bytes remain
        bool read_bytes(std::span<std::byte> output);

        // Records an error unless one is already recorded; later fields are skipped
        void fail(protocol_error_kind kind, std::string message);

        bool ok() const noexcept
        {
            return !error_.has_value();
        }

        std::size_t offset() const noexcept
        {
            return offset_;
        }

        std::size_t remaining() const noexcept
        {
            return input_.size() - offset_;
        }

        // Copy operations so far: one per scalar, string or bulk block (for tests and diagnostics)
        std::size_t copies() const noexcept
        {
            return copies_;
        }

        // The first error, if any. Trailing bytes are not an error (forward compatibility).
        result<void> finish() const;

    private:
        template<typename U>
        bool read_scalar(U& value)
        {
            return read_bytes(detail::object_bytes(value));
        }

        // The count of a string, vector or block, checked against the remaining bytes at element_size each
        std::optional<std::size_t> read_count(std::size_t element_size, const char* what);
        bool check_block(std::size_t count, std::size_t element_size, const char* what);

        void fail_enum(std::uint64_t raw);
        void fail_presence(std::uint8_t raw, const char* what);

        std::span<const std::byte> input_;
        std::size_t offset_ = 0;
        std::size_t copies_ = 0;
        std::optional<avis::error> error_;
    };

    template<typename T>
    void byte_writer::field(const T& value)
    {
        if (error_)
        {
            return;
        }

        if constexpr (std::is_same_v<T, bool>)
        {
            write_scalar(static_cast<std::uint8_t>(value ? 1 : 0));
        }
        else if constexpr (std::is_arithmetic_v<T>)
        {
            write_scalar(value);
        }
        else if constexpr (std::is_enum_v<T>)
        {
            static_assert(serializable_enum<T>, "declare the enum's valid values with enum_values (serializer.h)");
            const auto raw = std::to_underlying(value);
            if (!is_valid_enum_value<T>(raw))
            {
                fail(
                    protocol_error_kind::invalid_value,
                    "an enum value outside its declared values: " + std::to_string(static_cast<std::int64_t>(raw)));
                return;
            }
            write_scalar(raw);
        }
        else if constexpr (std::is_same_v<T, std::string>)
        {
            if (write_count(value.size(), "string"))
            {
                write_bytes(std::as_bytes(std::span{ value }));
            }
        }
        else if constexpr (detail::is_vector<T>::value)
        {
            using element = typename T::value_type;
            static_assert(!std::is_same_v<element, bool>, "std::vector<bool> isn't serializable; use std::uint8_t");
            if (!write_count(value.size(), "vector"))
            {
                return;
            }
            if constexpr (bulk_serializable<element>)
            {
                write_bytes(detail::block_bytes(value.data(), value.size()));
            }
            else
            {
                for (const element& item : value)
                {
                    field(item);
                }
            }
        }
        else if constexpr (detail::is_optional<T>::value)
        {
            write_scalar(static_cast<std::uint8_t>(value.has_value() ? 1 : 0));
            if (value)
            {
                field(*value);
            }
        }
        else if constexpr (detail::is_bulk_block<T>::value)
        {
            if (value.elements.size() != value.count)
            {
                fail(
                    protocol_error_kind::invalid_value,
                    "a bulk block holds " + std::to_string(value.elements.size()) +
                        " elements but its length fields say " + std::to_string(value.count));
                return;
            }
            write_bytes(detail::block_bytes(value.elements.data(), value.count));
        }
        else if constexpr (detail::is_eigen_fixed_matrix<T>::value)
        {
            write_bytes(detail::block_bytes(value.data(), static_cast<std::size_t>(value.size())));
        }
        else if constexpr (detail::is_eigen_quaternion<T>::value)
        {
            field(value.w());
            field(value.x());
            field(value.y());
            field(value.z());
        }
        else
        {
            static_assert(serializable<T, byte_writer>, "the type has no serialize function (serializer.h)");
            serialize_fields(*this, const_cast<T&>(value));
        }
    }

    template<typename T>
    void byte_reader::field(T& value)
    {
        if (error_)
        {
            return;
        }

        if constexpr (std::is_same_v<T, bool>)
        {
            std::uint8_t raw = 0;
            if (!read_scalar(raw))
            {
                return;
            }
            if (raw > 1)
            {
                fail_presence(raw, "bool");
                return;
            }
            value = raw == 1;
        }
        else if constexpr (std::is_arithmetic_v<T>)
        {
            read_scalar(value);
        }
        else if constexpr (std::is_enum_v<T>)
        {
            static_assert(serializable_enum<T>, "declare the enum's valid values with enum_values (serializer.h)");
            std::underlying_type_t<T> raw{};
            if (!read_scalar(raw))
            {
                return;
            }
            if (!is_valid_enum_value<T>(raw))
            {
                fail_enum(static_cast<std::uint64_t>(raw));
                return;
            }
            value = static_cast<T>(raw);
        }
        else if constexpr (std::is_same_v<T, std::string>)
        {
            const auto count = read_count(1, "string");
            if (!count)
            {
                return;
            }
            value.resize(*count);
            read_bytes(std::as_writable_bytes(std::span{ value }));
        }
        else if constexpr (detail::is_vector<T>::value)
        {
            using element = typename T::value_type;
            static_assert(!std::is_same_v<element, bool>, "std::vector<bool> isn't serializable; use std::uint8_t");
            if constexpr (bulk_serializable<element>)
            {
                const auto count = read_count(sizeof(element), "vector");
                if (!count)
                {
                    return;
                }
                value.resize(*count);
                read_bytes(detail::block_bytes(value.data(), value.size()));
            }
            else
            {
                // Every element takes at least one byte, so a count above the remaining bytes is truncated
                const auto count = read_count(1, "vector");
                if (!count)
                {
                    return;
                }
                value.clear();
                value.reserve(*count);
                for (std::size_t index = 0; index < *count && !error_; ++index)
                {
                    field(value.emplace_back());
                }
            }
        }
        else if constexpr (detail::is_optional<T>::value)
        {
            std::uint8_t present = 0;
            if (!read_scalar(present))
            {
                return;
            }
            if (present > 1)
            {
                fail_presence(present, "optional presence byte");
                return;
            }
            if (present == 0)
            {
                value.reset();
                return;
            }
            field(value.emplace());
        }
        else if constexpr (detail::is_bulk_block<T>::value)
        {
            using element = typename std::remove_cvref_t<decltype(value.elements)>::value_type;
            if (!check_block(value.count, sizeof(element), "bulk block"))
            {
                return;
            }
            value.elements.resize(value.count);
            read_bytes(detail::block_bytes(value.elements.data(), value.count));
        }
        else if constexpr (detail::is_eigen_fixed_matrix<T>::value)
        {
            read_bytes(detail::block_bytes(value.data(), static_cast<std::size_t>(value.size())));
        }
        else if constexpr (detail::is_eigen_quaternion<T>::value)
        {
            field(value.w());
            field(value.x());
            field(value.y());
            field(value.z());
        }
        else
        {
            static_assert(serializable<T, byte_reader>, "the type has no serialize function (serializer.h)");
            serialize_fields(*this, value);
        }
    }

    // The encoded size of value, or the writer's error
    template<typename T>
    result<std::size_t> serialized_size(const T& value)
    {
        byte_writer counter;
        counter.field(value);
        return counter.finish();
    }

    // value encoded into a new vector
    template<typename T>
    result<std::vector<std::byte>> to_bytes(const T& value)
    {
        std::vector<std::byte> bytes;
        byte_writer writer{ bytes };
        writer.field(value);
        if (auto written = writer.finish(); !written)
        {
            return std::unexpected{ std::move(written.error()) };
        }
        return bytes;
    }

    // A T decoded from bytes; trailing bytes are ignored
    template<typename T>
        requires std::default_initializable<T>
    result<T> from_bytes(const std::span<const std::byte> bytes)
    {
        T value{};
        byte_reader reader{ bytes };
        reader.field(value);
        if (auto finished = reader.finish(); !finished)
        {
            return std::unexpected{ std::move(finished.error()) };
        }
        return value;
    }
} // namespace avis::network

#endif
