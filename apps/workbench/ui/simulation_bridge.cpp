#include "ui/simulation_bridge.h"

#include <QMetaObject>

#include <utility>

namespace avis::workbench::ui
{
    simulation_bridge::simulation_bridge(QObject* const parent) : QObject(parent) {}

    void simulation_bridge::tree_changed(std::vector<scene::tree_change> changes)
    {
        QMetaObject::invokeMethod(
            this,
            [this, changes = std::move(changes)] { Q_EMIT tree_changes_received(changes); },
            Qt::QueuedConnection);
    }

    void simulation_bridge::selected_entity_changed(std::optional<scene::reflected_entity> entity)
    {
        QMetaObject::invokeMethod(
            this,
            [this, entity = std::move(entity)]() mutable
            {
                selected_ = std::move(entity);
                Q_EMIT selected_entity_updated();
            },
            Qt::QueuedConnection);
    }

    void simulation_bridge::statistics_changed(
        const scene::scene_statistics& statistics, const representation::representation_statistics& representation)
    {
        QMetaObject::invokeMethod(
            this,
            [this, statistics, representation]
            {
                statistics_ = statistics;
                representation_statistics_ = representation;
                Q_EMIT statistics_updated();
            },
            Qt::QueuedConnection);
    }

    void simulation_bridge::follow_target_changed(const simulation::follow_target& target)
    {
        QMetaObject::invokeMethod(
            this,
            [this, target]
            {
                follow_ = target;
                Q_EMIT follow_target_updated();
            },
            Qt::QueuedConnection);
    }

    void simulation_bridge::stale_changed(std::vector<representation::stale_change> changes)
    {
        QMetaObject::invokeMethod(
            this,
            [this, changes = std::move(changes)]
            {
                for (const representation::stale_change& change : changes)
                {
                    if (change.stale)
                    {
                        stale_.insert(change.id);
                    }
                    else
                    {
                        stale_.erase(change.id);
                    }
                }
                Q_EMIT stale_changes_received(changes);
                Q_EMIT stale_updated();
            },
            Qt::QueuedConnection);
    }

    void simulation_bridge::status_changed(const simulation::simulation_status& status)
    {
        QMetaObject::invokeMethod(
            this,
            [this, status]
            {
                status_ = status;
                Q_EMIT status_updated();
            },
            Qt::QueuedConnection);
    }

    void simulation_bridge::history_started(const simulation::history_start& start)
    {
        QMetaObject::invokeMethod(this, [this, start] { Q_EMIT history_start_received(start); }, Qt::QueuedConnection);
    }

    void simulation_bridge::history_appended(simulation::history_step step)
    {
        QMetaObject::invokeMethod(
            this, [this, step = std::move(step)] { Q_EMIT history_step_received(step); }, Qt::QueuedConnection);
    }

    void simulation_bridge::history_marker_added(simulation::history_marker marker)
    {
        QMetaObject::invokeMethod(
            this, [this, marker = std::move(marker)] { Q_EMIT history_marker_received(marker); }, Qt::QueuedConnection);
    }

    void simulation_bridge::logs_received(std::vector<simulation::remote_log> logs)
    {
        QMetaObject::invokeMethod(
            this, [this, logs = std::move(logs)] { Q_EMIT remote_logs_received(logs); }, Qt::QueuedConnection);
    }

    void simulation_bridge::layers_started(std::vector<simulation::host_layers> enabled)
    {
        QMetaObject::invokeMethod(
            this,
            [this, enabled = std::move(enabled)] { Q_EMIT layers_start_received(enabled); },
            Qt::QueuedConnection);
    }

    void simulation_bridge::layers_known(simulation::host_layers known)
    {
        QMetaObject::invokeMethod(
            this, [this, known = std::move(known)] { Q_EMIT layers_known_received(known); }, Qt::QueuedConnection);
    }

    void simulation_bridge::load_problems_received(std::vector<simulation::load_problem> problems)
    {
        QMetaObject::invokeMethod(
            this,
            [this, problems = std::move(problems)] { Q_EMIT load_problems_updated(problems); },
            Qt::QueuedConnection);
    }

    void simulation_bridge::run_details_received(simulation::run_details details)
    {
        QMetaObject::invokeMethod(
            this, [this, details = std::move(details)] { Q_EMIT run_details_updated(details); }, Qt::QueuedConnection);
    }

    void simulation_bridge::telemetry_received(std::vector<simulation::remote_telemetry> telemetry)
    {
        QMetaObject::invokeMethod(
            this,
            [this, telemetry = std::move(telemetry)] { Q_EMIT telemetry_updated(telemetry); },
            Qt::QueuedConnection);
    }
} // namespace avis::workbench::ui
