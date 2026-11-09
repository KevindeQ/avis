#include "ui/selection_model.h"

#include <algorithm>
#include <utility>

namespace avis::visualizer::ui
{
    selection_model::selection_model(std::function<void(simulation::simulation_command)> post, QObject* const parent) :
        QObject(parent),
        post_{ std::move(post) }
    {}

    void selection_model::select(const quint64 id)
    {
        const auto found = nodes_.find(id);
        if (id == 0 || found == nodes_.end())
        {
            set_selected(0, true);
            return;
        }
        // A hidden helper selects its owner, as scene::selection_target does; the owner itself when it's gone
        const scene::object_id owner = found->second.owner;
        set_selected(owner != 0 && nodes_.contains(owner) ? owner : id, true);
    }

    void selection_model::clear()
    {
        set_selected(0, true);
    }

    void selection_model::apply_tree_changes(const std::vector<scene::tree_change>& changes)
    {
        bool lost = false;
        for (const scene::tree_change& change : changes)
        {
            switch (change.kind)
            {
            case scene::tree_change_kind::added:
                if (nodes_.contains(change.id))
                {
                    detach(change.id); // an id reused without its removal seen: start over
                }
                nodes_[change.id].owner = change.hidden ? change.owner : 0;
                attach(change.id, change.parent);
                break;
            case scene::tree_change_kind::removed:
                lost = remove_subtree(change.id) || lost;
                break;
            case scene::tree_change_kind::moved:
                if (nodes_.contains(change.id))
                {
                    detach(change.id);
                    attach(change.id, change.parent);
                }
                break;
            case scene::tree_change_kind::renamed:
                if (const auto found = nodes_.find(change.id); found != nodes_.end())
                {
                    found->second.owner = change.hidden ? change.owner : 0;
                }
                break;
            }
        }
        if (lost)
        {
            set_selected(0, false); // the simulation thread cleared it already (12 §6)
        }
    }

    void selection_model::set_selected(const scene::object_id id, const bool send)
    {
        if (id == selected_)
        {
            return;
        }
        selected_ = id;
        if (send && post_)
        {
            if (id == 0)
            {
                post_(simulation::clear_selection{});
            }
            else
            {
                post_(simulation::select_entity{ .id = id });
            }
        }
        Q_EMIT selection_changed();
    }

    void selection_model::attach(const scene::object_id id, const scene::object_id parent)
    {
        node& entry = nodes_[id];
        entry.parent = parent != 0 && nodes_.contains(parent) ? parent : 0;
        if (entry.parent != 0)
        {
            nodes_[entry.parent].children.push_back(id);
        }
    }

    void selection_model::detach(const scene::object_id id)
    {
        node& entry = nodes_[id];
        if (entry.parent != 0)
        {
            if (const auto parent = nodes_.find(entry.parent); parent != nodes_.end())
            {
                std::erase(parent->second.children, id);
            }
            entry.parent = 0;
        }
    }

    bool selection_model::remove_subtree(const scene::object_id root)
    {
        if (!nodes_.contains(root))
        {
            return root == selected_;
        }
        detach(root);
        bool held = false;
        std::vector<scene::object_id> pending{ root };
        while (!pending.empty())
        {
            const scene::object_id id = pending.back();
            pending.pop_back();
            held = held || id == selected_;
            if (const auto found = nodes_.find(id); found != nodes_.end())
            {
                pending.insert(pending.end(), found->second.children.begin(), found->second.children.end());
                nodes_.erase(found);
            }
        }
        return held;
    }
} // namespace avis::visualizer::ui
