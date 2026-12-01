#include "ui/connection_model.h"

#include <algorithm>
#include <utility>

namespace avis::workbench::ui
{
    namespace
    {
        namespace protocol = network::protocol;

        QString text(const std::string& value)
        {
            return QString::fromStdString(value);
        }

        QString version_text(const std::uint16_t major, const std::uint16_t minor)
        {
            return QStringLiteral("%1.%2").arg(major).arg(minor);
        }

        // What Worlds and hosts have in common. `bound`: to this Workbench.
        template<typename Peer>
        QVariantMap
            peer_map(const Peer& peer, const std::string& version, const QStringList& catalogue, const bool bound)
        {
            const auto& description = peer.description;
            const bool bound_elsewhere = !bound && description.binding.state == protocol::binding_state::bound;
            QString status = QStringLiteral("available");
            if (peer.conflict)
            {
                status = QStringLiteral("duplicate id");
            }
            else if (!peer.compatible)
            {
                status = QStringLiteral("other protocol");
            }
            else if (bound)
            {
                status = QStringLiteral("connected");
            }
            else if (bound_elsewhere)
            {
                status = QStringLiteral("busy");
            }

            QStringList details{ QStringLiteral("Zenoh id %1").arg(text(peer.zenoh_id)) };
            if (peer.conflict)
            {
                details << QStringLiteral("Several processes have this id: restart all but one under another id");
            }
            if (bound_elsewhere)
            {
                details << QStringLiteral("Bound to session %1").arg(text(description.binding.session_id));
            }
            if (description.debug_mode.enabled)
            {
                details << QStringLiteral("Debug mode, lease %1 s").arg(description.debug_mode.lease_ms / 1000);
            }

            QVariantMap map;
            map.insert("id", text(peer.id()));
            map.insert("machine", text(description.host_name));
            map.insert("version", text(version));
            map.insert("catalogue", catalogue.join(QStringLiteral(", ")));
            map.insert("protocol", version_text(description.protocol_major, description.protocol_minor));
            map.insert("api", version_text(description.world_host_api_major, description.world_host_api_minor));
            map.insert("debug", description.debug_mode.enabled);
            map.insert("conflict", peer.conflict);
            map.insert("compatible", peer.compatible);
            map.insert("bound", bound);
            map.insert("selectable", bound || (!peer.conflict && peer.compatible && !bound_elsewhere));
            map.insert("status", status);
            map.insert("details", details.join(QLatin1Char('\n')));
            return map;
        }
    } // namespace

    connection_model::connection_model(actions actions, QObject* const parent) :
        QObject(parent),
        actions_{ std::move(actions) }
    {}

    void connection_model::set_state(simulation::connection_state state)
    {
        const bool last_changed = state.last_used != state_.last_used;
        state_ = std::move(state);
        Q_EMIT state_changed();
        if (last_changed)
        {
            Q_EMIT last_used_changed();
        }
    }

    QVariantList connection_model::worlds() const
    {
        QVariantList list;
        for (const simulation::discovered_world& peer : state_.peers.worlds)
        {
            QStringList catalogue;
            for (const protocol::world::world_entry& entry : peer.description.worlds)
            {
                catalogue << text(entry.name.empty() ? entry.world_id : entry.name);
            }
            const bool bound =
                state_.world && state_.world->zenoh_id == peer.zenoh_id && state_.world->endpoint->id() == peer.id();
            QVariantMap map = peer_map(peer, peer.description.world_version, catalogue, bound);
            if (!peer.description.gpu.supported())
            {
                map.insert(
                    "details",
                    map.value("details").toString() + QStringLiteral("\nThe GPU (%1) lacks features a run needs")
                                                          .arg(text(peer.description.gpu.adapter_name)));
            }
            list << map;
        }
        return list;
    }

    QVariantList connection_model::hosts() const
    {
        QVariantList list;
        for (const simulation::discovered_host& peer : state_.peers.hosts)
        {
            QStringList catalogue;
            for (const protocol::host::model_info& model : peer.description.models)
            {
                catalogue << text(model.name);
            }
            const auto bound = std::ranges::find_if(
                state_.hosts,
                [&](const simulation::bound_host& host)
                { return host.zenoh_id == peer.zenoh_id && host.endpoint->id() == peer.id(); });
            QVariantMap map = peer_map(peer, peer.description.host_version, catalogue, bound != state_.hosts.end());
            map.insert("slot", bound != state_.hosts.end() ? text(bound->slot) : QString{});
            map.insert(
                "details",
                map.value("details").toString() + QStringLiteral("\nBuild %1").arg(text(peer.description.build_id)));
            list << map;
        }
        return list;
    }

    QVariantList connection_model::scenario_hosts() const
    {
        QVariantList list;
        for (const std::string& slot : state_.scenario_hosts)
        {
            const auto bound = std::ranges::find(state_.hosts, slot, &simulation::bound_host::slot);
            QVariantMap map;
            map.insert("slot", text(slot));
            map.insert("host", bound != state_.hosts.end() ? text(bound->endpoint->id()) : QString{});
            list << map;
        }
        return list;
    }

    QString connection_model::world() const
    {
        return state_.world ? text(state_.world->endpoint->id()) : QString{};
    }

    QString connection_model::summary() const
    {
        if (!state_.world && state_.hosts.empty())
        {
            return QStringLiteral("not connected");
        }
        const QString world = state_.world ? QStringLiteral("World %1").arg(this->world()) : QStringLiteral("no World");
        if (state_.scenario_hosts.empty())
        {
            return world;
        }
        return QStringLiteral("%1, %2 of %3 hosts")
            .arg(world)
            .arg(state_.hosts.size())
            .arg(state_.scenario_hosts.size());
    }

    QStringList connection_model::messages() const
    {
        QStringList messages;
        for (const std::string& message : state_.messages)
        {
            messages << text(message);
        }
        for (const std::string& problem : state_.peers.problems)
        {
            messages << text(problem);
        }
        return messages;
    }

    void connection_model::refresh()
    {
        actions_.refresh();
    }

    void connection_model::connectTo(const QString& world, const QVariantMap& hosts)
    {
        std::map<std::string, std::string> by_slot;
        for (const auto& [slot, host] : hosts.asKeyValueRange())
        {
            by_slot.emplace(slot.toStdString(), host.toString().toStdString());
        }
        actions_.connect(world.toStdString(), std::move(by_slot));
    }
} // namespace avis::workbench::ui
