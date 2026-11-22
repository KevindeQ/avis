#ifndef AVIS_SIMULATION_LITERALS_H
#define AVIS_SIMULATION_LITERALS_H

// The unit literals of run files (docs/design/04-scenario-and-dataset.md §2.2–§2.4, §2.6): durations (20ms, 0.3s),
// distances (250m), angles (90deg, 0.61rad), content hashes (16 hex digits) and quadtree cells (16/34311/22477).
//
// The text is exactly a number and its unit: no space, no sign where negatives aren't allowed, no exponent. A parse
// failure is error_domain::parse, with the offending text in the message.

#include "avis/error.h"
#include "avis/simulation/time.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace avis::simulation
{
    // --- Durations: ns, us, ms, s ---

    // A non-negative decimal number and a unit, exactly a whole number of nanoseconds: "20ms", "0.3s", "120s",
    // "1500us". "1.5ns", "20 ms", "-5ms" and "20min" are rejected.
    result<simulation_duration> parse_duration(std::string_view text);

    // The largest unit in which the duration is a whole number: 20ms -> "20ms", 1500ms -> "1500ms", 0 -> "0s".
    // parse_duration(format_duration(d)) == d for every non-negative d.
    std::string format_duration(simulation_duration duration);

    // --- Distances: m ---

    // A non-negative, finite number of metres: "20m", "250m", "0.5m". "3km" and "-1m" are rejected.
    result<double> parse_distance(std::string_view text);

    // The shortest text that parses back to the same double: 250.0 -> "250m", 0.5 -> "0.5m"
    std::string format_distance(double metres);

    // --- Angles: deg, rad, or a bare number in radians ---

    enum class angle_unit : std::uint8_t
    {
        radians,
        degrees
    };

    // An angle as written, so saving keeps the unit the author chose
    struct angle
    {
        double value = 0.0;
        angle_unit unit = angle_unit::radians;

        static constexpr angle from_radians(const double radians) noexcept
        {
            return { radians, angle_unit::radians };
        }

        static constexpr angle from_degrees(const double degrees) noexcept
        {
            return { degrees, angle_unit::degrees };
        }

        double radians() const noexcept;

        bool operator==(const angle&) const = default;
    };

    struct parsed_angle
    {
        angle value;

        // No unit was given, so the number is radians; the loader warns and suggests a suffix (task 15 Open points)
        bool bare = false;

        bool operator==(const parsed_angle&) const = default;
    };

    // A finite number, possibly negative, with "deg" or "rad", or without a unit (radians): "90deg", "-0.61rad",
    // "1.5708"
    result<parsed_angle> parse_angle(std::string_view text);

    // The value with its unit: "90deg", "0.61rad" (shortest round-trip text)
    std::string format_angle(angle value);

    // --- Content hashes (04 §2.6): xxh3-64 as 16 hex digits ---

    // Exactly 16 hexadecimal digits, either case
    result<std::uint64_t> parse_hash(std::string_view text);

    // 16 lowercase hexadecimal digits
    std::string format_hash(std::uint64_t hash);

    // --- Quadtree cells (04a §3): z/x/y over the Web Mercator tiling ---

    // The id's layout keeps the level in 5 bits and x and y interleaved in the other 59, so 29 is the deepest level
    inline constexpr std::uint8_t maximum_cell_level = 29;

    // A cell as z/x/y. A stand-in until avis::geo::cell_id (task 16.1) exists, with the same rules: the level at most
    // maximum_cell_level, and x and y below 2^level.
    struct cell_xyz
    {
        std::uint8_t level = 0;
        std::uint32_t x = 0;
        std::uint32_t y = 0;

        bool operator==(const cell_xyz&) const = default;
    };

    // "16/34311/22477": three decimal numbers separated by '/', without signs or spaces
    result<cell_xyz> parse_cell_id(std::string_view text);

    std::string format_cell_id(cell_xyz cell);
} // namespace avis::simulation

#endif
