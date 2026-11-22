#ifndef AVIS_NETWORK_PROTOCOL_COMMON_TYPES_H
#define AVIS_NETWORK_PROTOCOL_COMMON_TYPES_H

// Types shared by the catalogues (docs/design/02-communication.md §6.1, docs/design/02a-world-host-protocol.md §3.2;
// docs/tasks/13-network.md §13.10). Each has one serialize function for both views (serializer.h).

#include "avis/network/byte_views.h"
#include "avis/network/serializer.h"

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace avis::network::protocol
{
    // ---- entity_id (02 §6.1): unique within a run, never reused. Bits 63–56 are the source, bits 55–48 the host
    // index (0 for the World), bits 47–0 a source-local id. 0 means "none" or "world root".

    using entity_id = std::uint64_t;

    inline constexpr entity_id no_entity = 0;

    enum class entity_source : std::uint8_t
    {
        world = 0,
        host = 1
    };

    inline constexpr std::uint64_t entity_local_mask = (std::uint64_t{ 1 } << 48) - 1;

    // local is truncated to its 48 bits
    constexpr entity_id
        make_entity_id(const entity_source source, const std::uint8_t host_index, const std::uint64_t local) noexcept
    {
        return (static_cast<std::uint64_t>(source) << 56) | (static_cast<std::uint64_t>(host_index) << 48) |
               (local & entity_local_mask);
    }

    // The source byte as an entity_source; a byte other than 0 or 1 comes back unchanged, so check it if it matters
    constexpr entity_source source_of(const entity_id id) noexcept
    {
        return static_cast<entity_source>(id >> 56);
    }

    constexpr std::uint8_t host_index_of(const entity_id id) noexcept
    {
        return static_cast<std::uint8_t>((id >> 48) & 0xff);
    }

    constexpr std::uint64_t local_of(const entity_id id) noexcept
    {
        return id & entity_local_mask;
    }

    // ---- pose: position f64x3 in the run frame, orientation a unit quaternion (w, x, y, z on the wire)

    struct pose
    {
        Eigen::Vector3d position = Eigen::Vector3d::Zero();
        Eigen::Quaternionf orientation = Eigen::Quaternionf::Identity();

        template<typename View>
        void serialize(View& view)
        {
            view.field(position);
            view.field(orientation);
        }
    };

    // ---- color: u8x4 RGBA, sRGB. Its memory is its wire layout, so per-vertex colours are one block.

    struct color
    {
        std::uint8_t r = 255;
        std::uint8_t g = 255;
        std::uint8_t b = 255;
        std::uint8_t a = 255;

        bool operator==(const color&) const = default;

        template<typename View>
        void serialize(View& view)
        {
            view.field(r);
            view.field(g);
            view.field(b);
            view.field(a);
        }
    };

    static_assert(sizeof(color) == 4 && std::is_trivially_copyable_v<color>);
} // namespace avis::network::protocol

template<>
struct avis::network::enable_bulk_serialization<avis::network::protocol::color> : std::true_type
{};

namespace avis::network::protocol
{
    // ---- Variants on the wire

    namespace detail
    {
        template<typename Variant, std::size_t... Index>
        void emplace_alternative(Variant& value, const std::size_t index, std::index_sequence<Index...>)
        {
            ((index == Index ? (void)value.template emplace<Index>() : (void)0), ...);
        }
    } // namespace detail

    // A variant whose alternative another field already names (a sensor's kind picks its kind parameters): the
    // writer refuses a variant holding another alternative (invalid_value), the reader emplaces alternative index.
    // An index past the last alternative is invalid_value on both sides.
    template<typename View, typename... Alternatives>
    void field_alternative(View& view, std::variant<Alternatives...>& value, const std::size_t index)
    {
        if (!view.ok())
        {
            return;
        }
        if (index >= sizeof...(Alternatives))
        {
            view.fail(
                protocol_error_kind::invalid_value,
                "a variant index past its last alternative: " + std::to_string(index));
            return;
        }
        if constexpr (View::is_reader)
        {
            detail::emplace_alternative(value, index, std::index_sequence_for<Alternatives...>{});
        }
        else if (value.index() != index)
        {
            view.fail(
                protocol_error_kind::invalid_value,
                "a variant holds alternative " + std::to_string(value.index()) + " where " + std::to_string(index) +
                    " is expected");
            return;
        }
        std::visit([&](auto& alternative) { view.field(alternative); }, value);
    }

    // A variant as a u8 alternative index, then the alternative
    template<typename View, typename... Alternatives>
    void field_variant(View& view, std::variant<Alternatives...>& value)
    {
        static_assert(sizeof...(Alternatives) <= 256);
        auto index = static_cast<std::uint8_t>(value.index());
        view.field(index);
        field_alternative(view, value, index);
    }

    // An alternative with no fields
    struct no_fields
    {
        bool operator==(const no_fields&) const = default;

        template<typename View>
        void serialize(View&)
        {}
    };

    // ---- property_value: a u8 tag, then the value (02 §6.1)

    enum class property_type : std::uint8_t
    {
        boolean,
        integer,
        number,
        text,
        vector3
    };

    constexpr enum_range<property_type> enum_values(property_type) noexcept
    {
        return { property_type::boolean, property_type::vector3 };
    }

    struct property_value
    {
        // The alternatives in property_type's order
        using value_type = std::variant<bool, std::int64_t, double, std::string, Eigen::Vector3d>;

        value_type value{ false };

        property_type type() const noexcept
        {
            return static_cast<property_type>(value.index());
        }

        template<typename View>
        void serialize(View& view)
        {
            property_type tag = type();
            view.field(tag);
            if constexpr (View::is_reader)
            {
                if (!view.ok())
                {
                    return;
                }
                switch (tag)
                {
                case property_type::boolean:
                    value.template emplace<0>();
                    break;
                case property_type::integer:
                    value.template emplace<1>();
                    break;
                case property_type::number:
                    value.template emplace<2>();
                    break;
                case property_type::text:
                    value.template emplace<3>();
                    break;
                case property_type::vector3:
                    value.template emplace<4>(Eigen::Vector3d::Zero());
                    break;
                }
            }
            std::visit([&](auto& alternative) { view.field(alternative); }, value);
        }
    };

    // ---- run_frame (04a §2.3): the run's ENU frame

    // The geodetic reference: the ITRF realisation (0 = ITRF2020) and its reference epoch
    struct datum
    {
        std::uint8_t realisation = 0;
        double epoch = 2020.0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(realisation);
            view.field(epoch);
        }
    };

    struct run_frame
    {
        std::uint64_t anchor_cell = 0; // the level-16 cell whose centre is the origin
        Eigen::Vector3d origin_wgs84 =
            Eigen::Vector3d::Zero(); // latitude, longitude in degrees, ellipsoidal height in m
        protocol::datum datum;
        double epoch = 2020.0; // the run's epoch, in decimal years

        template<typename View>
        void serialize(View& view)
        {
            view.field(anchor_cell);
            view.field(origin_wgs84);
            view.field(datum);
            view.field(epoch);
        }
    };

    // ---- vehicle_state (02a §3.2): what a host reports in advance and the World publishes

    struct vehicle_state
    {
        std::int64_t simulation_time_ns = 0; // must equal t_k
        protocol::pose pose; // the vehicle frame in the run frame (rear-axle centre on the ground; x forward, z up)
        Eigen::Vector3d linear_velocity = Eigen::Vector3d::Zero(); // vehicle frame
        Eigen::Vector3d angular_velocity = Eigen::Vector3d::Zero(); // vehicle frame
        Eigen::Vector3d acceleration = Eigen::Vector3d::Zero(); // vehicle frame
        double speed = 0.0; // m/s, signed
        float steering_angle = 0.0f; // rad, road-wheel angle; 0 for models without one
        bool discontinuity = false; // pose is a jump, not motion since the previous step

        template<typename View>
        void serialize(View& view)
        {
            view.field(simulation_time_ns);
            view.field(pose);
            view.field(linear_velocity);
            view.field(angular_velocity);
            view.field(acceleration);
            view.field(speed);
            view.field(steering_angle);
            view.field(discontinuity);
        }
    };

    // ---- diagnostic: one finding of a load, a subscription or a request, with the path of what it concerns

    enum class severity : std::uint8_t
    {
        info,
        warning,
        error
    };

    constexpr enum_range<severity> enum_values(severity) noexcept
    {
        return { severity::info, severity::error };
    }

    struct diagnostic
    {
        protocol::severity severity = severity::info;
        std::string path; // such as world.spawns[0].at
        std::string message;

        template<typename View>
        void serialize(View& view)
        {
            view.field(severity);
            view.field(path);
            view.field(message);
        }
    };

    // ---- phase timings: diagnostics only, excluded from determinism and --record-hashes (03 §6)

    struct phase_timing
    {
        std::string name;
        std::uint64_t microseconds = 0;

        template<typename View>
        void serialize(View& view)
        {
            view.field(name);
            view.field(microseconds);
        }
    };

    using phase_timings = std::vector<phase_timing>;
} // namespace avis::network::protocol

#endif
