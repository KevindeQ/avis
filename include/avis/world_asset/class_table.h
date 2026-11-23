#ifndef AVIS_WORLD_ASSET_CLASS_TABLE_H
#define AVIS_WORLD_ASSET_CLASS_TABLE_H

// Avis's class table (docs/design/04a-mesh-world.md §5, D-253): every face of a world carries one class from it, and
// each source's labels are mapped onto it. The table is generated at build time from data/world/class_table.yaml, the
// file the world builder reads too (avis_world.class_table), so the two sides can't drift. Ids are stable within the
// world asset pack's major version.

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace avis::world_asset
{
    using class_id = std::uint8_t;

    // The groups of 04a §5's table, in its order
    enum class class_group : std::uint8_t
    {
        driving_surface,
        other_ground,
        structure,
        street_furniture,
        vegetation,
        movable,
        fallback
    };

    // The group's name in class_table.yaml ("driving_surface", …)
    std::string_view to_string(class_group group) noexcept;

    struct class_info
    {
        class_id id = 0;
        std::string_view name; // snake_case, as in class_table.yaml
        class_group group = class_group::fallback;
        bool ground = false; // a wheel can stand on it, below the slope limit
        bool drivable = false; // where a car should be (D-258); every drivable class is ground
        bool movable = false; // never part of the static mesh: actors only (04a §7)
        std::optional<double> default_friction; // the default material's; empty where nothing drives
        std::optional<double> default_rolling_resistance; // the default material's hint; empty where nothing drives
        double default_reflectivity = 0.0; // lidar reflectivity in [0, 1] (04b §8.3, 05 §8.1)

        friend bool operator==(const class_info&, const class_info&) = default;
    };

    class class_table
    {
    public:
        // classes must be sorted by id, with unique ids and names; avis_class_table() is
        constexpr class_table(
            const std::uint32_t version,
            const double slope_limit_deg,
            const std::span<const class_info> classes) noexcept :
            version_{ version },
            slope_limit_deg_{ slope_limit_deg },
            classes_{ classes }
        {}

        // class_table.yaml's version: a reader compares it with the version a pack was written with
        [[nodiscard]] std::uint32_t version() const noexcept
        {
            return version_;
        }

        // A ground-class face steeper than this is an obstacle (30°)
        [[nodiscard]] double slope_limit_deg() const noexcept
        {
            return slope_limit_deg_;
        }

        // Every class, by id
        [[nodiscard]] std::span<const class_info> classes() const noexcept
        {
            return classes_;
        }

        // nullptr when the table has no such class
        [[nodiscard]] const class_info* find(class_id id) const noexcept;
        [[nodiscard]] const class_info* find(std::string_view name) const noexcept;

        // False for an id the table doesn't have
        [[nodiscard]] bool is_ground(class_id id) const noexcept;
        [[nodiscard]] bool is_drivable(class_id id) const noexcept;

        // Everything that isn't ground is an obstacle, and so is a ground-class face steeper than the slope limit: kerb
        // sides are obstacles, kerb tops ground (04a §5). An id the table doesn't have is an obstacle. `unknown` faces
        // take ground or obstacle from geometry before this is asked (04b §8.2), as in the world builder.
        [[nodiscard]] bool is_obstacle(class_id id, double face_slope_deg) const noexcept;

    private:
        std::uint32_t version_ = 0;
        double slope_limit_deg_ = 0.0;
        std::span<const class_info> classes_;
    };

    // Avis's table, generated from data/world/class_table.yaml
    const class_table& avis_class_table() noexcept;
} // namespace avis::world_asset

#endif // AVIS_WORLD_ASSET_CLASS_TABLE_H
