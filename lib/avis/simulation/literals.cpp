// The unit literals of run files (docs/design/04-scenario-and-dataset.md §2.2–§2.4, §2.6)

#include "avis/simulation/literals.h"

#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <numbers>
#include <optional>
#include <system_error>

namespace avis::simulation
{
    namespace
    {
        error parse_error(const std::string_view text, const std::string_view what, const std::string_view why)
        {
            return error{
                .domain = error_domain::parse,
                .code = 0,
                .message = std::format("'{}' isn't {}: {}", text, what, why),
            };
        }

        bool is_digit(const char c) noexcept
        {
            return c >= '0' && c <= '9';
        }

        // The length of the number at the start of text: an optional '-' (when allowed), digits, and an optional
        // '.' with more digits, with at least one digit in all
        std::size_t number_length(const std::string_view text, const bool allow_negative) noexcept
        {
            std::size_t i = 0;
            if (allow_negative && i < text.size() && text[i] == '-')
            {
                ++i;
            }
            std::size_t digits = 0;
            while (i < text.size() && is_digit(text[i]))
            {
                ++i;
                ++digits;
            }
            if (i < text.size() && text[i] == '.')
            {
                ++i;
                while (i < text.size() && is_digit(text[i]))
                {
                    ++i;
                    ++digits;
                }
            }
            return digits == 0 ? 0 : i;
        }

        // A number with an optional unit suffix. Fails when the text doesn't start with a number.
        struct number_and_unit
        {
            std::string_view number;
            std::string_view unit;
        };

        std::optional<number_and_unit> split_number(const std::string_view text, const bool allow_negative) noexcept
        {
            const std::size_t length = number_length(text, allow_negative);
            if (length == 0)
            {
                return std::nullopt;
            }
            return number_and_unit{ text.substr(0, length), text.substr(length) };
        }

        std::optional<double> to_double(const std::string_view number) noexcept
        {
            double value = 0.0;
            const auto [end, code] =
                std::from_chars(number.data(), number.data() + number.size(), value, std::chars_format::fixed);
            if (code != std::errc{} || end != number.data() + number.size() || !std::isfinite(value))
            {
                return std::nullopt;
            }
            return value;
        }

        // The shortest fixed-notation text that parses back to the same double (no exponent, which the parsers
        // don't accept)
        std::string format_number(double value)
        {
            if (value == 0.0)
            {
                value = 0.0; // no "-0"
            }
            std::array<char, 400> buffer{};
            const auto [end, code] =
                std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, std::chars_format::fixed);
            if (code != std::errc{})
            {
                return std::format("{}", value);
            }
            return std::string{ buffer.data(), end };
        }

        const char* why_not_a_number(const std::string_view text, const bool allow_negative) noexcept
        {
            if (text.empty())
            {
                return "it's empty";
            }
            if (text.front() == '-' && !allow_negative)
            {
                return "it's negative";
            }
            if (text.front() == ' ' || text.back() == ' ')
            {
                return "it has spaces";
            }
            return "it doesn't start with a number";
        }

        struct duration_unit
        {
            std::string_view name;
            std::int64_t nanoseconds;
        };

        // Largest first, for formatting
        constexpr std::array<duration_unit, 4> duration_units{
            { { "s", 1'000'000'000 }, { "ms", 1'000'000 }, { "us", 1'000 }, { "ns", 1 } }
        };
    } // namespace

    // --- Durations ---

    result<simulation_duration> parse_duration(const std::string_view text)
    {
        constexpr std::string_view what = "a duration";
        const std::optional<number_and_unit> parts = split_number(text, false);
        if (!parts)
        {
            return std::unexpected{ parse_error(text, what, why_not_a_number(text, false)) };
        }

        const duration_unit* unit = nullptr;
        for (const duration_unit& candidate : duration_units)
        {
            if (candidate.name == parts->unit)
            {
                unit = &candidate;
            }
        }
        if (unit == nullptr)
        {
            return std::unexpected{ parse_error(
                text,
                what,
                parts->unit.empty() ? "it has no unit (ns, us, ms or s)" :
                                      "the unit isn't one of ns, us, ms or s, written right after the number") };
        }

        // Exact decimal arithmetic: whole part and fraction digits as integers
        const std::string_view number = parts->number;
        const std::size_t point = number.find('.');
        const std::string_view whole_digits = number.substr(0, point);
        std::string_view fraction_digits =
            point == std::string_view::npos ? std::string_view{} : number.substr(point + 1);
        while (!fraction_digits.empty() && fraction_digits.back() == '0')
        {
            fraction_digits.remove_suffix(1);
        }

        constexpr std::int64_t maximum = std::numeric_limits<std::int64_t>::max();
        std::int64_t whole = 0;
        if (!whole_digits.empty())
        {
            const auto [end, code] =
                std::from_chars(whole_digits.data(), whole_digits.data() + whole_digits.size(), whole);
            if (code != std::errc{})
            {
                return std::unexpected{ parse_error(text, what, "it's too long") };
            }
        }

        std::int64_t fraction_nanoseconds = 0;
        if (!fraction_digits.empty())
        {
            // At most 9 significant fraction digits can be whole nanoseconds, since the largest unit is 10^9 ns
            if (fraction_digits.size() > 9)
            {
                return std::unexpected{ parse_error(text, what, "it isn't a whole number of nanoseconds") };
            }
            std::int64_t fraction = 0;
            std::from_chars(fraction_digits.data(), fraction_digits.data() + fraction_digits.size(), fraction);
            std::int64_t denominator = 1;
            for (std::size_t i = 0; i < fraction_digits.size(); ++i)
            {
                denominator *= 10;
            }
            const std::int64_t scaled = fraction * unit->nanoseconds; // < 10^9 × 10^9, fits
            if (scaled % denominator != 0)
            {
                return std::unexpected{ parse_error(text, what, "it isn't a whole number of nanoseconds") };
            }
            fraction_nanoseconds = scaled / denominator;
        }

        if (whole > (maximum - fraction_nanoseconds) / unit->nanoseconds)
        {
            return std::unexpected{ parse_error(text, what, "it's too long") };
        }
        return simulation_duration{ whole * unit->nanoseconds + fraction_nanoseconds };
    }

    std::string format_duration(const simulation_duration duration)
    {
        const std::int64_t count = duration.count();
        if (count == 0)
        {
            return "0s";
        }
        for (const duration_unit& unit : duration_units)
        {
            if (count % unit.nanoseconds == 0)
            {
                return std::format("{}{}", count / unit.nanoseconds, unit.name);
            }
        }
        return std::format("{}ns", count); // unreachable: every count is a whole number of ns
    }

    // --- Distances ---

    result<double> parse_distance(const std::string_view text)
    {
        constexpr std::string_view what = "a distance";
        const std::optional<number_and_unit> parts = split_number(text, false);
        if (!parts)
        {
            return std::unexpected{ parse_error(text, what, why_not_a_number(text, false)) };
        }
        if (parts->unit != "m")
        {
            return std::unexpected{ parse_error(
                text,
                what,
                parts->unit.empty() ? "it has no unit (m)" : "the unit isn't m, written right after the number") };
        }
        const std::optional<double> value = to_double(parts->number);
        if (!value)
        {
            return std::unexpected{ parse_error(text, what, "the number is out of range") };
        }
        return *value;
    }

    std::string format_distance(const double metres)
    {
        return format_number(metres) + "m";
    }

    // --- Angles ---

    double angle::radians() const noexcept
    {
        return unit == angle_unit::degrees ? value * (std::numbers::pi / 180.0) : value;
    }

    result<parsed_angle> parse_angle(const std::string_view text)
    {
        constexpr std::string_view what = "an angle";
        const std::optional<number_and_unit> parts = split_number(text, true);
        if (!parts)
        {
            return std::unexpected{ parse_error(text, what, why_not_a_number(text, true)) };
        }

        angle_unit unit = angle_unit::radians;
        bool bare = false;
        if (parts->unit == "deg")
        {
            unit = angle_unit::degrees;
        }
        else if (parts->unit == "rad")
        {
            unit = angle_unit::radians;
        }
        else if (parts->unit.empty())
        {
            bare = true;
        }
        else
        {
            return std::unexpected{ parse_error(
                text, what, "the unit isn't deg or rad, written right after the number") };
        }

        const std::optional<double> value = to_double(parts->number);
        if (!value)
        {
            return std::unexpected{ parse_error(text, what, "the number is out of range") };
        }
        return parsed_angle{ angle{ *value, unit }, bare };
    }

    std::string format_angle(const angle value)
    {
        return format_number(value.value) + (value.unit == angle_unit::degrees ? "deg" : "rad");
    }

    // --- Hashes ---

    result<std::uint64_t> parse_hash(const std::string_view text)
    {
        constexpr std::string_view what = "a content hash";
        if (text.size() != 16)
        {
            return std::unexpected{ parse_error(
                text, what, std::format("it has {} characters, not 16 hexadecimal digits", text.size())) };
        }
        std::uint64_t hash = 0;
        for (const char c : text)
        {
            std::uint64_t digit = 0;
            if (c >= '0' && c <= '9')
            {
                digit = static_cast<std::uint64_t>(c - '0');
            }
            else if (c >= 'a' && c <= 'f')
            {
                digit = static_cast<std::uint64_t>(c - 'a' + 10);
            }
            else if (c >= 'A' && c <= 'F')
            {
                digit = static_cast<std::uint64_t>(c - 'A' + 10);
            }
            else
            {
                return std::unexpected{ parse_error(text, what, "it has a character that isn't a hexadecimal digit") };
            }
            hash = (hash << 4) | digit;
        }
        return hash;
    }

    std::string format_hash(const std::uint64_t hash)
    {
        return std::format("{:016x}", hash);
    }

    // --- Cells ---

    result<cell_xyz> parse_cell_id(const std::string_view text)
    {
        constexpr std::string_view what = "a cell id (z/x/y)";
        std::array<std::uint32_t, 3> values{};
        std::size_t start = 0;
        for (std::size_t i = 0; i < values.size(); ++i)
        {
            const std::size_t end = i + 1 < values.size() ? text.find('/', start) : text.size();
            if (end == std::string_view::npos)
            {
                return std::unexpected{ parse_error(text, what, "it doesn't have three parts separated by '/'") };
            }
            const std::string_view part = text.substr(start, end - start);
            if (part.empty() || part.find_first_not_of("0123456789") != std::string_view::npos)
            {
                return std::unexpected{ parse_error(text, what, "each part must be a decimal number") };
            }
            const auto [last, code] = std::from_chars(part.data(), part.data() + part.size(), values[i]);
            if (code != std::errc{})
            {
                return std::unexpected{ parse_error(text, what, "a part is out of range") };
            }
            start = end + 1;
        }

        if (values[0] > maximum_cell_level)
        {
            return std::unexpected{ parse_error(text, what, std::format("the level is above {}", maximum_cell_level)) };
        }
        const auto level = static_cast<std::uint8_t>(values[0]);
        const std::uint64_t size = std::uint64_t{ 1 } << level;
        if (values[1] >= size || values[2] >= size)
        {
            return std::unexpected{ parse_error(text, what, std::format("x and y must be below 2^{}", level)) };
        }
        return cell_xyz{ level, values[1], values[2] };
    }

    std::string format_cell_id(const cell_xyz cell)
    {
        return std::format("{}/{}/{}", cell.level, cell.x, cell.y);
    }
} // namespace avis::simulation
