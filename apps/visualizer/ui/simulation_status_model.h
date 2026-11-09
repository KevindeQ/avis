#ifndef AVIS_VISUALIZER_UI_SIMULATION_STATUS_MODEL_H
#define AVIS_VISUALIZER_UI_SIMULATION_STATUS_MODEL_H

// What the simulation bar shows (docs/design/12-visualizer.md §6), formatted from the simulation thread's status
// (simulation::simulation_status): the time, the step, the effective speed and the Driver's status. In Part A there's
// no Driver, and the status reads "local scene".
//
// GUI thread only.

#include "simulation/gui_sink.h"

#include <QObject>
#include <QString>

namespace avis::visualizer::ui
{
    class simulation_status_model final : public QObject
    {
        Q_OBJECT
        // "t = 12.340 s"
        Q_PROPERTY(QString time READ time NOTIFY status_changed)
        // "step 617/6000", or "step 617" when open-ended
        Q_PROPERTY(QString step READ step NOTIFY status_changed)
        // "effective 0.93x"; empty unless running
        Q_PROPERTY(QString effectiveSpeed READ effective_speed NOTIFY status_changed)
        // "stopped", "loading", "running", "paused"
        Q_PROPERTY(QString state READ state NOTIFY status_changed)
        // "local scene" without a Driver
        Q_PROPERTY(QString driver READ driver NOTIFY status_changed)
        Q_PROPERTY(bool local READ local NOTIFY status_changed)

    public:
        explicit simulation_status_model(QObject* parent = nullptr);

        void set_status(const simulation::simulation_status& status);

        const simulation::simulation_status& status() const noexcept
        {
            return status_;
        }

        QString time() const;
        QString step() const;
        QString effective_speed() const;
        QString state() const;
        QString driver() const;

        bool local() const noexcept
        {
            return status_.local;
        }

    Q_SIGNALS:
        void status_changed();

    private:
        simulation::simulation_status status_;
    };
} // namespace avis::visualizer::ui

#endif
