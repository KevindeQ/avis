#ifndef AVIS_SIMULATION_PAUSE_ON_MARKER_H
#define AVIS_SIMULATION_PAUSE_ON_MARKER_H

// Pause on marker (docs/design/03-simulation-core.md §5.3): the marker kinds, and model-event names, that pause a run
// at the commit of the step they occur in. The marker type here is protocol-independent; the Workbench maps its
// timeline events (02 §6.8) onto it.
//
// A fault always pauses, whether or not host_fault is in the set: the tick controller handles faults itself.

#include "avis/error.h"
#include "avis/simulation/time.h"

#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::simulation
{
    // The timeline event kinds of 02 §6.8, plus the Workbench's own long_step (03 §4.3)
    enum class marker_kind : std::uint8_t
    {
        contact_start,
        contact_end,
        left_drivable,
        entered_drivable,
        no_ground,
        host_fault,
        warning,
        sensor_degraded,
        sensor_no_data,
        privileged_use,
        model_event,
        long_step
    };

    inline constexpr std::size_t marker_kind_count = 12;

    // The pause_on name, which is the enumerator's name ("contact_start")
    std::string_view to_string(marker_kind kind) noexcept;

    std::optional<marker_kind> marker_kind_from_string(std::string_view name) noexcept;

    struct marker
    {
        marker_kind kind = marker_kind::warning;
        std::string host_id; // the host it concerns, or empty
        std::string name; // a model event's name, a contact's type, a privileged request
        std::string message; // shown when the marker is clicked
        step_index step = 0;

        bool operator==(const marker&) const = default;
    };

    struct pause_set
    {
        std::bitset<marker_kind_count> kinds;

        // When not empty, a model_event matches only by these names; when empty, any model_event matches if
        // model_event is in kinds
        std::vector<std::string> model_event_names;

        // Parses a pause_on list (workbench.yaml, the scenario's visualization.pause_on, 04 §2.2). Each entry is a
        // marker kind's name, or "model_event:<name>" for a model event by name (which also adds model_event).
        // An unknown kind or an empty model-event name fails with generic_error_kind::invalid_configuration naming
        // the entry.
        static result<pause_set> from_strings(std::span<const std::string> entries);
        static result<pause_set> from_strings(std::span<const std::string_view> entries);

        // The set that applies to a run: the scenario's list replaces the configured one, even an empty list
        static const pause_set& resolve(const pause_set& configured, const std::optional<pause_set>& scenario) noexcept;

        bool contains(marker_kind kind) const noexcept;
        pause_set& add(marker_kind kind);
        pause_set& add_model_event(std::string name);

        // Whether this marker pauses
        bool pauses(const marker& candidate) const noexcept;

        // The first marker that pauses, in the order given
        std::optional<marker> matches(std::span<const marker> markers) const;

        bool operator==(const pause_set&) const = default;
    };
} // namespace avis::simulation

#endif
