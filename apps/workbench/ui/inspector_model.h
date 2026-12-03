#ifndef AVIS_WORKBENCH_UI_INSPECTOR_MODEL_H
#define AVIS_WORKBENCH_UI_INSPECTOR_MODEL_H

// The inspector panel's model (docs/design/12-workbench.md §6, 08 §7, §8.4, §9.7): a read-only tree of the
// selected entity the simulation thread posts (scene::reflected_entity, up to 20 Hz):
//   updates      created, pose, properties, geometry, latest: "1.2 s ago (step 1234)", relative to the simulation time
//   <component>  each reflected component, its fields with their units
//   properties   the Driver's properties, grouped by their dotted keys ("perception.speed" under "perception")
//   bounds       the world bounds (minimum, maximum, size) and the world position
//
// An update for the same entity changes the rows in place: values with dataChanged, and rows that came or went with
// row insertions and removals, so the view keeps its expansion state. Another entity, or none, resets the model.
// GUI thread only.

#include "ui/entity_key.h"

#include "avis/scene/components/viewing.h"
#include "avis/scene/reflection.h"
#include "avis/scene/types.h"
#include "avis/simulation/time.h"

#include <QAbstractItemModel>
#include <QString>

#include <memory>
#include <optional>
#include <vector>

namespace avis::workbench::ui
{
    // "1.2 s ago (step 1234)" for a change at `when`, seen at `now`; "never" without one
    QString format_update(
        const std::optional<scene::components::update_time>& when, avis::simulation::simulation_duration now);

    // A reflected field's value as the inspector shows it (without the unit)
    QString format_field(const scene::field_value& value);

    class inspector_model final : public QAbstractItemModel
    {
        Q_OBJECT
        Q_PROPERTY(bool hasEntity READ has_entity NOTIFY entity_changed)
        // The decimal id (ui/entity_key.h)
        Q_PROPERTY(QString entityId READ entity_key NOTIFY entity_changed)
        Q_PROPERTY(QString entityName READ entity_name NOTIFY entity_changed)
        // 08 §8.4, while staleness is on
        Q_PROPERTY(bool stale READ stale NOTIFY stale_changed)

    public:
        enum role
        {
            name_role = Qt::UserRole + 1,
            value_role, // empty for a group
            unit_role,
            group_role, // true for a section or a property group, which has rows under it
            signal_role // a numeric property's full key ("control.steering"), which can be plotted; empty otherwise
        };

        explicit inspector_model(QObject* parent = nullptr);
        ~inspector_model() override;

        // The posted entity; nullopt once the selection is cleared
        void set_entity(const std::optional<scene::reflected_entity>& entity);

        // The current simulation time, which the update stamps are relative to
        void set_time(avis::simulation::simulation_duration now);

        void set_stale(bool stale);

        bool has_entity() const noexcept
        {
            return entity_id_ != 0;
        }

        quint64 entity_id() const noexcept
        {
            return entity_id_;
        }

        QString entity_key() const
        {
            return ui::entity_key(entity_id_);
        }

        QString entity_name() const
        {
            return entity_name_;
        }

        bool stale() const noexcept
        {
            return stale_;
        }

        // ---- QAbstractItemModel ----
        QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override;
        QModelIndex parent(const QModelIndex& child) const override;
        int rowCount(const QModelIndex& parent = {}) const override;
        int columnCount(const QModelIndex& parent = {}) const override;
        QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
        QHash<int, QByteArray> roleNames() const override;

    Q_SIGNALS:
        void entity_changed();
        void stale_changed();

    private:
        struct item
        {
            QString key; // unique among its siblings: what keeps a row's identity across updates
            QString name;
            QString value;
            QString unit;
            QString signal; // a numeric property's key
            bool group = false;
            std::optional<scene::components::update_time> stamp; // an update row: its value follows the time
            bool stamp_row = false;
            item* parent = nullptr;
            int row = 0;
            std::vector<std::unique_ptr<item>> children;
        };

        // The rows for an entity, without signals
        std::unique_ptr<item> build(const scene::reflected_entity& entity) const;

        // Makes `current`'s rows those of `next`, with fine-grained signals
        void merge(item& current, item& next, const QModelIndex& index);

        void insert(item& parent, const QModelIndex& index, int row, std::unique_ptr<item> child);
        void remove(item& parent, const QModelIndex& index, int row);

        QModelIndex index_of(const item& entry) const;

        std::unique_ptr<item> root_;
        quint64 entity_id_ = 0;
        QString entity_name_;
        bool stale_ = false;
        avis::simulation::simulation_duration now_{ 0 };
    };
} // namespace avis::workbench::ui

#endif
