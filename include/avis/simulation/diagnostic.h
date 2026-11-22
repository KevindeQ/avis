#ifndef AVIS_SIMULATION_DIAGNOSTIC_H
#define AVIS_SIMULATION_DIAGNOSTIC_H

// Diagnostics for run files (docs/design/04-scenario-and-dataset.md §2.5): validation collects every problem, not
// just the first, each with the key path and, when it came from a file, its position.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace avis::simulation
{
    enum class diagnostic_severity : std::uint8_t
    {
        error,
        warning
    };

    std::string_view to_string(diagnostic_severity severity) noexcept;

    // A position in a file, counted from 1 (yaml-cpp's Mark counts from 0; the loader converts)
    struct source_location
    {
        std::string file;
        int line = 0;
        int column = 0;

        bool operator==(const source_location&) const = default;
    };

    struct diagnostic
    {
        diagnostic_severity severity = diagnostic_severity::error;

        // Dots and indices, starting with the file's role: world.spawns[1].on_route, host-a.sensors[0].mount,
        // host.model.parameters.pid.kp
        std::string path;

        std::string message;
        std::optional<source_location> location;

        bool operator==(const diagnostic&) const = default;
    };

    // Whether any diagnostic is an error
    bool has_errors(std::span<const diagnostic> diagnostics) noexcept;

    std::size_t count(std::span<const diagnostic> diagnostics, diagnostic_severity severity) noexcept;

    // "file:line:column: path: message". Without a location the position is left out, and without a path the path.
    // The severity isn't part of it; the problems list shows it separately (to_string).
    std::string format_diagnostic(const diagnostic& d);
} // namespace avis::simulation

#endif
