#ifndef AVIS_GEO_CELL_ID_H
#define AVIS_GEO_CELL_ID_H

// Cells of the quadtree over the Web Mercator plane (EPSG:3857 tiling, z/x/y with y growing southwards;
// docs/design/04a-mesh-world.md §3). A cell id is a 64-bit integer with the level in the top 5 bits (59–63) and x and y
// interleaved in Morton order below: bit i of x at bit 2i + 1, bit i of y at bit 2i. So a parent is a shift away, and
// ids order by level first, then along the Z curve. Mercator defines only the cells, never geometry.

#include "avis/error.h"
#include "avis/geo/geodetic.h"

#include <array>
#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

namespace avis::geo
{
    // --- Levels (04a §3.2, D-260) ---

    inline constexpr std::uint8_t catalogue_level = 14;
    inline constexpr std::uint8_t anchor_level = 16;
    inline constexpr std::uint8_t coarsest_lod_level = 17;
    inline constexpr std::uint8_t finest_lod_level = 19;
    inline constexpr std::uint8_t leaf_level = 20;
    inline constexpr std::uint8_t maximum_level = 29; // 5 level bits above 2 × 29 Morton bits

    // The latitude where the Web Mercator square ends: atan(sinh(π)), about 85.0511°
    extern const double mercator_maximum_latitude_deg;

    class cell_id
    {
    public:
        // The level-0 cell
        constexpr cell_id() noexcept = default;

        // Fails with generic_error_kind::invalid_configuration for a level above maximum_level or x, y outside
        // 0 … 2^level − 1
        static result<cell_id> from_xyz(std::uint8_t level, std::uint32_t x, std::uint32_t y);

        // Fails with generic_error_kind::invalid_configuration for a level above maximum_level or Morton bits above
        // the level's
        static result<cell_id> from_value(std::uint64_t value);

        // The cell whose Mercator square contains the point, half-open like floor. Latitudes beyond the Mercator
        // square are clamped to its edge rows; longitude 180° is −180°. The height is ignored. level ≤ maximum_level
        // (a debug check; a larger one is clamped).
        static cell_id containing(const geodetic& point, std::uint8_t level);

        // "z/x/y" (surrounding whitespace allowed); fails with error_domain::parse
        static result<cell_id> from_string(std::string_view text);

        std::uint64_t value() const noexcept
        {
            return value_;
        }

        std::uint8_t level() const noexcept
        {
            return static_cast<std::uint8_t>(value_ >> level_shift);
        }

        std::uint32_t x() const noexcept;
        std::uint32_t y() const noexcept;

        // The cell one level up. The level-0 cell has none (a debug check; it returns itself).
        cell_id parent() const noexcept;

        // The cell containing this one at level (≤ this level; a debug check, it returns itself otherwise)
        cell_id ancestor(std::uint8_t level) const noexcept;

        // The four children in id order: (x0, y0), (x0, y1), (x1, y0), (x1, y1). A cell at maximum_level has none
        // (a debug check; it returns four copies of itself).
        std::array<cell_id, 4> children() const noexcept;

        // This cell or one of its descendants
        bool contains(cell_id other) const noexcept;

        std::string to_string() const;

        friend constexpr auto operator<=>(cell_id, cell_id) noexcept = default;

    private:
        static constexpr int level_shift = 59;
        static constexpr std::uint64_t morton_mask = (std::uint64_t{ 1 } << level_shift) - 1;

        constexpr explicit cell_id(const std::uint64_t value) noexcept : value_{ value } {}

        std::uint64_t morton() const noexcept
        {
            return value_ & morton_mask;
        }

        std::uint64_t value_ = 0;
    };

    // The point's position on the Web Mercator square as fractions in [0, 1]: x east, y south
    std::array<double, 2> mercator_fractions(const geodetic& point) noexcept;

    // The geodetic position (height 0) of a grid position on the level's Mercator square. Integer x and y in
    // 0 … 2^level are cell corners: (x, y) is the north-west corner of cell (x, y).
    geodetic grid_corner_geodetic(std::uint8_t level, double x, double y) noexcept;

    // The centre of the cell's Mercator square, on the ellipsoid
    geodetic cell_centre_geodetic(cell_id cell) noexcept;
} // namespace avis::geo

#endif
