#ifndef AVIS_VISUALIZER_UI_SCENE_TREE_MODEL_H
#define AVIS_VISUALIZER_UI_SCENE_TREE_MODEL_H

// The scene tree panel's model (docs/design/12-visualizer.md §6, 08 §7):
// - scene_tree_model is the entity hierarchy, built from the tree changes the simulation thread posts. It has the
//   names, the categories, each entity's own visibility toggle and per-entity trail (presentation commands, 12 §4.1)
//   and the stale marker (08 §8.4). Hidden entities (helpers with `represents`: labels, trails, box edges) aren't in
//   it, nor is anything under them.
// - Large groups are populated lazily: a parent shows its first 500 children, and canFetchMore/fetchMore add the rest
//   500 at a time. A child that arrives while every earlier one is shown and there are fewer than 500 is shown at once.
// - scene_tree_filter_model is the panel's search: entities whose name contains the text (ignoring case), with their
//   ancestors. While it searches, the source model shows every child, so the search covers the whole scene.
//
// Children are in the order they appeared (were added, moved in or unhidden). GUI thread only.

#include "representation/scene_representation.h"
#include "simulation/simulation_command.h"
#include "ui/entity_key.h"

#include "avis/scene/scene.h"
#include "avis/scene/types.h"

#include <QAbstractItemModel>
#include <QSortFilterProxyModel>
#include <QString>

#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace avis::visualizer::ui
{
    class scene_tree_model final : public QAbstractItemModel
    {
        Q_OBJECT
        // Entities in the tree, shown or not (hidden ones included)
        Q_PROPERTY(int entityCount READ entity_count NOTIFY entity_count_changed)

    public:
        enum role
        {
            id_role = Qt::UserRole + 1, // QString: the decimal id (ui/entity_key.h)
            name_role, // the entity's name, or "#<id>" when it has none
            category_role, // int: scene::entity_category
            category_name_role, // "vehicle", "sensor", …
            entity_visible_role, // the entity's own toggle, not its category's
            stale_role, // 08 §8.4: only while staleness is on
            more_role // the last row shown of a parent that has more to fetch: the view asks for them
        };

        // The children a parent shows before fetchMore, and how many each fetchMore adds
        static constexpr int page_size = 500;

        // `post` sends a presentation command to the simulation thread. `category_trails` says whether a category has
        // trails (the View menu), for an entity without its own choice; null: none do.
        explicit scene_tree_model(
            std::function<void(simulation::simulation_command)> post,
            std::function<bool(scene::entity_category)> category_trails = {},
            QObject* parent = nullptr);
        ~scene_tree_model() override;

        // The simulation thread's tree changes (simulation_bridge::tree_changes_received), oldest first
        void apply_tree_changes(const std::vector<scene::tree_change>& changes);

        // The entities that became stale or fresh (simulation_bridge::stale_changes_received)
        void apply_stale_changes(const std::vector<representation::stale_change>& changes);

        // The entity's index, fetching the pages up to it on the way; invalid when it isn't in the tree or isn't shown
        // (hidden, or under a hidden entity)
        QModelIndex index_of(scene::object_id id);

        // Whether the entity is in the tree, hidden or not
        bool contains(scene::object_id id) const noexcept
        {
            return nodes_.contains(id);
        }

        int entity_count() const noexcept
        {
            return static_cast<int>(nodes_.size());
        }

        // While true, every parent shows all its children (the search, which must see them all)
        void set_fetch_all(bool all);

        // The entity's own visibility (set_entity_visibility); true until it's turned off. Kept by id, like the
        // simulation thread's, so it outlives the entity.
        bool entity_visible(scene::object_id id) const;
        void set_entity_visible(scene::object_id id, bool visible);

        // Whether the entity has a trail: its own choice (set_entity_trail), otherwise its category's
        bool trail_shown(scene::object_id id) const;
        void set_trail_shown(scene::object_id id, bool shown);

        // The same for QML, with the decimal ids of the entityId role
        Q_INVOKABLE bool entityVisible(const QString& id) const
        {
            return entity_visible(entity_from_key(id));
        }

        Q_INVOKABLE void setEntityVisible(const QString& id, const bool visible)
        {
            set_entity_visible(entity_from_key(id), visible);
        }

        Q_INVOKABLE bool trailShown(const QString& id) const
        {
            return trail_shown(entity_from_key(id));
        }

        Q_INVOKABLE void setTrailShown(const QString& id, const bool shown)
        {
            set_trail_shown(entity_from_key(id), shown);
        }

        // ---- QAbstractItemModel ----
        QModelIndex index(int row, int column, const QModelIndex& parent = {}) const override;
        QModelIndex parent(const QModelIndex& child) const override;
        int rowCount(const QModelIndex& parent = {}) const override;
        int columnCount(const QModelIndex& parent = {}) const override;
        bool hasChildren(const QModelIndex& parent = {}) const override;
        QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
        QHash<int, QByteArray> roleNames() const override;
        bool canFetchMore(const QModelIndex& parent) const override;
        void fetchMore(const QModelIndex& parent) override;

    Q_SIGNALS:
        void entity_count_changed();

    private:
        struct node
        {
            scene::object_id id = 0;
            node* parent = nullptr; // null for the root
            QString name;
            scene::entity_category category = scene::entity_category::group;
            bool hidden = false;
            bool stale = false;
            std::vector<node*> children; // every child, hidden or not
            std::vector<node*> rows; // the children shown, in order: the model's rows
            int fetched = 0; // the rows the model has, the first ones of `rows`
            int row = -1; // in parent->rows; -1 while hidden
        };

        node* find(scene::object_id id) const noexcept;

        // Whether the node is shown by the model: the root, or a fetched row of a shown parent
        bool exposed(const node* node) const noexcept;
        QModelIndex index_of(node* node) const;

        void add(const scene::tree_change& change);
        void remove(scene::object_id id);
        void move(const scene::tree_change& change);
        void rename(const scene::tree_change& change);

        // Links the node under `parent` (the root for null), as its last row when it isn't hidden
        void attach(node* node, struct node* parent);
        void detach(node* node);
        void show(node* node);
        void hide(node* node);

        // Fetches rows until the parent has `count` of them (at most all), signalling when it's exposed
        void fetch_to(node* parent, int count);
        // Fetches up to a page, or everything with fetch_all_
        void top_up(node* parent);

        // The parent's last fetched row, and whether it has more to fetch: the `more` role
        struct more_state
        {
            int last = -1;
            bool more = false;
        };
        static more_state more_of(const node& parent) noexcept;
        // Signals the `more` role of the rows it moved from and to, when it changed
        void more_changed(node* parent, more_state before);

        void emit_changed(node* node, const QList<int>& roles);

        std::function<void(simulation::simulation_command)> post_;
        std::function<bool(scene::entity_category)> category_trails_;
        std::unique_ptr<node> root_;
        std::unordered_map<scene::object_id, std::unique_ptr<node>> nodes_;
        std::unordered_map<scene::object_id, bool> entity_visible_;
        std::unordered_map<scene::object_id, bool> entity_trails_;
        bool fetch_all_ = false;
        bool changing_ = false; // between a begin and an end of rows inserted or removed
    };

    class scene_tree_filter_model final : public QSortFilterProxyModel
    {
        Q_OBJECT
        // The search: part of a name, ignoring case; empty shows everything
        Q_PROPERTY(QString text READ text WRITE set_text NOTIFY text_changed)

    public:
        explicit scene_tree_filter_model(QObject* parent = nullptr);

        // The source must be a scene_tree_model
        void set_tree(scene_tree_model* tree);

        QString text() const
        {
            return text_;
        }

        void set_text(const QString& text);

        // The entity's index in this model, fetching what's needed; invalid when it isn't shown or the search hides it
        // `id` as a decimal string (ui/entity_key.h)
        Q_INVOKABLE QModelIndex indexOf(const QString& id);

    Q_SIGNALS:
        void text_changed();

    protected:
        bool filterAcceptsRow(int source_row, const QModelIndex& source_parent) const override;

    private:
        scene_tree_model* tree_ = nullptr;
        QString text_;
    };
} // namespace avis::visualizer::ui

#endif
