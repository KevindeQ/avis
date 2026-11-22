#ifndef AVIS_NETWORK_SERIALIZER_H
#define AVIS_NETWORK_SERIALIZER_H

// The serializer concept (docs/design/02-communication.md §4; docs/tasks/13-network.md §13.7).
//
// Every message struct has one serialize function, used for both reading and writing, so the two can't drift apart:
//
//     struct step_request
//     {
//         std::uint64_t step_index = 0;
//         std::optional<std::string> note;
//
//         template<typename View>
//         void serialize(View& view)
//         {
//             view.field(step_index);
//             view.field(note);
//         }
//     };
//
// A type that can't have a member (a type from another library) gets a free serialize(T&, View&) next to it instead,
// found by argument-dependent lookup. The views are byte_writer and byte_reader (byte_views.h); View::is_reader tells
// them apart where a struct must (a tagged union, for example). The writer calls serialize on a const object through
// a const_cast and never modifies it.
//
// Enums are written through their underlying type and checked on reading (and writing): each serializable enum
// declares its valid values with an enum_values function next to it, found by argument-dependent lookup:
//
//     enum class step_status : std::uint8_t { ok, host_fault, world_fault };
//     constexpr enum_range<step_status> enum_values(step_status) noexcept
//     {
//         return { step_status::ok, step_status::world_fault };
//     }
//
//     enum class entity_flags : std::uint8_t { none = 0, primary = 1, pickable = 2 };
//     constexpr enum_flags<entity_flags> enum_values(entity_flags) noexcept
//     {
//         return { 0b11 };
//     }

#include <concepts>
#include <type_traits>
#include <utility>

namespace avis::network
{
    // A type with a member template serialize(View&)
    template<typename T, typename View>
    concept member_serializable = requires(T& value, View& view) { value.serialize(view); };

    // A type with a free serialize(T&, View&) found by argument-dependent lookup
    template<typename T, typename View>
    concept free_serializable = requires(T& value, View& view) { serialize(value, view); };

    template<typename T, typename View>
    concept serializable = member_serializable<T, View> || free_serializable<T, View>;

    // Calls value's serialize: the member when there is one, the free function otherwise
    template<typename View, typename T>
        requires serializable<T, View>
    void serialize_fields(View& view, T& value)
    {
        if constexpr (member_serializable<T, View>)
        {
            value.serialize(view);
        }
        else
        {
            serialize(value, view);
        }
    }

    // The valid values of an enum whose values are contiguous: first to last, inclusive
    template<typename E>
        requires std::is_enum_v<E>
    struct enum_range
    {
        E first;
        E last;
    };

    // The valid values of a bit-set enum: any combination of the bits in mask
    template<typename E>
        requires std::is_enum_v<E>
    struct enum_flags
    {
        std::underlying_type_t<E> mask;
    };

    // An enum that declares its valid values with enum_values(E) (see above)
    template<typename E>
    concept serializable_enum = std::is_enum_v<E> && requires(E value) { enum_values(value); };

    namespace detail
    {
        template<typename E>
        constexpr bool contains(const enum_range<E> range, const std::underlying_type_t<E> raw) noexcept
        {
            return raw >= std::to_underlying(range.first) && raw <= std::to_underlying(range.last);
        }

        template<typename E>
        constexpr bool contains(const enum_flags<E> flags, const std::underlying_type_t<E> raw) noexcept
        {
            return (raw & static_cast<std::underlying_type_t<E>>(~flags.mask)) == 0;
        }
    } // namespace detail

    // Whether raw is one of E's declared values
    template<serializable_enum E>
    constexpr bool is_valid_enum_value(const std::underlying_type_t<E> raw) noexcept
    {
        return detail::contains(enum_values(E{}), raw);
    }
} // namespace avis::network

#endif
