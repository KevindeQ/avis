#ifndef AVIS_WORKBENCH_SIMULATION_RUN_HISTORY_H
#define AVIS_WORKBENCH_SIMULATION_RUN_HISTORY_H

// The run so far (docs/design/12-workbench.md §11.3, §11.4): every signal's (step, value) pairs, and the markers.
//
// - The simulation thread makes a history_step for each committed step: the numeric properties the step set (02 §6.5),
//   the World's and hosts' timings as `timing.*` signals, and the step's markers (the timeline events, the Workbench's
//   own long_step). A host_fault marker comes with the failure, outside a step. It posts them to the GUI (gui_sink),
//   which keeps the run_history for the timeline and the plots.
// - A signal's name is "<source>/<key>" for a property of the source's own vehicle ("host-a/control.steering", 04
//   §2.2's visualization.plots), "<source>/<entity name>/<key>" for another entity's, and
//   "timing.<process>.<phase>" for a timing ("timing.world.advance_wait", "timing.host-a.advance"), in milliseconds.
// - Each signal keeps at most `signal_limit` values (inspection.signal_history_limit, default 1 M). At the limit its
//   oldest half is decimated by 2 (every other value of it is kept), so the run's start gets coarser and the recent
//   values stay at full rate.
//
// Plain values; not thread-safe. The GUI thread owns the history, the tests make their own.

#include "avis/network/protocol/common_types.h"
#include "avis/simulation/pause_on_marker.h"
#include "avis/simulation/time.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace avis::workbench::simulation
{
    // A marker of the timeline (12 §11.4): the protocol-independent marker (kind, host, name, message, step), where it
    // came from and the entity it concerns
    struct history_marker
    {
        avis::simulation::marker marker;
        std::string source; // "world", a host's id, or "workbench" for the Workbench's own (long_step)
        network::protocol::entity_id entity = network::protocol::no_entity; // none: it concerns no entity

        friend bool operator==(const history_marker&, const history_marker&) = default;
    };

    // One value a step set
    struct history_sample
    {
        std::string signal;
        double value = 0.0;
        std::string unit;
        // The property's entity and key, so the inspector's Plot button finds the signal; none for a timing
        network::protocol::entity_id entity = network::protocol::no_entity;
        std::string key;

        friend bool operator==(const history_sample&, const history_sample&) = default;
    };

    // What one committed step adds
    struct history_step
    {
        avis::simulation::step_index step = 0;
        std::vector<history_sample> samples;
        std::vector<history_marker> markers;

        friend bool operator==(const history_step&, const history_step&) = default;
    };

    // What a run starts with: its timestep, which puts steps on the time axis, and the plots its scenario opens
    // (visualization.plots: a list of signal names per plot)
    struct history_start
    {
        avis::simulation::simulation_duration delta_time = avis::simulation::default_delta_time;
        std::vector<std::vector<std::string>> plots;

        friend bool operator==(const history_start&, const history_start&) = default;
    };

    // The signal names of 12 §11.3: `source` is "world" or the host's id; `entity_name` is empty for the source's own
    // vehicle
    std::string signal_name(std::string_view source, std::string_view entity_name, std::string_view key);
    std::string timing_signal_name(std::string_view process, std::string_view phase);

    class run_history
    {
    public:
        static constexpr std::size_t default_signal_limit = 1'000'000;

        struct signal
        {
            std::string name;
            std::string unit; // the last one given
            std::vector<avis::simulation::step_index> steps; // ascending
            std::vector<double> values;
            std::size_t decimations = 0; // how often the oldest half was decimated
        };

        // At least 4 values per signal
        explicit run_history(std::size_t signal_limit = default_signal_limit);

        // A new run: everything goes
        void clear(avis::simulation::simulation_duration delta_time = avis::simulation::default_delta_time);

        // A committed step's values and markers. A value for a step a signal already has replaces it.
        void append(const history_step& step);

        // A marker outside a step (a host_fault with its failure); kept in step order
        void add_marker(history_marker marker);

        avis::simulation::simulation_duration delta_time() const noexcept
        {
            return delta_time_;
        }

        std::size_t signal_limit() const noexcept
        {
            return signal_limit_;
        }

        // The last committed step; none before the first
        std::optional<avis::simulation::step_index> last_step() const noexcept
        {
            return last_step_;
        }

        // In the order they first appeared
        const std::vector<signal>& signals() const noexcept
        {
            return signals_;
        }

        const signal* find(std::string_view name) const;

        // The signal of an entity's property; null when the run has no value of it
        const signal* find_property(network::protocol::entity_id entity, std::string_view key) const;

        // The signal's value at `step`: the last one at or before it (a decimated or unset step shows the one before);
        // none before its first
        std::optional<std::pair<avis::simulation::step_index, double>>
            value_at(const signal& signal, avis::simulation::step_index step) const;

        // In step order; markers of one step keep the order they came in
        const std::vector<history_marker>& markers() const noexcept
        {
            return markers_;
        }

        std::span<const history_marker> markers_at(avis::simulation::step_index step) const;

    private:
        void add(const history_sample& sample, avis::simulation::step_index step);
        void decimate(signal& signal) const;

        std::size_t signal_limit_;
        avis::simulation::simulation_duration delta_time_ = avis::simulation::default_delta_time;
        std::optional<avis::simulation::step_index> last_step_;
        std::vector<signal> signals_;
        std::unordered_map<std::string, std::size_t> by_name_;
        std::unordered_map<std::string, std::size_t> by_property_; // "<entity>/<key>"
        std::vector<history_marker> markers_;
    };
} // namespace avis::workbench::simulation

#endif
