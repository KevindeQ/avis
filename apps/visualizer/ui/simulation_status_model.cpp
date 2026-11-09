#include "ui/simulation_status_model.h"

#include <chrono>

namespace avis::visualizer::ui
{
    simulation_status_model::simulation_status_model(QObject* const parent) : QObject(parent) {}

    void simulation_status_model::set_status(const simulation::simulation_status& status)
    {
        if (status == status_)
        {
            return;
        }
        status_ = status;
        Q_EMIT status_changed();
    }

    QString simulation_status_model::time() const
    {
        const double seconds = std::chrono::duration<double>(status_.time).count();
        return QStringLiteral("t = %1 s").arg(seconds, 0, 'f', 3);
    }

    QString simulation_status_model::step() const
    {
        if (status_.step_count)
        {
            return QStringLiteral("step %1/%2").arg(status_.step).arg(*status_.step_count);
        }
        return QStringLiteral("step %1").arg(status_.step);
    }

    QString simulation_status_model::effective_speed() const
    {
        if (status_.state != simulation::clock_state::running)
        {
            return {};
        }
        return QStringLiteral("effective %1x").arg(status_.effective_speed, 0, 'f', 2);
    }

    QString simulation_status_model::state() const
    {
        switch (status_.state)
        {
        case simulation::clock_state::stopped:
            return QStringLiteral("stopped");
        case simulation::clock_state::loading:
            return QStringLiteral("loading");
        case simulation::clock_state::running:
            return QStringLiteral("running");
        case simulation::clock_state::paused:
            return QStringLiteral("paused");
        }
        return {};
    }

    QString simulation_status_model::driver() const
    {
        // The Driver's status light (connected, busy, unresponsive, …) comes with Part B
        return status_.local ? QStringLiteral("local scene") : QStringLiteral("Driver");
    }
} // namespace avis::visualizer::ui
