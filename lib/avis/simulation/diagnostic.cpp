// Diagnostics for run files (docs/design/04-scenario-and-dataset.md §2.5)

#include "avis/simulation/diagnostic.h"

#include <algorithm>
#include <format>

namespace avis::simulation
{
    std::string_view to_string(const diagnostic_severity severity) noexcept
    {
        switch (severity)
        {
        case diagnostic_severity::error:
            return "error";
        case diagnostic_severity::warning:
            return "warning";
        }
        return "unknown";
    }

    bool has_errors(const std::span<const diagnostic> diagnostics) noexcept
    {
        return std::ranges::any_of(
            diagnostics, [](const diagnostic& d) { return d.severity == diagnostic_severity::error; });
    }

    std::size_t count(const std::span<const diagnostic> diagnostics, const diagnostic_severity severity) noexcept
    {
        return static_cast<std::size_t>(
            std::ranges::count_if(diagnostics, [severity](const diagnostic& d) { return d.severity == severity; }));
    }

    std::string format_diagnostic(const diagnostic& d)
    {
        std::string text;
        if (d.location)
        {
            text = std::format("{}:{}:{}: ", d.location->file, d.location->line, d.location->column);
        }
        if (!d.path.empty())
        {
            text += d.path;
            text += ": ";
        }
        text += d.message;
        return text;
    }
} // namespace avis::simulation
