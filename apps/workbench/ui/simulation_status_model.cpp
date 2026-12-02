#include "ui/simulation_status_model.h"

#include <QVariantMap>

#include <chrono>

namespace avis::workbench::ui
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
        if (status_.local)
        {
            return QStringLiteral("local scene");
        }
        return status_.processes.size() <= 1 ? QStringLiteral("World") :
                                               QStringLiteral("World + %1 hosts").arg(status_.processes.size() - 1);
    }

    bool simulation_status_model::can_start() const noexcept
    {
        return status_.state == simulation::clock_state::stopped;
    }

    bool simulation_status_model::can_pause() const noexcept
    {
        return status_.state == simulation::clock_state::running;
    }

    bool simulation_status_model::can_resume() const noexcept
    {
        return status_.state == simulation::clock_state::paused && !status_.failure;
    }

    bool simulation_status_model::can_step() const noexcept
    {
        return status_.state == simulation::clock_state::paused && !status_.failure;
    }

    bool simulation_status_model::can_stop() const noexcept
    {
        return status_.state != simulation::clock_state::stopped;
    }

    QString simulation_status_model::light_color(const simulation::process_status status)
    {
        switch (status)
        {
        case simulation::process_status::connected:
            return QStringLiteral("#3fb950");
        case simulation::process_status::loading:
        case simulation::process_status::busy:
        case simulation::process_status::waiting:
            return QStringLiteral("#d29922");
        case simulation::process_status::unresponsive:
        case simulation::process_status::faulted:
            return QStringLiteral("#f85149");
        case simulation::process_status::disconnected:
        case simulation::process_status::suspended:
        case simulation::process_status::stale:
            return QStringLiteral("#8b949e");
        }
        return QStringLiteral("#8b949e");
    }

    QVariantList simulation_status_model::processes() const
    {
        QVariantList list;
        for (const simulation::process_state& process : status_.processes)
        {
            const std::string_view status = simulation::to_string(process.status);
            QString tooltip = QStringLiteral("%1: %2").arg(
                QString::fromStdString(process.id),
                QString::fromUtf8(status.data(), static_cast<qsizetype>(status.size())));
            if (!process.detail.empty())
            {
                tooltip += QStringLiteral(" (%1)").arg(QString::fromStdString(process.detail));
            }
            if (process.debug_mode)
            {
                tooltip += QStringLiteral(", debug mode");
            }
            list.append(
                QVariantMap{
                    { QStringLiteral("id"), QString::fromStdString(process.id) },
                    { QStringLiteral("status"),
                      QString::fromUtf8(status.data(), static_cast<qsizetype>(status.size())) },
                    { QStringLiteral("color"), light_color(process.status) },
                    { QStringLiteral("tooltip"), tooltip },
                });
        }
        return list;
    }

    QString simulation_status_model::long_step() const
    {
        return QString::fromStdString(status_.long_step);
    }

    QString simulation_status_model::paused_by() const
    {
        return status_.paused_by.empty() ?
                   QString{} :
                   QStringLiteral("Paused on %1").arg(QString::fromStdString(status_.paused_by));
    }
} // namespace avis::workbench::ui
