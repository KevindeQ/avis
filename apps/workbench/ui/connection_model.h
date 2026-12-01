#ifndef AVIS_WORKBENCH_UI_CONNECTION_MODEL_H
#define AVIS_WORKBENCH_UI_CONNECTION_MODEL_H

// The Connect dialog's data (docs/design/12-workbench.md §6.2): the Worlds and hosts found, the open scenario's hosts
// with the host bound to each, and what the last command couldn't do, from simulation::connection_state.
//
// GUI thread only.

#include "simulation/connection_thread.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>

#include <functional>
#include <map>
#include <string>

namespace avis::workbench::ui
{
    class connection_model final : public QObject
    {
        Q_OBJECT
        // A command runs: scouting, connecting, disconnecting
        Q_PROPERTY(bool busy READ busy NOTIFY state_changed)
        // A search has finished, so an empty list means that nothing was found
        Q_PROPERTY(bool searched READ searched NOTIFY state_changed)
        // Worlds and hosts, a map each: `id`, `machine`, `version`, `catalogue` (worlds or models), `protocol`, `api`,
        // `debug`, `conflict`, `compatible`, `bound` (to this Workbench), `selectable`, `status` (a word or two),
        // `details` (lines, for the tooltip)
        Q_PROPERTY(QVariantList worlds READ worlds NOTIFY state_changed)
        Q_PROPERTY(QVariantList hosts READ hosts NOTIFY state_changed)
        // The open scenario's hosts: `slot`, and `host`, the id of the host bound there or empty
        Q_PROPERTY(QVariantList scenarioHosts READ scenario_hosts NOTIFY state_changed)
        // The bound World's id, or empty
        Q_PROPERTY(QString world READ world NOTIFY state_changed)
        // "World world-0, 1 of 1 hosts", or "not connected"
        Q_PROPERTY(QString summary READ summary NOTIFY state_changed)
        Q_PROPERTY(QStringList messages READ messages NOTIFY state_changed)

    public:
        struct actions
        {
            std::function<void()> refresh;
            std::function<void(std::string world_id, std::map<std::string, std::string> hosts_by_slot)> connect;
        };

        explicit connection_model(actions actions, QObject* parent = nullptr);

        void set_state(simulation::connection_state state);

        const simulation::connection_state& state() const noexcept
        {
            return state_;
        }

        bool busy() const noexcept
        {
            return state_.busy;
        }

        bool searched() const noexcept
        {
            return state_.searched;
        }

        QVariantList worlds() const;
        QVariantList hosts() const;
        QVariantList scenario_hosts() const;
        QString world() const;
        QString summary() const;
        QStringList messages() const;

        // Scouts again
        Q_INVOKABLE void refresh();

        // Binds the World, and the host per slot (`hosts`: slot → host id); an empty id disconnects
        Q_INVOKABLE void connectTo(const QString& world, const QVariantMap& hosts);

    Q_SIGNALS:
        void state_changed();

        // What was bound last changed: for workbench.yaml
        void last_used_changed();

    private:
        actions actions_;
        simulation::connection_state state_;
    };
} // namespace avis::workbench::ui

#endif
