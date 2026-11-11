#ifndef AVIS_VISUALIZER_UI_VIEW_OPTIONS_H
#define AVIS_VISUALIZER_UI_VIEW_OPTIONS_H

// The View menu's toggles (docs/design/12-visualizer.md §6): helpers, visibility, labels and trails per entity
// category, and stale entities. Each change is a presentation command for the simulation thread (12 §4.1); the menu
// reads the values back from here, starting from what the simulation thread starts with
// (representation::presentation_state::from_settings).
//
// Categories are scene::entity_category as an int. GUI thread only.

#include "representation/presentation_state.h"
#include "simulation/simulation_command.h"

#include <QObject>

#include <functional>

namespace avis::visualizer::ui
{
    class view_options final : public QObject
    {
        Q_OBJECT
        Q_PROPERTY(bool grid READ grid WRITE set_grid NOTIFY changed)
        Q_PROPERTY(bool axes READ axes WRITE set_axes NOTIFY changed)
        Q_PROPERTY(bool staleness READ staleness WRITE set_staleness NOTIFY changed)

    public:
        // `initial` is the simulation thread's state at startup; `post` sends a command to it
        view_options(
            const representation::presentation_state& initial,
            std::function<void(simulation::simulation_command)> post,
            QObject* parent = nullptr);

        bool grid() const noexcept
        {
            return state_.grid;
        }

        void set_grid(bool visible);

        bool axes() const noexcept
        {
            return state_.axes_gizmo;
        }

        void set_axes(bool visible);

        bool staleness() const noexcept
        {
            return state_.stale;
        }

        void set_staleness(bool enabled);

        Q_INVOKABLE bool categoryVisible(int category) const;
        Q_INVOKABLE void setCategoryVisible(int category, bool visible);
        Q_INVOKABLE bool labels(int category) const;
        Q_INVOKABLE void setLabels(int category, bool enabled);
        Q_INVOKABLE bool trails(int category) const;
        Q_INVOKABLE void setTrails(int category, bool enabled);

        // What visualizer.yaml's ui.view keeps (12 §8)
        representation::view_toggles toggles() const noexcept
        {
            return state_.toggles();
        }

        // Simulation → Reset: destroys every Driver entity (12 §4.1)
        Q_INVOKABLE void resetScene();

    Q_SIGNALS:
        void changed();

    private:
        // Whether the int names a category
        static bool valid(int category) noexcept;

        void send(simulation::simulation_command command);

        representation::presentation_state state_;
        std::function<void(simulation::simulation_command)> post_;
    };
} // namespace avis::visualizer::ui

#endif
