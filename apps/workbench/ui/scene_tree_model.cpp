#include "ui/scene_tree_model.h"

#include <algorithm>
#include <utility>

namespace avis::workbench::ui
{
    namespace
    {
        QString category_name(const scene::entity_category category)
        {
            switch (category)
            {
            case scene::entity_category::group:
                return QStringLiteral("group");
            case scene::entity_category::vehicle:
                return QStringLiteral("vehicle");
            case scene::entity_category::actor:
                return QStringLiteral("actor");
            case scene::entity_category::sensor:
                return QStringLiteral("sensor");
            case scene::entity_category::object:
                return QStringLiteral("object");
            case scene::entity_category::geometry:
                return QStringLiteral("geometry");
            case scene::entity_category::route:
                return QStringLiteral("route");
            case scene::entity_category::world_tile:
                return QStringLiteral("world tile");
            case scene::entity_category::helper:
                return QStringLiteral("helper");
            }
            return {};
        }

        template<typename Node>
        void renumber(std::vector<Node*>& rows, const std::size_t from)
        {
            for (std::size_t row = from; row < rows.size(); ++row)
            {
                rows[row]->row = static_cast<int>(row);
            }
        }
    } // namespace

    scene_tree_model::scene_tree_model(
        std::function<void(simulation::simulation_command)> post,
        std::function<bool(scene::entity_category)> category_trails,
        QObject* const parent) :
        QAbstractItemModel(parent),
        post_{ std::move(post) },
        category_trails_{ std::move(category_trails) },
        root_{ std::make_unique<node>() }
    {}

    scene_tree_model::~scene_tree_model() = default;

    void scene_tree_model::apply_tree_changes(const std::vector<scene::tree_change>& changes)
    {
        const std::size_t count = nodes_.size();
        for (const scene::tree_change& change : changes)
        {
            switch (change.kind)
            {
            case scene::tree_change_kind::added:
                add(change);
                break;
            case scene::tree_change_kind::removed:
                remove(change.id);
                break;
            case scene::tree_change_kind::moved:
                move(change);
                break;
            case scene::tree_change_kind::renamed:
                rename(change);
                break;
            }
        }
        if (nodes_.size() != count)
        {
            Q_EMIT entity_count_changed();
        }
    }

    void scene_tree_model::apply_stale_changes(const std::vector<representation::stale_change>& changes)
    {
        for (const representation::stale_change& change : changes)
        {
            node* const found = find(change.id);
            if (found != nullptr && found->stale != change.stale)
            {
                found->stale = change.stale;
                emit_changed(found, { stale_role });
            }
        }
    }

    QModelIndex scene_tree_model::index_of(const scene::object_id id)
    {
        node* const target = find(id);
        if (target == nullptr)
        {
            return {};
        }

        // Shown: not hidden, nor any ancestor
        std::vector<node*> path;
        for (node* step = target; step != root_.get(); step = step->parent)
        {
            if (step->row < 0)
            {
                return {};
            }
            path.push_back(step);
        }

        // From the top down, each parent fetches far enough to have the next node
        for (auto step = path.rbegin(); step != path.rend(); ++step)
        {
            node* const parent = (*step)->parent;
            const more_state before = more_of(*parent);
            fetch_to(parent, (*step)->row + 1);
            more_changed(parent, before);
        }
        return index_of(target);
    }

    void scene_tree_model::set_fetch_all(const bool all)
    {
        if (all == fetch_all_)
        {
            return;
        }
        fetch_all_ = all;
        if (all)
        {
            top_up(root_.get());
            for (const auto& [id, entry] : nodes_)
            {
                top_up(entry.get());
            }
        }
    }

    bool scene_tree_model::entity_visible(const scene::object_id id) const
    {
        const auto found = entity_visible_.find(id);
        return found == entity_visible_.end() || found->second;
    }

    void scene_tree_model::set_entity_visible(const scene::object_id id, const bool visible)
    {
        if (entity_visible(id) == visible)
        {
            return;
        }
        entity_visible_[id] = visible;
        if (post_)
        {
            post_(simulation::set_entity_visibility{ .id = id, .visible = visible });
        }
        if (node* const found = find(id))
        {
            emit_changed(found, { entity_visible_role });
        }
    }

    bool scene_tree_model::trail_shown(const scene::object_id id) const
    {
        if (const auto found = entity_trails_.find(id); found != entity_trails_.end())
        {
            return found->second;
        }
        const node* const entity = find(id);
        return entity != nullptr && category_trails_ && category_trails_(entity->category);
    }

    void scene_tree_model::set_trail_shown(const scene::object_id id, const bool shown)
    {
        if (trail_shown(id) == shown && entity_trails_.contains(id))
        {
            return;
        }
        entity_trails_[id] = shown;
        if (post_)
        {
            post_(simulation::set_entity_trail{ .id = id, .enabled = shown });
        }
    }

    QModelIndex scene_tree_model::index(const int row, const int column, const QModelIndex& parent) const
    {
        const node* const owner = parent.isValid() ? static_cast<node*>(parent.internalPointer()) : root_.get();
        if (column != 0 || row < 0 || row >= owner->fetched)
        {
            return {};
        }
        return createIndex(row, 0, owner->rows[static_cast<std::size_t>(row)]);
    }

    QModelIndex scene_tree_model::parent(const QModelIndex& child) const
    {
        if (!child.isValid())
        {
            return {};
        }
        const node* const entity = static_cast<node*>(child.internalPointer());
        node* const owner = entity->parent;
        if (owner == nullptr || owner == root_.get())
        {
            return {};
        }
        return createIndex(owner->row, 0, owner);
    }

    int scene_tree_model::rowCount(const QModelIndex& parent) const
    {
        if (parent.column() > 0)
        {
            return 0;
        }
        const node* const owner = parent.isValid() ? static_cast<node*>(parent.internalPointer()) : root_.get();
        return owner->fetched;
    }

    int scene_tree_model::columnCount(const QModelIndex& parent) const
    {
        return parent.column() > 0 ? 0 : 1;
    }

    bool scene_tree_model::hasChildren(const QModelIndex& parent) const
    {
        if (parent.column() > 0)
        {
            return false;
        }
        const node* const owner = parent.isValid() ? static_cast<node*>(parent.internalPointer()) : root_.get();
        return !owner->rows.empty();
    }

    QVariant scene_tree_model::data(const QModelIndex& index, const int role) const
    {
        if (!checkIndex(index, CheckIndexOption::IndexIsValid))
        {
            return {};
        }
        const node* const entity = static_cast<node*>(index.internalPointer());
        switch (role)
        {
        case Qt::DisplayRole:
        case name_role:
            return entity->name.isEmpty() ? QStringLiteral("#%1").arg(entity->id) : entity->name;
        case id_role:
            return entity_key(entity->id);
        case category_role:
            return static_cast<int>(entity->category);
        case category_name_role:
            return category_name(entity->category);
        case entity_visible_role:
            return entity_visible(entity->id);
        case stale_role:
            return entity->stale;
        case more_role:
            {
                const node* const owner = entity->parent;
                return entity->row == owner->fetched - 1 && owner->fetched < static_cast<int>(owner->rows.size());
            }
        default:
            return {};
        }
    }

    QHash<int, QByteArray> scene_tree_model::roleNames() const
    {
        return {
            { Qt::DisplayRole, "display" },
            { id_role, "entityId" },
            { name_role, "name" },
            { category_role, "category" },
            { category_name_role, "categoryName" },
            { entity_visible_role, "entityVisible" },
            { stale_role, "stale" },
            { more_role, "more" },
        };
    }

    bool scene_tree_model::canFetchMore(const QModelIndex& parent) const
    {
        // Inside a change, `rows` already has what the signal announces: a fetch then would announce it twice
        if (parent.column() > 0 || changing_)
        {
            return false;
        }
        const node* const owner = parent.isValid() ? static_cast<node*>(parent.internalPointer()) : root_.get();
        return owner->fetched < static_cast<int>(owner->rows.size());
    }

    void scene_tree_model::fetchMore(const QModelIndex& parent)
    {
        if (parent.column() > 0 || changing_)
        {
            return;
        }
        node* const owner = parent.isValid() ? static_cast<node*>(parent.internalPointer()) : root_.get();
        const more_state before = more_of(*owner);
        fetch_to(owner, owner->fetched + page_size);
        more_changed(owner, before);
    }

    scene_tree_model::node* scene_tree_model::find(const scene::object_id id) const noexcept
    {
        const auto found = nodes_.find(id);
        return found == nodes_.end() ? nullptr : found->second.get();
    }

    bool scene_tree_model::exposed(const node* entity) const noexcept
    {
        for (; entity != root_.get(); entity = entity->parent)
        {
            if (entity->row < 0 || entity->row >= entity->parent->fetched)
            {
                return false;
            }
        }
        return true;
    }

    QModelIndex scene_tree_model::index_of(node* const entity) const
    {
        if (entity == root_.get())
        {
            return {};
        }
        return createIndex(entity->row, 0, entity);
    }

    void scene_tree_model::add(const scene::tree_change& change)
    {
        if (contains(change.id))
        {
            remove(change.id); // an id reused without its removal: the newest wins
        }
        auto created = std::make_unique<node>();
        created->id = change.id;
        created->name = QString::fromStdString(change.name);
        created->category = change.category;
        created->hidden = change.hidden;
        node* const entity = created.get();
        nodes_.emplace(change.id, std::move(created));
        attach(entity, find(change.parent));
    }

    void scene_tree_model::remove(const scene::object_id id)
    {
        node* const entity = find(id);
        if (entity == nullptr)
        {
            return;
        }
        detach(entity);

        // The subtree goes with it: the model dropped its rows with the root's
        std::vector<scene::object_id> doomed{ id };
        for (std::size_t next = 0; next < doomed.size(); ++next)
        {
            for (const node* const child : find(doomed[next])->children)
            {
                doomed.push_back(child->id);
            }
        }
        for (const scene::object_id gone : doomed)
        {
            nodes_.erase(gone);
        }
    }

    void scene_tree_model::move(const scene::tree_change& change)
    {
        node* const entity = find(change.id);
        if (entity == nullptr)
        {
            add(change);
            return;
        }

        node* parent = find(change.parent);
        if (parent == nullptr)
        {
            parent = root_.get();
        }
        // Not under itself
        for (const node* step = parent; step != nullptr; step = step->parent)
        {
            if (step == entity)
            {
                return;
            }
        }
        if (parent != entity->parent)
        {
            detach(entity);
            attach(entity, parent);
        }
        rename(change);
    }

    void scene_tree_model::rename(const scene::tree_change& change)
    {
        node* const entity = find(change.id);
        if (entity == nullptr)
        {
            return;
        }
        const QString name = QString::fromStdString(change.name);
        if (name != entity->name || change.category != entity->category)
        {
            entity->name = name;
            entity->category = change.category;
            emit_changed(entity, { Qt::DisplayRole, name_role, category_role, category_name_role });
        }
        if (change.hidden != entity->hidden)
        {
            if (change.hidden)
            {
                hide(entity);
            }
            else
            {
                show(entity);
            }
        }
    }

    void scene_tree_model::attach(node* const entity, node* parent)
    {
        if (parent == nullptr)
        {
            parent = root_.get();
        }
        entity->parent = parent;
        parent->children.push_back(entity);
        entity->row = -1;
        if (!entity->hidden)
        {
            show(entity);
        }
    }

    void scene_tree_model::detach(node* const entity)
    {
        node* const parent = entity->parent;
        if (entity->row >= 0)
        {
            hide(entity);
            entity->hidden = false; // hide() marks it; detaching doesn't change it
        }
        std::erase(parent->children, entity);
        entity->parent = nullptr;
    }

    void scene_tree_model::show(node* const entity)
    {
        node* const parent = entity->parent;
        entity->hidden = false;
        const more_state before = more_of(*parent);
        parent->rows.push_back(entity);
        entity->row = static_cast<int>(parent->rows.size()) - 1;
        top_up(parent);
        more_changed(parent, before);
    }

    void scene_tree_model::hide(node* const entity)
    {
        node* const parent = entity->parent;
        entity->hidden = true;
        if (entity->row < 0)
        {
            return; // already hidden
        }

        const int row = entity->row;
        const more_state before = more_of(*parent);
        const auto erase_row = [&]
        {
            parent->rows.erase(parent->rows.begin() + row);
            renumber(parent->rows, static_cast<std::size_t>(row));
            entity->row = -1;
        };
        if (row < parent->fetched)
        {
            const bool signal = exposed(parent);
            changing_ = true;
            if (signal)
            {
                beginRemoveRows(index_of(parent), row, row);
            }
            erase_row();
            --parent->fetched;
            if (signal)
            {
                endRemoveRows();
            }
            changing_ = false;
        }
        else
        {
            erase_row();
        }
        top_up(parent);
        more_changed(parent, before);
    }

    void scene_tree_model::fetch_to(node* const parent, int count)
    {
        count = std::min(count, static_cast<int>(parent->rows.size()));
        if (count <= parent->fetched)
        {
            return;
        }
        if (exposed(parent))
        {
            changing_ = true;
            beginInsertRows(index_of(parent), parent->fetched, count - 1);
            parent->fetched = count;
            endInsertRows();
            changing_ = false;
        }
        else
        {
            parent->fetched = count;
        }
    }

    void scene_tree_model::top_up(node* const parent)
    {
        const int size = static_cast<int>(parent->rows.size());
        fetch_to(parent, fetch_all_ ? size : std::max(parent->fetched, std::min(page_size, size)));
    }

    scene_tree_model::more_state scene_tree_model::more_of(const node& parent) noexcept
    {
        return { .last = parent.fetched - 1, .more = parent.fetched < static_cast<int>(parent.rows.size()) };
    }

    void scene_tree_model::more_changed(node* const parent, const more_state before)
    {
        // Only the old last row and the new one have the role, and only while there's more
        const more_state after = more_of(*parent);
        if ((!before.more && !after.more) || (before.last == after.last && before.more == after.more))
        {
            return;
        }
        const int last = after.last;
        if (last < 0 || !exposed(parent))
        {
            return;
        }
        const int first = std::clamp(before.last, 0, last);
        const QModelIndex parent_index = index_of(parent);
        Q_EMIT dataChanged(index(first, 0, parent_index), index(last, 0, parent_index), { more_role });
    }

    void scene_tree_model::emit_changed(node* const entity, const QList<int>& roles)
    {
        if (exposed(entity) && entity != root_.get())
        {
            const QModelIndex changed = index_of(entity);
            Q_EMIT dataChanged(changed, changed, roles);
        }
    }

    // ---- scene_tree_filter_model ----

    scene_tree_filter_model::scene_tree_filter_model(QObject* const parent) : QSortFilterProxyModel(parent)
    {
        setRecursiveFilteringEnabled(true);
    }

    void scene_tree_filter_model::set_tree(scene_tree_model* const tree)
    {
        tree_ = tree;
        setSourceModel(tree);
    }

    void scene_tree_filter_model::set_text(const QString& text)
    {
        if (text == text_)
        {
            return;
        }
        beginFilterChange();
        text_ = text;
        if (tree_ != nullptr)
        {
            tree_->set_fetch_all(!text_.isEmpty());
        }
        endFilterChange(Direction::Rows);
        Q_EMIT text_changed();
    }

    QModelIndex scene_tree_filter_model::indexOf(const QString& id)
    {
        return tree_ == nullptr ? QModelIndex{} : mapFromSource(tree_->index_of(entity_from_key(id)));
    }

    bool scene_tree_filter_model::filterAcceptsRow(const int source_row, const QModelIndex& source_parent) const
    {
        if (text_.isEmpty())
        {
            return true;
        }
        const QModelIndex row = sourceModel()->index(source_row, 0, source_parent);
        return row.data(scene_tree_model::name_role).toString().contains(text_, Qt::CaseInsensitive);
    }
} // namespace avis::workbench::ui
