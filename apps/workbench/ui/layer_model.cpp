#include "ui/layer_model.h"

#include <algorithm>
#include <iterator>
#include <ranges>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace avis::workbench::ui
{
    namespace
    {
        QString text_of(const std::string_view text)
        {
            return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
        }

        std::vector<std::string_view> names_of(const std::string_view layer)
        {
            std::vector<std::string_view> names;
            for (const auto name : std::views::split(layer, '/'))
            {
                names.emplace_back(name.begin(), name.end());
            }
            return names;
        }
    } // namespace

    layer_model::layer_model(std::function<void(simulation::simulation_command)> post, QObject* const parent) :
        QAbstractListModel(parent),
        post_{ std::move(post) }
    {}

    void layer_model::started(const std::vector<simulation::host_layers>& enabled)
    {
        hosts_.clear();
        for (const simulation::host_layers& layers : enabled)
        {
            host& added = host_named(layers.host);
            for (const std::string& layer : layers.layers)
            {
                if (!layer.empty())
                {
                    added.known.insert(layer);
                    added.enabled.insert(layer);
                }
            }
        }
        rebuild();
    }

    void layer_model::known(const simulation::host_layers& layers)
    {
        host& found = host_named(layers.host);
        const std::size_t before = found.known.size();
        for (const std::string& layer : layers.layers)
        {
            if (!layer.empty())
            {
                found.known.insert(layer);
            }
        }
        if (found.known.size() != before || rows_.empty())
        {
            rebuild();
        }
    }

    void layer_model::setChecked(const int row_index, const bool on)
    {
        if (row_index < 0 || static_cast<std::size_t>(row_index) >= rows_.size())
        {
            return;
        }
        const row& target = rows_[static_cast<std::size_t>(row_index)];
        host& changed = hosts_[target.host];
        if (target.objects)
        {
            changed.objects = on;
            Q_EMIT dataChanged(index(row_index), index(row_index), { checked_role });
            if (post_)
            {
                post_(simulation::set_objects_shown{ .host = changed.id, .shown = on });
            }
            return;
        }
        for (const std::string& layer : changed.known)
        {
            if (under(target, layer))
            {
                if (on)
                {
                    changed.enabled.insert(layer);
                }
                else
                {
                    changed.enabled.erase(layer);
                }
            }
        }
        if (!rows_.empty())
        {
            Q_EMIT dataChanged(index(0), index(count() - 1), { checked_role, partial_role });
        }
        if (post_)
        {
            post_(
                simulation::set_debug_layers{
                    .host = changed.id, .enabled = enabled(changed.id), .hidden = disabled(changed.id) });
        }
    }

    std::vector<std::string> layer_model::enabled(const std::string& id) const
    {
        const auto found = std::ranges::find(hosts_, id, &host::id);
        return found == hosts_.end() ? std::vector<std::string>{} :
                                       std::vector<std::string>{ found->enabled.begin(), found->enabled.end() };
    }

    std::vector<std::string> layer_model::disabled(const std::string& id) const
    {
        std::vector<std::string> off;
        if (const auto found = std::ranges::find(hosts_, id, &host::id); found != hosts_.end())
        {
            std::ranges::set_difference(found->known, found->enabled, std::back_inserter(off));
        }
        return off;
    }

    int layer_model::rowCount(const QModelIndex& parent) const
    {
        return parent.isValid() ? 0 : count();
    }

    QVariant layer_model::data(const QModelIndex& index, const int role) const
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= count())
        {
            return {};
        }
        const row& at = rows_[static_cast<std::size_t>(index.row())];
        const host& owner = hosts_[at.host];
        switch (role)
        {
        case name_role:
            return at.objects      ? QStringLiteral("ideal objects") :
                   at.path.empty() ? text_of(owner.id) :
                                     text_of(names_of(at.path).back());
        case path_role:
            return text_of(at.path);
        case host_role:
            return text_of(owner.id);
        case kind_role:
            return at.objects      ? QStringLiteral("objects") :
                   at.path.empty() ? QStringLiteral("host") :
                   at.layer        ? QStringLiteral("layer") :
                                     QStringLiteral("group");
        case depth_role:
            return at.depth;
        case checked_role:
            {
                const auto [total, on] = counts(at);
                return total > 0 && on == total;
            }
        case partial_role:
            {
                const auto [total, on] = counts(at);
                return on > 0 && on < total;
            }
        default:
            return {};
        }
    }

    QHash<int, QByteArray> layer_model::roleNames() const
    {
        return { { name_role, "name" },   { path_role, "path" },     { host_role, "host" },     { kind_role, "kind" },
                 { depth_role, "depth" }, { checked_role, "allOn" }, { partial_role, "someOn" } };
    }

    layer_model::host& layer_model::host_named(const std::string& id)
    {
        if (const auto found = std::ranges::find(hosts_, id, &host::id); found != hosts_.end())
        {
            return *found;
        }
        return hosts_.emplace_back(host{ .id = id });
    }

    void layer_model::rebuild()
    {
        beginResetModel();
        const int before = count();
        rows_.clear();
        for (std::size_t h = 0; h < hosts_.size(); ++h)
        {
            const host& current = hosts_[h];
            rows_.push_back({ .host = h });
            rows_.push_back({ .host = h, .depth = 1, .objects = true });

            // Name by name, so a group's layers follow it ("a", "a/b", "a-c")
            std::vector<std::vector<std::string_view>> layers;
            layers.reserve(current.known.size());
            for (const std::string& layer : current.known)
            {
                layers.push_back(names_of(layer));
            }
            std::ranges::sort(layers);

            std::unordered_set<std::string> shown;
            for (const std::vector<std::string_view>& names : layers)
            {
                std::string path;
                for (std::size_t depth = 0; depth < names.size(); ++depth)
                {
                    if (depth > 0)
                    {
                        path += '/';
                    }
                    path += names[depth];
                    if (shown.insert(path).second)
                    {
                        rows_.push_back(
                            { .host = h,
                              .path = path,
                              .depth = static_cast<int>(depth) + 1,
                              .layer = current.known.contains(path) });
                    }
                }
            }
        }
        endResetModel();
        if (count() != before)
        {
            Q_EMIT count_changed();
        }
    }

    std::pair<std::size_t, std::size_t> layer_model::counts(const row& at) const
    {
        const host& owner = hosts_[at.host];
        if (at.objects)
        {
            return { 1, owner.objects ? 1 : 0 };
        }
        std::size_t total = 0;
        std::size_t on = 0;
        for (const std::string& layer : owner.known)
        {
            if (under(at, layer))
            {
                ++total;
                on += owner.enabled.contains(layer) ? 1 : 0;
            }
        }
        return { total, on };
    }

    bool layer_model::under(const row& at, const std::string& layer) const
    {
        return (at.path.empty() && !at.objects) || layer == at.path ||
               (layer.size() > at.path.size() && layer.starts_with(at.path) && layer[at.path.size()] == '/');
    }
} // namespace avis::workbench::ui
