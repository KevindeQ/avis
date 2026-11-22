// Pause on marker (docs/design/03-simulation-core.md §5.3)

#include "avis/simulation/pause_on_marker.h"

#include <algorithm>
#include <array>
#include <format>

namespace avis::simulation
{
    namespace
    {
        constexpr std::array<std::string_view, marker_kind_count> marker_kind_names{
            "contact_start", "contact_end",     "left_drivable",  "entered_drivable", "no_ground",   "host_fault",
            "warning",       "sensor_degraded", "sensor_no_data", "privileged_use",   "model_event", "long_step"
        };

        constexpr std::string_view model_event_prefix = "model_event:";

        template<typename String>
        result<pause_set> parse(const std::span<const String> entries)
        {
            pause_set set;
            for (const String& entry_string : entries)
            {
                const std::string_view entry{ entry_string };
                if (entry.starts_with(model_event_prefix))
                {
                    const std::string_view name = entry.substr(model_event_prefix.size());
                    if (name.empty())
                    {
                        return std::unexpected{ make_error(
                            generic_error_kind::invalid_configuration,
                            std::format("pause_on entry '{}' has no model event name", entry)) };
                    }
                    set.add_model_event(std::string{ name });
                    continue;
                }
                const std::optional<marker_kind> kind = marker_kind_from_string(entry);
                if (!kind)
                {
                    return std::unexpected{ make_error(
                        generic_error_kind::invalid_configuration,
                        std::format("pause_on entry '{}' isn't a marker kind", entry)) };
                }
                set.add(*kind);
            }
            return set;
        }
    } // namespace

    std::string_view to_string(const marker_kind kind) noexcept
    {
        const auto index = static_cast<std::size_t>(kind);
        return index < marker_kind_names.size() ? marker_kind_names[index] : std::string_view{ "unknown" };
    }

    std::optional<marker_kind> marker_kind_from_string(const std::string_view name) noexcept
    {
        for (std::size_t i = 0; i < marker_kind_names.size(); ++i)
        {
            if (marker_kind_names[i] == name)
            {
                return static_cast<marker_kind>(i);
            }
        }
        return std::nullopt;
    }

    result<pause_set> pause_set::from_strings(const std::span<const std::string> entries)
    {
        return parse(entries);
    }

    result<pause_set> pause_set::from_strings(const std::span<const std::string_view> entries)
    {
        return parse(entries);
    }

    const pause_set& pause_set::resolve(const pause_set& configured, const std::optional<pause_set>& scenario) noexcept
    {
        return scenario ? *scenario : configured;
    }

    bool pause_set::contains(const marker_kind kind) const noexcept
    {
        const auto index = static_cast<std::size_t>(kind);
        return index < marker_kind_count && kinds.test(index);
    }

    pause_set& pause_set::add(const marker_kind kind)
    {
        const auto index = static_cast<std::size_t>(kind);
        if (index < marker_kind_count)
        {
            kinds.set(index);
        }
        return *this;
    }

    pause_set& pause_set::add_model_event(std::string name)
    {
        add(marker_kind::model_event);
        if (std::ranges::find(model_event_names, name) == model_event_names.end())
        {
            model_event_names.push_back(std::move(name));
        }
        return *this;
    }

    bool pause_set::pauses(const marker& candidate) const noexcept
    {
        if (!contains(candidate.kind))
        {
            return false;
        }
        if (candidate.kind == marker_kind::model_event && !model_event_names.empty())
        {
            return std::ranges::find(model_event_names, candidate.name) != model_event_names.end();
        }
        return true;
    }

    std::optional<marker> pause_set::matches(const std::span<const marker> markers) const
    {
        const auto found = std::ranges::find_if(markers, [this](const marker& m) { return pauses(m); });
        if (found == markers.end())
        {
            return std::nullopt;
        }
        return *found;
    }
} // namespace avis::simulation
