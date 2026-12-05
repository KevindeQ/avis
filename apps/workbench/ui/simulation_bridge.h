#ifndef AVIS_WORKBENCH_UI_SIMULATION_BRIDGE_H
#define AVIS_WORKBENCH_UI_SIMULATION_BRIDGE_H

// The Qt side of simulation::gui_sink (docs/design/12-workbench.md §4): the simulation thread calls it, and each call
// is forwarded to the GUI thread with a queued call, where the bridge keeps the latest values and emits a signal. The
// UI models (tasks 12.13, 12.14) and the camera (12.12) read from it.
//
// Lives on the GUI thread; the gui_sink calls are the only ones made from the simulation thread. A call queued after
// the bridge is gone is dropped.

#include "simulation/gui_sink.h"

#include "avis/scene/reflection.h"
#include "avis/scene/scene.h"
#include "avis/scene/statistics.h"

#include <QObject>

#include <optional>
#include <unordered_set>
#include <vector>

namespace avis::workbench::ui
{
    class simulation_bridge final : public QObject, public simulation::gui_sink
    {
        Q_OBJECT

    public:
        explicit simulation_bridge(QObject* parent = nullptr);

        // ---- gui_sink: the simulation thread ----
        void tree_changed(std::vector<scene::tree_change> changes) override;
        void selected_entity_changed(std::optional<scene::reflected_entity> entity) override;
        void statistics_changed(
            const scene::scene_statistics& statistics,
            const representation::representation_statistics& representation) override;
        void follow_target_changed(const simulation::follow_target& target) override;
        void stale_changed(std::vector<representation::stale_change> changes) override;
        void status_changed(const simulation::simulation_status& status) override;
        void history_started(const simulation::history_start& start) override;
        void history_appended(simulation::history_step step) override;
        void history_marker_added(simulation::history_marker marker) override;
        void logs_received(std::vector<simulation::remote_log> logs) override;
        void layers_started(std::vector<simulation::host_layers> enabled) override;
        void layers_known(simulation::host_layers known) override;
        void load_problems_received(std::vector<simulation::load_problem> problems) override;
        void run_details_received(simulation::run_details details) override;
        void telemetry_received(std::vector<simulation::remote_telemetry> telemetry) override;

        // ---- GUI thread ----

        const std::optional<scene::reflected_entity>& selected_entity() const noexcept
        {
            return selected_;
        }

        const scene::scene_statistics& statistics() const noexcept
        {
            return statistics_;
        }

        // The geometry budget's reduction level, posted with the statistics
        const representation::representation_statistics& representation_statistics() const noexcept
        {
            return representation_statistics_;
        }

        const simulation::follow_target& follow_target() const noexcept
        {
            return follow_;
        }

        // Whether the entity is stale (08 §8.4): the scene tree's marker (12.14) and the selected entity's flag
        bool stale(const scene::object_id id) const noexcept
        {
            return stale_.contains(id);
        }

        // The clock, for the simulation bar
        const simulation::simulation_status& status() const noexcept
        {
            return status_;
        }

    Q_SIGNALS:
        // One batch of the simulation thread's, oldest first; every receiver sees every batch (the selection model,
        // the scene tree)
        void tree_changes_received(const std::vector<avis::scene::tree_change>& changes);
        void selected_entity_updated();
        void statistics_updated();
        void follow_target_updated();
        // The entities that became stale or fresh, as posted (the scene tree's marker); stale() has them already
        void stale_changes_received(const std::vector<avis::workbench::representation::stale_change>& changes);
        void stale_updated();
        void status_updated();
        // The run history and the World's and hosts' logs, as posted (12.22)
        void history_start_received(const avis::workbench::simulation::history_start& start);
        void history_step_received(const avis::workbench::simulation::history_step& step);
        void history_marker_received(const avis::workbench::simulation::history_marker& marker);
        void remote_logs_received(const std::vector<avis::workbench::simulation::remote_log>& logs);
        // The debug layers (12.23)
        void layers_start_received(const std::vector<avis::workbench::simulation::host_layers>& enabled);
        void layers_known_received(const avis::workbench::simulation::host_layers& known);
        // A load's diagnostics (12.25)
        void load_problems_updated(const std::vector<avis::workbench::simulation::load_problem>& problems);
        // What a successful load's replies say, and the latest telemetry (12.26)
        void run_details_updated(const avis::workbench::simulation::run_details& details);
        void telemetry_updated(const std::vector<avis::workbench::simulation::remote_telemetry>& telemetry);

    private:
        std::optional<scene::reflected_entity> selected_;
        scene::scene_statistics statistics_;
        representation::representation_statistics representation_statistics_;
        simulation::follow_target follow_;
        std::unordered_set<scene::object_id> stale_;
        simulation::simulation_status status_;
    };
} // namespace avis::workbench::ui

#endif
