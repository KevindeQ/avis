#ifndef AVIS_VISUALIZER_UI_SELECTION_MODEL_H
#define AVIS_VISUALIZER_UI_SELECTION_MODEL_H

// The one selected entity (docs/design/12-visualizer.md §6): the scene tree, the inspector and viewport picking all
// select through it and follow it. A change sends the simulation thread a select or clear presentation command (12
// §4.1), which moves the `selected` instance flag.
//
// The model keeps the scene tree's hierarchy from the tree changes the simulation thread posts, so it can:
// - select what the simulation thread would: a hidden helper (a label, a trail, box edges) selects the entity it
//   represents (scene::selection_target), and an id the tree doesn't have clears the selection;
// - clear when the selected entity, or an ancestor, is removed. The simulation thread clears its own selection then,
//   so nothing is sent.
//
// The simulation thread's selected-entity updates aren't read back: the GUI's choice wins, so a late update from
// before a newer selection can't undo it.
//
// GUI thread only.

#include "simulation/simulation_command.h"
#include "ui/entity_key.h"

#include "avis/scene/scene.h"
#include "avis/scene/types.h"

#include <QObject>

#include <functional>
#include <unordered_map>
#include <vector>

namespace avis::visualizer::ui
{
    class selection_model final : public QObject
    {
        Q_OBJECT
        // The selected entity's id as a decimal string (ui/entity_key.h), "0" for none
        Q_PROPERTY(QString selectedId READ selected_key NOTIFY selection_changed)
        Q_PROPERTY(bool hasSelection READ has_selection NOTIFY selection_changed)

    public:
        // `post` sends a command to the simulation thread
        explicit selection_model(std::function<void(simulation::simulation_command)> post, QObject* parent = nullptr);

        scene::object_id selected_id() const noexcept
        {
            return selected_;
        }

        QString selected_key() const
        {
            return entity_key(selected_);
        }

        bool has_selection() const noexcept
        {
            return selected_ != 0;
        }

        // Selects the entity, or its owner for a hidden helper; 0, or an id the tree doesn't have, clears. Sends
        // nothing when the selection stays the same.
        void select(quint64 id);
        Q_INVOKABLE void clear();

        // select() for QML, with the id as a decimal string
        Q_INVOKABLE void selectId(const QString& id)
        {
            select(entity_from_key(id));
        }

        // The simulation thread's tree changes (simulation_bridge::tree_changes_received), oldest first
        void apply_tree_changes(const std::vector<scene::tree_change>& changes);

        // Whether the tree has the entity, hidden or not
        bool contains(scene::object_id id) const noexcept
        {
            return nodes_.contains(id);
        }

    Q_SIGNALS:
        void selection_changed();

    private:
        struct node
        {
            scene::object_id parent = 0; // 0 = root
            scene::object_id owner = 0; // a hidden helper's owner
            std::vector<scene::object_id> children;
        };

        // The selection as the simulation thread will have it; sends the command when it changes
        void set_selected(scene::object_id id, bool send);

        void attach(scene::object_id id, scene::object_id parent);
        void detach(scene::object_id id);

        // Drops the subtree from the hierarchy; true when it held the selection
        bool remove_subtree(scene::object_id root);

        std::function<void(simulation::simulation_command)> post_;
        scene::object_id selected_ = 0;
        std::unordered_map<scene::object_id, node> nodes_;
    };
} // namespace avis::visualizer::ui

#endif
