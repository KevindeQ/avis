#include "ui/inspector_model.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_set>
#include <utility>
#include <variant>

namespace avis::workbench::ui
{
    namespace
    {
        QString format_number(const double value)
        {
            const double magnitude = std::abs(value);
            if (!std::isfinite(value) || magnitude >= 1e6 || (magnitude != 0.0 && magnitude < 1e-3))
            {
                return QString::number(value, 'g', 6);
            }
            return QString::number(value, 'f', 3);
        }

        QString format_vector(const std::initializer_list<double> values)
        {
            QStringList parts;
            for (const double value : values)
            {
                parts.append(format_number(value));
            }
            return QStringLiteral("(%1)").arg(parts.join(QStringLiteral(", ")));
        }

        double seconds(const avis::simulation::simulation_duration duration)
        {
            return std::chrono::duration<double>(duration).count();
        }

        scene::field_value as_field(const scene::components::property_value& value)
        {
            return std::visit([](const auto& alternative) { return scene::field_value{ alternative }; }, value);
        }

        // Reflected too, as absolute times; the updates section shows it relative to the simulation time
        constexpr std::string_view stamp_component = scene::reflection<scene::components::update_stamp>::name;

        template<typename Item>
        void renumber(std::vector<std::unique_ptr<Item>>& children, const std::size_t from)
        {
            for (std::size_t row = from; row < children.size(); ++row)
            {
                children[row]->row = static_cast<int>(row);
            }
        }
    } // namespace

    QString format_update(
        const std::optional<scene::components::update_time>& when, const avis::simulation::simulation_duration now)
    {
        if (!when)
        {
            return QStringLiteral("never");
        }
        const double ago = std::max(0.0, seconds(now - when->time));
        return QStringLiteral("%1 s ago (step %2)").arg(QString::number(ago, 'f', 1)).arg(when->step);
    }

    QString format_field(const scene::field_value& value)
    {
        return std::visit(
            [](const auto& alternative) -> QString
            {
                using value_type = std::decay_t<decltype(alternative)>;
                if constexpr (std::is_same_v<value_type, bool>)
                {
                    return alternative ? QStringLiteral("true") : QStringLiteral("false");
                }
                else if constexpr (
                    std::is_same_v<value_type, std::int64_t> || std::is_same_v<value_type, std::uint64_t>)
                {
                    return QString::number(alternative);
                }
                else if constexpr (std::is_same_v<value_type, double>)
                {
                    return format_number(alternative);
                }
                else if constexpr (std::is_same_v<value_type, std::string>)
                {
                    return QString::fromStdString(alternative);
                }
                else if constexpr (std::is_same_v<value_type, Eigen::Vector3d>)
                {
                    return format_vector({ alternative.x(), alternative.y(), alternative.z() });
                }
                else if constexpr (std::is_same_v<value_type, Eigen::Quaterniond>)
                {
                    return QStringLiteral("w x y z ") +
                           format_vector({ alternative.w(), alternative.x(), alternative.y(), alternative.z() });
                }
                else if constexpr (std::is_same_v<value_type, scene::color>)
                {
                    return QStringLiteral("rgba ") +
                           format_vector({ alternative.red, alternative.green, alternative.blue, alternative.alpha });
                }
                else
                {
                    static_assert(std::is_same_v<value_type, avis::simulation::simulation_duration>);
                    return format_number(seconds(alternative));
                }
            },
            value);
    }

    inspector_model::inspector_model(QObject* const parent) :
        QAbstractItemModel(parent),
        root_{ std::make_unique<item>() }
    {}

    inspector_model::~inspector_model() = default;

    void inspector_model::set_entity(const std::optional<scene::reflected_entity>& entity)
    {
        if (!entity || entity->id != entity_id_)
        {
            // Another entity, or none: its rows start afresh
            if (!entity && entity_id_ == 0)
            {
                return;
            }
            beginResetModel();
            root_ = entity ? build(*entity) : std::make_unique<item>();
            entity_id_ = entity ? entity->id : 0;
            entity_name_ = entity ? QString::fromStdString(entity->name) : QString{};
            endResetModel();
            Q_EMIT entity_changed();
            return;
        }

        std::unique_ptr<item> next = build(*entity);
        merge(*root_, *next, {});
        if (const QString name = QString::fromStdString(entity->name); name != entity_name_)
        {
            entity_name_ = name;
            Q_EMIT entity_changed();
        }
    }

    void inspector_model::set_time(const avis::simulation::simulation_duration now)
    {
        if (now == now_)
        {
            return;
        }
        now_ = now;
        const auto refresh = [this](const auto& self, item& parent) -> void
        {
            for (const std::unique_ptr<item>& child : parent.children)
            {
                if (child->stamp_row)
                {
                    if (QString value = format_update(child->stamp, now_); value != child->value)
                    {
                        child->value = std::move(value);
                        const QModelIndex changed = index_of(*child);
                        Q_EMIT dataChanged(changed, changed, { value_role });
                    }
                }
                self(self, *child);
            }
        };
        refresh(refresh, *root_);
    }

    void inspector_model::set_stale(const bool stale)
    {
        if (stale != stale_)
        {
            stale_ = stale;
            Q_EMIT stale_changed();
        }
    }

    QModelIndex inspector_model::index(const int row, const int column, const QModelIndex& parent) const
    {
        const item* const owner = parent.isValid() ? static_cast<item*>(parent.internalPointer()) : root_.get();
        if (column != 0 || row < 0 || row >= static_cast<int>(owner->children.size()))
        {
            return {};
        }
        return createIndex(row, 0, owner->children[static_cast<std::size_t>(row)].get());
    }

    QModelIndex inspector_model::parent(const QModelIndex& child) const
    {
        if (!child.isValid())
        {
            return {};
        }
        const item* const entry = static_cast<item*>(child.internalPointer());
        return entry->parent == nullptr ? QModelIndex{} : index_of(*entry->parent);
    }

    int inspector_model::rowCount(const QModelIndex& parent) const
    {
        if (parent.column() > 0)
        {
            return 0;
        }
        const item* const owner = parent.isValid() ? static_cast<item*>(parent.internalPointer()) : root_.get();
        return static_cast<int>(owner->children.size());
    }

    int inspector_model::columnCount(const QModelIndex& parent) const
    {
        return parent.column() > 0 ? 0 : 1;
    }

    QVariant inspector_model::data(const QModelIndex& index, const int role) const
    {
        if (!checkIndex(index, CheckIndexOption::IndexIsValid))
        {
            return {};
        }
        const item* const entry = static_cast<item*>(index.internalPointer());
        switch (role)
        {
        case Qt::DisplayRole:
        case name_role:
            return entry->name;
        case value_role:
            return entry->value;
        case unit_role:
            return entry->unit;
        case group_role:
            return entry->group;
        case signal_role:
            return entry->signal;
        default:
            return {};
        }
    }

    QHash<int, QByteArray> inspector_model::roleNames() const
    {
        return {
            { Qt::DisplayRole, "display" }, { name_role, "name" },   { value_role, "value" },
            { unit_role, "unit" },          { group_role, "group" }, { signal_role, "signal" },
        };
    }

    std::unique_ptr<inspector_model::item> inspector_model::build(const scene::reflected_entity& entity) const
    {
        auto root = std::make_unique<item>();

        const auto add = [](item& parent, QString key, QString name) -> item&
        {
            auto child = std::make_unique<item>();
            child->key = std::move(key);
            child->name = std::move(name);
            child->parent = &parent;
            child->row = static_cast<int>(parent.children.size());
            parent.children.push_back(std::move(child));
            return *parent.children.back();
        };
        const auto add_group = [&](item& parent, const QString& key, const QString& name) -> item&
        {
            item& group = add(parent, key, name);
            group.group = true;
            return group;
        };
        const auto add_value = [&](item& parent, const QString& name, QString value, QString unit) -> item&
        {
            item& row = add(parent, QStringLiteral("v:") + name, name);
            row.value = std::move(value);
            row.unit = std::move(unit);
            return row;
        };

        // When the Driver created and last changed it (08 §8.4)
        item& updates = add_group(*root, QStringLiteral("s:updates"), QStringLiteral("updates"));
        const auto add_stamp = [&](const QString& name, const std::optional<scene::components::update_time>& when)
        {
            item& row = add_value(updates, name, format_update(when, now_), {});
            row.stamp = when;
            row.stamp_row = true;
        };
        add_stamp(QStringLiteral("created"), entity.stamp.created);
        add_stamp(QStringLiteral("pose"), entity.stamp.pose);
        add_stamp(QStringLiteral("properties"), entity.stamp.properties);
        add_stamp(QStringLiteral("geometry"), entity.stamp.geometry);
        add_stamp(QStringLiteral("latest"), entity.stamp.latest());

        // The reflected components, in the order of 08 §9.2
        for (const scene::reflected_component& component : entity.components)
        {
            if (component.name == stamp_component)
            {
                continue; // the updates above, relative to the time
            }
            const QString name =
                QString::fromUtf8(component.name.data(), static_cast<qsizetype>(component.name.size()));
            item& group = add_group(*root, QStringLiteral("c:") + name, name);
            for (const scene::reflected_field& field : component.fields)
            {
                QString unit = QString::fromUtf8(field.unit.data(), static_cast<qsizetype>(field.unit.size()));
                if (unit.isEmpty() && std::holds_alternative<avis::simulation::simulation_duration>(field.value))
                {
                    unit = QStringLiteral("s");
                }
                add_value(
                    group,
                    QString::fromUtf8(field.name.data(), static_cast<qsizetype>(field.name.size())),
                    format_field(field.value),
                    std::move(unit));
            }
        }

        // The Driver's properties, grouped by their dotted keys
        if (!entity.properties.empty())
        {
            item& properties = add_group(*root, QStringLiteral("s:properties"), QStringLiteral("properties"));
            for (const scene::components::property_entry& entry : entity.properties)
            {
                const QStringList parts = QString::fromStdString(entry.key).split(QLatin1Char('.'));
                item* parent = &properties;
                for (qsizetype part = 0; part + 1 < parts.size(); ++part)
                {
                    const QString key = QStringLiteral("g:") + parts[part];
                    const auto found = std::ranges::find_if(
                        parent->children, [&](const std::unique_ptr<item>& child) { return child->key == key; });
                    parent = found != parent->children.end() ? found->get() : &add_group(*parent, key, parts[part]);
                }
                const QString key = QStringLiteral("v:") + parts.back();
                const auto found = std::ranges::find_if(
                    parent->children, [&](const std::unique_ptr<item>& child) { return child->key == key; });
                item& row = found != parent->children.end() ? **found : add_value(*parent, parts.back(), {}, {});
                row.value = format_field(as_field(entry.value)); // a repeated key: the last one
                row.unit = QString::fromStdString(entry.unit);
                const bool numeric =
                    std::holds_alternative<std::int64_t>(entry.value) || std::holds_alternative<double>(entry.value);
                row.signal = numeric ? QString::fromStdString(entry.key) : QString{};
            }
        }

        // Where it is (08 §8.3)
        item& bounds = add_group(*root, QStringLiteral("s:bounds"), QStringLiteral("bounds"));
        if (entity.world_bounds && !entity.world_bounds->empty())
        {
            const auto vector = [](const Eigen::Vector3f& value)
            { return format_vector({ value.x(), value.y(), value.z() }); };
            const scene::aabb& box = *entity.world_bounds;
            add_value(bounds, QStringLiteral("minimum"), vector(box.minimum), QStringLiteral("m"));
            add_value(bounds, QStringLiteral("maximum"), vector(box.maximum), QStringLiteral("m"));
            add_value(bounds, QStringLiteral("size"), vector(box.maximum - box.minimum), QStringLiteral("m"));
        }
        else
        {
            add_value(bounds, QStringLiteral("world bounds"), QStringLiteral("none: nothing drawn"), {});
        }
        if (entity.world_position)
        {
            const Eigen::Vector3f& position = *entity.world_position;
            add_value(
                bounds,
                QStringLiteral("position"),
                format_vector({ position.x(), position.y(), position.z() }),
                QStringLiteral("m"));
        }
        return root;
    }

    void inspector_model::merge(item& current, item& next, const QModelIndex& index)
    {
        // Rows that went
        std::unordered_set<QString> next_keys;
        for (const std::unique_ptr<item>& child : next.children)
        {
            next_keys.insert(child->key);
        }
        for (int row = static_cast<int>(current.children.size()) - 1; row >= 0; --row)
        {
            if (!next_keys.contains(current.children[static_cast<std::size_t>(row)]->key))
            {
                remove(current, index, row);
            }
        }

        // The rows that stay must keep their order; otherwise they're all replaced
        std::size_t matched = 0;
        for (const std::unique_ptr<item>& child : next.children)
        {
            if (matched < current.children.size() && current.children[matched]->key == child->key)
            {
                ++matched;
            }
        }
        if (matched != current.children.size())
        {
            while (!current.children.empty())
            {
                remove(current, index, static_cast<int>(current.children.size()) - 1);
            }
        }

        // Rows that came, and the values of those that stay
        for (std::size_t row = 0; row < next.children.size(); ++row)
        {
            item& incoming = *next.children[row];
            if (row < current.children.size() && current.children[row]->key == incoming.key)
            {
                item& kept = *current.children[row];
                const QModelIndex kept_index = createIndex(static_cast<int>(row), 0, &kept);
                if (kept.name != incoming.name || kept.value != incoming.value || kept.unit != incoming.unit ||
                    kept.signal != incoming.signal)
                {
                    kept.name = incoming.name;
                    kept.value = incoming.value;
                    kept.unit = incoming.unit;
                    kept.signal = incoming.signal;
                    Q_EMIT dataChanged(
                        kept_index, kept_index, { Qt::DisplayRole, name_role, value_role, unit_role, signal_role });
                }
                kept.stamp = incoming.stamp;
                merge(kept, incoming, kept_index);
            }
            else
            {
                insert(current, index, static_cast<int>(row), std::move(next.children[row]));
            }
        }
    }

    void inspector_model::insert(item& parent, const QModelIndex& index, const int row, std::unique_ptr<item> child)
    {
        beginInsertRows(index, row, row);
        child->parent = &parent;
        parent.children.insert(parent.children.begin() + row, std::move(child));
        renumber(parent.children, static_cast<std::size_t>(row));
        endInsertRows();
    }

    void inspector_model::remove(item& parent, const QModelIndex& index, const int row)
    {
        beginRemoveRows(index, row, row);
        parent.children.erase(parent.children.begin() + row);
        renumber(parent.children, static_cast<std::size_t>(row));
        endRemoveRows();
    }

    QModelIndex inspector_model::index_of(const item& entry) const
    {
        if (&entry == root_.get() || entry.parent == nullptr)
        {
            return {};
        }
        return createIndex(entry.row, 0, &entry);
    }
} // namespace avis::workbench::ui
