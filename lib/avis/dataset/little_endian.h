#ifndef AVIS_LIB_DATASET_LITTLE_ENDIAN_H
#define AVIS_LIB_DATASET_LITTLE_ENDIAN_H

// Private to avis::dataset: unaligned little-endian reads of the sequence pack's files (04 §4.2: nothing is aligned)

#include <bit>
#include <cstddef>
#include <cstring>
#include <span>
#include <type_traits>

namespace avis::dataset::detail
{
    static_assert(
        std::endian::native == std::endian::little, "the sequence pack's readers assume a little-endian host");

    // The value at bytes[offset]; offset + sizeof(T) ≤ bytes.size()
    template<typename T>
        requires std::is_trivially_copyable_v<T>
    T load(const std::span<const std::byte> bytes, const std::size_t offset) noexcept
    {
        T value;
        std::memcpy(&value, bytes.data() + offset, sizeof(T));
        return value;
    }

    // Reads consecutive values, for decoding a record field by field
    class byte_cursor
    {
    public:
        explicit byte_cursor(const std::span<const std::byte> bytes, const std::size_t offset = 0) noexcept :
            bytes_{ bytes },
            offset_{ offset }
        {}

        template<typename T>
        T next() noexcept
        {
            const T value = load<T>(bytes_, offset_);
            offset_ += sizeof(T);
            return value;
        }

        std::size_t offset() const noexcept
        {
            return offset_;
        }

    private:
        std::span<const std::byte> bytes_;
        std::size_t offset_;
    };
} // namespace avis::dataset::detail

#endif
