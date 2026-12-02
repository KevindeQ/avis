#ifndef AVIS_WORKBENCH_UI_SIMULATION_STATUS_MODEL_H
#define AVIS_WORKBENCH_UI_SIMULATION_STATUS_MODEL_H

// What the simulation bar shows (docs/design/12-workbench.md §6), formatted from the simulation thread's status
// (simulation::simulation_status): the time, the step, the effective speed, which controls the clock's state allows,
// and a status light per process (the World, then each host) with a tooltip. Without a run, the status reads "local
// scene".
//
// GUI thread only.

#include "simulation/gui_sink.h"

#include <QObject>
#include <QString>
#include <QVariantList>

namespace avis::workbench::ui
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
        // The controls the clock's state allows (03 §3)
        Q_PROPERTY(bool canStart READ can_start NOTIFY status_changed)
        Q_PROPERTY(bool canPause READ can_pause NOTIFY status_changed)
        Q_PROPERTY(bool canResume READ can_resume NOTIFY status_changed)
        Q_PROPERTY(bool canStep READ can_step NOTIFY status_changed)
        Q_PROPERTY(bool canStop READ can_stop NOTIFY status_changed)
        // One map per process, the World first: `id`, `status` ("connected", "busy", …), `color` (the light),
        // `tooltip`
        Q_PROPERTY(QVariantList processes READ processes NOTIFY status_changed)
        // "Waiting for host-a: advance, 12 s" during a long step; empty otherwise
        Q_PROPERTY(QString longStep READ long_step NOTIFY status_changed)
        // "Paused on contact_start at step 42"; empty unless a marker paused the run
        Q_PROPERTY(QString pausedBy READ paused_by NOTIFY status_changed)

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

        bool can_start() const noexcept;
        bool can_pause() const noexcept;
        bool can_resume() const noexcept;
        bool can_step() const noexcept;
        bool can_stop() const noexcept;
        QVariantList processes() const;
        QString long_step() const;
        QString paused_by() const;

        // A light's colour by status: green when well, amber while busy or waiting, red when it failed, grey when gone
        static QString light_color(simulation::process_status status);

    Q_SIGNALS:
        void status_changed();

    private:
        simulation::simulation_status status_;
    };
} // namespace avis::workbench::ui

#endif
