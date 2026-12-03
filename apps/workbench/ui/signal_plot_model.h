#ifndef AVIS_WORKBENCH_UI_SIGNAL_PLOT_MODEL_H
#define AVIS_WORKBENCH_UI_SIGNAL_PLOT_MODEL_H

// The Plots tab (docs/design/12-workbench.md §11.3): plots of chosen signals of the run history over simulation time,
// several signals per plot with their units, the current step as a cursor.
//
// - The plots are lists of signal names. A run opens its scenario's (visualization.plots); the inspector's Plot button
//   adds one for a property (plotProperty); the tab adds, removes and edits them. Names the run hasn't seen yet are
//   kept and drawn once they have values.
// - series() gives what a plot draws at a width in pixels: per signal, at most two points per pixel (the minimum and
//   maximum of the values under it), so a 1 M-value signal costs the width, not its length.
// - inspect() is a click: the values at that step and its markers, without moving the run (no rewinding).
//
// It reads the run_history it's given; the owner reports changes with appended() and started(). GUI thread only.

#include "simulation/run_history.h"

#include <QColor>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include <cstddef>
#include <string>
#include <vector>

namespace avis::workbench::ui
{
    class signal_plot_model final : public QObject
    {
        Q_OBJECT
        // Every signal of the run so far, sorted, for choosing
        Q_PROPERTY(QStringList signalNames READ signal_names NOTIFY signals_changed)
        Q_PROPERTY(int plotCount READ plot_count NOTIFY plots_changed)
        // Changes with every appended step: what draws the plots repaints
        Q_PROPERTY(int revision READ revision NOTIFY data_changed)
        // The run's last committed step and the step on screen, in seconds of simulation time (0 before the first)
        Q_PROPERTY(double duration READ duration NOTIFY data_changed)
        Q_PROPERTY(double currentTime READ current_time NOTIFY current_changed)

    public:
        // `history` outlives the model
        explicit signal_plot_model(const simulation::run_history& history, QObject* parent = nullptr);

        // A run started: the plots become its scenario's, when it has any; the ones open stay otherwise
        void started(const std::vector<std::vector<std::string>>& plots);

        // Steps were added to the history
        void appended();

        void set_current_step(qint64 step);

        Q_INVOKABLE QStringList plotSignals(int plot) const;
        Q_INVOKABLE void addPlot(const QStringList& names = {});
        Q_INVOKABLE void removePlot(int plot);
        Q_INVOKABLE void addSignal(int plot, const QString& name);
        Q_INVOKABLE void removeSignal(int plot, const QString& name);

        // A new plot of an entity's property (the inspector's Plot button). False, and nothing changes, when the run
        // has no value of it yet.
        Q_INVOKABLE bool plotProperty(const QString& entity, const QString& key);

        // What a plot draws at `width` pixels: { minimum, maximum (the values' range, padded when flat), duration,
        // curves: [{ name, unit, color, points: [x0, y0, x1, y1, …] (seconds, value) }] }
        Q_INVOKABLE QVariantMap series(int plot, int width) const;

        // The plot's values at `seconds` (rounded to a step) and that step's markers, a line each
        Q_INVOKABLE QString inspect(int plot, double seconds) const;

        // A curve's colour by its place in the plot
        static QColor color_of(std::size_t index);

        QStringList signal_names() const;

        int plot_count() const noexcept
        {
            return static_cast<int>(plots_.size());
        }

        int revision() const noexcept
        {
            return revision_;
        }

        double duration() const;

        double current_time() const;

    Q_SIGNALS:
        void signals_changed();
        void plots_changed();
        void data_changed();
        void current_changed();
        // A plot was opened from elsewhere (the inspector): the Plots tab comes forward
        void plot_requested(int plot);

    private:
        double seconds_of(avis::simulation::step_index step) const;

        const simulation::run_history& history_;
        std::vector<std::vector<std::string>> plots_;
        std::size_t signal_count_ = 0; // what signalNames last had
        int revision_ = 0;
        qint64 current_step_ = -1;
    };
} // namespace avis::workbench::ui

#endif
