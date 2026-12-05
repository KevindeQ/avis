#include "representation/presentation_state.h"

#include <cstddef>
#include <string>

namespace avis::workbench::representation
{
    lidar_view make_lidar_view(const avis::simulation::lidar_visualization& visualization) noexcept
    {
        lidar_view view{ .point_size = static_cast<float>(visualization.point_size) };
        switch (visualization.color_mode)
        {
        case avis::simulation::lidar_color_mode::intensity:
            view.color_mode = lidar_color_mode::intensity;
            break;
        case avis::simulation::lidar_color_mode::height:
            view.color_mode = lidar_color_mode::height;
            break;
        case avis::simulation::lidar_color_mode::ring:
            view.color_mode = lidar_color_mode::ring;
            break;
        case avis::simulation::lidar_color_mode::label:
            view.color_mode = lidar_color_mode::label;
            break;
        case avis::simulation::lidar_color_mode::uniform:
            view.color_mode = lidar_color_mode::uniform;
            break;
        }
        return view;
    }

    presentation_state presentation_state::from_settings(
        const representation_settings& settings, const scene::environment_settings& environment)
    {
        presentation_state state;
        state.representation = settings;
        state.environment = environment;
        state.stale = settings.stale.enabled;
        state.world_tiles.lod_bias = settings.world_tiles.lod_bias;
        for (std::size_t category = 0; category < scene::entity_category_count; ++category)
        {
            state.labels[category] = settings.labels.enabled && !settings.labels.templates[category].empty();
            state.trails[category] = settings.trails[category].duration_seconds > 0.0f;
        }
        return state;
    }

    bool presentation_state::visible(const scene::object_id id, const scene::entity_category category) const noexcept
    {
        if (!category_visible[static_cast<std::size_t>(category)])
        {
            return false;
        }
        const auto found = entity_visible.find(id);
        return found == entity_visible.end() || found->second;
    }

    bool presentation_state::layer_visible(const std::string_view host, const std::string_view layer) const
    {
        if (layer.empty() || hidden_layers.empty())
        {
            return true;
        }
        const auto found = hidden_layers.find(std::string{ host });
        return found == hidden_layers.end() || !found->second.contains(std::string{ layer });
    }

    view_toggles presentation_state::toggles() const noexcept
    {
        return { .grid = grid,
                 .axes_gizmo = axes_gizmo,
                 .category_visible = category_visible,
                 .labels = labels,
                 .trails = trails,
                 .stale = stale };
    }

    void presentation_state::apply(const view_toggles& toggles) noexcept
    {
        grid = toggles.grid;
        axes_gizmo = toggles.axes_gizmo;
        category_visible = toggles.category_visible;
        labels = toggles.labels;
        trails = toggles.trails;
        stale = toggles.stale;
    }

    bool presentation_state::trail(const scene::object_id id, const scene::entity_category category) const noexcept
    {
        const auto found = entity_trails.find(id);
        return found != entity_trails.end() ? found->second : trails[static_cast<std::size_t>(category)];
    }

    per_category<bool> presentation_state::make_all(const bool value) noexcept
    {
        per_category<bool> all;
        all.fill(value);
        return all;
    }
} // namespace avis::workbench::representation
