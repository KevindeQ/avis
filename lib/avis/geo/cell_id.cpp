#include "avis/geo/cell_id.h"

#include "avis/detail/check.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <numbers>
#include <system_error>

namespace avis::geo
{
    namespace
    {
        // Moves bit i of a 32-bit value to bit 2i
        std::uint64_t spread_bits(const std::uint32_t value) noexcept
        {
            std::uint64_t bits = value;
            bits = (bits | (bits << 16)) & 0x0000FFFF0000FFFFull;
            bits = (bits | (bits << 8)) & 0x00FF00FF00FF00FFull;
            bits = (bits | (bits << 4)) & 0x0F0F0F0F0F0F0F0Full;
            bits = (bits | (bits << 2)) & 0x3333333333333333ull;
            bits = (bits | (bits << 1)) & 0x5555555555555555ull;
            return bits;
        }

        // The inverse of spread_bits: collects the even bits
        std::uint32_t compact_bits(std::uint64_t bits) noexcept
        {
            bits &= 0x5555555555555555ull;
            bits = (bits | (bits >> 1)) & 0x3333333333333333ull;
            bits = (bits | (bits >> 2)) & 0x0F0F0F0F0F0F0F0Full;
            bits = (bits | (bits >> 4)) & 0x00FF00FF00FF00FFull;
            bits = (bits | (bits >> 8)) & 0x0000FFFF0000FFFFull;
            bits = (bits | (bits >> 16)) & 0x00000000FFFFFFFFull;
            return static_cast<std::uint32_t>(bits);
        }

        error invalid_cell(std::string message)
        {
            return make_error(generic_error_kind::invalid_configuration, std::move(message));
        }

        error parse_error(const std::string_view text, const std::string_view why)
        {
            return error{
                .domain = error_domain::parse,
                .code = 0,
                .message = std::format("'{}' isn't a cell id (z/x/y): {}", text, why),
            };
        }

        // Python's float %, so the twin's results agree: the remainder takes the divisor's sign
        double floored_remainder(const double value, const double divisor) noexcept
        {
            double remainder = std::fmod(value, divisor);
            if (remainder != 0.0 && ((remainder < 0.0) != (divisor < 0.0)))
            {
                remainder += divisor;
            }
            return remainder;
        }

        std::string_view trim(std::string_view text) noexcept
        {
            constexpr std::string_view whitespace = " \t\r\n\f\v";
            const std::size_t first = text.find_first_not_of(whitespace);
            if (first == std::string_view::npos)
            {
                return {};
            }
            return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
        }
    } // namespace

    const double mercator_maximum_latitude_deg = degrees(std::atan(std::sinh(std::numbers::pi)));

    result<cell_id> cell_id::from_xyz(const std::uint8_t level, const std::uint32_t x, const std::uint32_t y)
    {
        if (level > maximum_level)
        {
            return std::unexpected(invalid_cell(std::format("cell level {} is outside 0..{}", level, maximum_level)));
        }
        const std::uint64_t side = std::uint64_t{ 1 } << level;
        if (x >= side || y >= side)
        {
            return std::unexpected(
                invalid_cell(std::format("cell {}/{}/{} is outside the level's 0..{}", level, x, y, side - 1)));
        }
        return cell_id{ (std::uint64_t{ level } << level_shift) | (spread_bits(x) << 1) | spread_bits(y) };
    }

    result<cell_id> cell_id::from_value(const std::uint64_t value)
    {
        const auto level = static_cast<std::uint8_t>(value >> level_shift);
        if (level > maximum_level)
        {
            return std::unexpected(invalid_cell(std::format("{:#018x} isn't a cell id: level {}", value, level)));
        }
        if (((value & morton_mask) >> (2 * level)) != 0)
        {
            return std::unexpected(
                invalid_cell(std::format("cell id {:#018x} has Morton bits above its level {}", value, level)));
        }
        return cell_id{ value };
    }

    cell_id cell_id::containing(const geodetic& point, std::uint8_t level)
    {
        if (!AVIS_CHECK("geo", level <= maximum_level, "cell_id::containing: level above maximum_level"))
        {
            level = maximum_level;
        }
        const auto [x_fraction, y_fraction] = mercator_fractions(point);
        const double side = static_cast<double>(std::uint64_t{ 1 } << level);
        const auto last = static_cast<std::int64_t>(side) - 1;
        const auto x = std::clamp(static_cast<std::int64_t>(std::floor(x_fraction * side)), std::int64_t{ 0 }, last);
        const auto y = std::clamp(static_cast<std::int64_t>(std::floor(y_fraction * side)), std::int64_t{ 0 }, last);
        return *from_xyz(level, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));
    }

    result<cell_id> cell_id::from_string(const std::string_view text)
    {
        const std::string_view trimmed = trim(text);
        std::array<std::string_view, 3> fields;
        std::size_t count = 0;
        for (std::size_t start = 0;;)
        {
            const std::size_t end = trimmed.find('/', start);
            if (count == fields.size())
            {
                return std::unexpected(parse_error(text, "it needs three parts"));
            }
            fields[count++] = trimmed.substr(start, end == std::string_view::npos ? end : end - start);
            if (end == std::string_view::npos)
            {
                break;
            }
            start = end + 1;
        }
        if (count != fields.size())
        {
            return std::unexpected(parse_error(text, "it needs three parts"));
        }

        std::array<std::uint64_t, 3> parts{};
        for (std::size_t part = 0; part < parts.size(); ++part)
        {
            const std::string_view digits = fields[part];
            if (digits.empty() || !std::ranges::all_of(digits, [](const char c) { return c >= '0' && c <= '9'; }))
            {
                return std::unexpected(parse_error(text, "each part is a decimal number"));
            }
            const auto [last, code] = std::from_chars(digits.data(), digits.data() + digits.size(), parts[part]);
            if (code != std::errc{} || parts[part] > 0xFFFF'FFFFull)
            {
                return std::unexpected(parse_error(text, "a part is out of range"));
            }
        }
        if (parts[0] > maximum_level)
        {
            return std::unexpected(parse_error(text, std::format("the level is outside 0..{}", maximum_level)));
        }
        result<cell_id> cell = from_xyz(
            static_cast<std::uint8_t>(parts[0]),
            static_cast<std::uint32_t>(parts[1]),
            static_cast<std::uint32_t>(parts[2]));
        if (!cell)
        {
            return std::unexpected(parse_error(text, cell.error().message));
        }
        return cell;
    }

    std::uint32_t cell_id::x() const noexcept
    {
        return compact_bits(morton() >> 1);
    }

    std::uint32_t cell_id::y() const noexcept
    {
        return compact_bits(morton());
    }

    cell_id cell_id::parent() const noexcept
    {
        if (!AVIS_CHECK("geo", level() > 0, "cell_id::parent: the level-0 cell has no parent"))
        {
            return *this;
        }
        return cell_id{ (std::uint64_t{ level() - 1u } << level_shift) | (morton() >> 2) };
    }

    cell_id cell_id::ancestor(const std::uint8_t level) const noexcept
    {
        if (!AVIS_CHECK("geo", level <= this->level(), "cell_id::ancestor: the level is finer than the cell's"))
        {
            return *this;
        }
        return cell_id{ (std::uint64_t{ level } << level_shift) | (morton() >> (2 * (this->level() - level))) };
    }

    std::array<cell_id, 4> cell_id::children() const noexcept
    {
        if (!AVIS_CHECK("geo", level() < maximum_level, "cell_id::children: a cell at maximum_level has none"))
        {
            return { *this, *this, *this, *this };
        }
        const std::uint64_t base = (std::uint64_t{ level() + 1u } << level_shift) | (morton() << 2);
        return { cell_id{ base }, cell_id{ base | 1 }, cell_id{ base | 2 }, cell_id{ base | 3 } };
    }

    bool cell_id::contains(const cell_id other) const noexcept
    {
        return other.level() >= level() && other.ancestor(level()) == *this;
    }

    std::string cell_id::to_string() const
    {
        return std::format("{}/{}/{}", level(), x(), y());
    }

    std::array<double, 2> mercator_fractions(const geodetic& point) noexcept
    {
        const double longitude = floored_remainder(point.longitude_deg + 180.0, 360.0) - 180.0;
        const double latitude =
            std::clamp(point.latitude_deg, -mercator_maximum_latitude_deg, mercator_maximum_latitude_deg);
        const double x_fraction = (longitude + 180.0) / 360.0;
        const double y_fraction = (1.0 - std::asinh(std::tan(radians(latitude))) / std::numbers::pi) / 2.0;
        return { x_fraction, y_fraction };
    }

    geodetic grid_corner_geodetic(const std::uint8_t level, const double x, const double y) noexcept
    {
        const double side = static_cast<double>(std::uint64_t{ 1 } << level);
        const double longitude = x / side * 360.0 - 180.0;
        const double latitude = degrees(std::atan(std::sinh(std::numbers::pi * (1.0 - 2.0 * y / side))));
        return { latitude, longitude, 0.0 };
    }

    geodetic cell_centre_geodetic(const cell_id cell) noexcept
    {
        return grid_corner_geodetic(cell.level(), cell.x() + 0.5, cell.y() + 0.5);
    }
} // namespace avis::geo
