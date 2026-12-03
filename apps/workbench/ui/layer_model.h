#ifndef AVIS_WORKBENCH_UI_LAYER_MODEL_H
#define AVIS_WORKBENCH_UI_LAYER_MODEL_H

// The debug layers of each host (docs/design/12-workbench.md §11.2) as toggles, for View → Debug Layers (and the host
// panel, 12.26): a row per host, its ideal objects (§11.1), then its known layers grouped by their `/`-separated
// prefix, a row per group and per layer, depth first in name order ("perception/clusters" under "perception").
//
// - A run starts with each host's scenario layers on (started()); layers become known from the stream and the hosts'
//   `layers` replies (known()), off unless the run turned them on.
// - setChecked() turns a layer, or every layer under a group or host, on or off. It's a presentation command
//   (12 §4.1): set_debug_layers carries the host's layers on, which the simulation thread sends to the host, and the
//   known ones off, whose entities it hides at once. The host's row turns all its layers on or off.
// - The objects row is the Workbench's own toggle for the World's ideal_objects boxes (set_objects_shown); it sends
//   nothing to the host and isn't one of its layers. A run starts with it off.
//
// GUI thread only.

#include "simulation/lockstep_status.h"
#include "simulation/simulation_command.h"

#include <QAbstractListModel>
#include <QString>

#include <cstddef>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace avis::workbench::ui
{
    class layer_model final : public QAbstractListModel
    {
        Q_OBJECT
        Q_PROPERTY(int count READ count NOTIFY count_changed)

    public:
        enum role
        {
            name_role = Qt::UserRole + 1, // the host's id, the group's or the layer's last name
            path_role, // the full name ("planner/candidates"), empty for a host
            host_role,
            kind_role, // "host", "objects", "group" (a prefix of layers), "layer" (a layer, maybe also a prefix)
            depth_role, // 0 for a host, then one per name
            checked_role, // "allOn": every layer under it is on
            partial_role, // "someOn": some, not all
        };

        // `post` sends a command to the simulation thread
        explicit layer_model(std::function<void(simulation::simulation_command)> post, QObject* parent = nullptr);

        // A run started with these hosts and their layers on: everything before goes
        void started(const std::vector<simulation::host_layers>& enabled);

        // A host's layers became known; a host not seen yet is added after the others
        void known(const simulation::host_layers& layers);

        // Turns the row's layers on or off; a row that isn't there does nothing
        Q_INVOKABLE void setChecked(int row, bool on);

        // A host's layers on and off, in name order (empty for a host not known)
        std::vector<std::string> enabled(const std::string& host) const;
        std::vector<std::string> disabled(const std::string& host) const;

        int count() const noexcept
        {
            return static_cast<int>(rows_.size());
        }

        int rowCount(const QModelIndex& parent = {}) const override;
        QVariant data(const QModelIndex& index, int role) const override;
        QHash<int, QByteArray> roleNames() const override;

    Q_SIGNALS:
        void count_changed();

    private:
        struct host
        {
            std::string id;
            std::set<std::string> known; // enabled ones are known too
            std::set<std::string> enabled;
            bool objects = false; // the ideal objects shown
        };

        struct row
        {
            std::size_t host = 0;
            std::string path; // empty: the host's row
            int depth = 0;
            bool layer = false; // the path is a layer itself
            bool objects = false; // the host's ideal objects
        };

        host& host_named(const std::string& id);
        void rebuild();
        // The known layers under the row (the row's own included): how many, and how many are on
        std::pair<std::size_t, std::size_t> counts(const row& row) const;
        bool under(const row& row, const std::string& layer) const;

        std::function<void(simulation::simulation_command)> post_;
        std::vector<host> hosts_;
        std::vector<row> rows_;
    };
} // namespace avis::workbench::ui

#endif
