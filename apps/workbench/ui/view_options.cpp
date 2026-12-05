#include "ui/view_options.h"

#include "avis/scene/types.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace avis::workbench::ui
{
    namespace
    {
        scene::entity_category category_of(const int category) noexcept
        {
            return static_cast<scene::entity_category>(category);
        }

        std::size_t slot(const int category) noexcept
        {
            return static_cast<std::size_t>(category);
        }
    } // namespace

    view_options::view_options(
        const representation::presentation_state& initial,
        std::function<void(simulation::simulation_command)> post,
        QObject* const parent) :
        QObject(parent),
        state_{ initial },
        post_{ std::move(post) }
    {}

    void view_options::set_grid(const bool visible)
    {
        if (visible != state_.grid)
        {
            state_.grid = visible;
            send(simulation::set_helper_visibility{ .helper = representation::helper_kind::grid, .visible = visible });
        }
    }

    void view_options::set_axes(const bool visible)
    {
        if (visible != state_.axes_gizmo)
        {
            state_.axes_gizmo = visible;
            send(
                simulation::set_helper_visibility{ .helper = representation::helper_kind::axes_gizmo,
                                                   .visible = visible });
        }
    }

    void view_options::set_staleness(const bool enabled)
    {
        if (enabled != state_.stale)
        {
            state_.stale = enabled;
            send(simulation::set_staleness{ .enabled = enabled });
        }
    }

    void view_options::set_tile_lod_bias(const int bias)
    {
        const int clamped = std::clamp(bias, -3, 3);
        if (clamped != state_.world_tiles.lod_bias)
        {
            state_.world_tiles.lod_bias = clamped;
            send(simulation::set_world_tile_view{ .view = state_.world_tiles });
        }
    }

    void view_options::set_tile_debug_colouring(const bool enabled)
    {
        if (enabled != state_.world_tiles.debug_colouring)
        {
            state_.world_tiles.debug_colouring = enabled;
            send(simulation::set_world_tile_view{ .view = state_.world_tiles });
        }
    }

    bool view_options::categoryVisible(const int category) const
    {
        return valid(category) && state_.category_visible[slot(category)];
    }

    void view_options::setCategoryVisible(const int category, const bool visible)
    {
        if (valid(category) && state_.category_visible[slot(category)] != visible)
        {
            state_.category_visible[slot(category)] = visible;
            send(simulation::set_category_visibility{ .category = category_of(category), .visible = visible });
        }
    }

    bool view_options::labels(const int category) const
    {
        return valid(category) && state_.labels[slot(category)];
    }

    void view_options::setLabels(const int category, const bool enabled)
    {
        if (valid(category) && state_.labels[slot(category)] != enabled)
        {
            state_.labels[slot(category)] = enabled;
            send(simulation::set_category_labels{ .category = category_of(category), .enabled = enabled });
        }
    }

    bool view_options::trails(const int category) const
    {
        return valid(category) && state_.trails[slot(category)];
    }

    void view_options::setTrails(const int category, const bool enabled)
    {
        if (valid(category) && state_.trails[slot(category)] != enabled)
        {
            state_.trails[slot(category)] = enabled;
            send(simulation::set_category_trails{ .category = category_of(category), .enabled = enabled });
        }
    }

    void view_options::resetScene()
    {
        if (post_)
        {
            post_(simulation::reset_scene{});
        }
    }

    bool view_options::valid(const int category) noexcept
    {
        return category >= 0 && static_cast<std::size_t>(category) < scene::entity_category_count;
    }

    void view_options::send(simulation::simulation_command command)
    {
        if (post_)
        {
            post_(std::move(command));
        }
        Q_EMIT changed();
    }
} // namespace avis::workbench::ui
