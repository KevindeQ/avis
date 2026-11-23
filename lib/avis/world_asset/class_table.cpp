#include "avis/world_asset/class_table.h"

#include <algorithm>
#include <array>

namespace avis::world_asset
{
    namespace
    {
        // Defines class_table_version, class_table_slope_limit_deg and class_table_classes, written by
        // AVIS_CLASS_TABLE_GENERATOR (class_table_generator.cpp) from data/world/class_table.yaml
#include "avis/world_asset/class_table_data.inc"

        constexpr class_table table{ class_table_version, class_table_slope_limit_deg, class_table_classes };
    } // namespace

    std::string_view to_string(const class_group group) noexcept
    {
        switch (group)
        {
        case class_group::driving_surface:
            return "driving_surface";
        case class_group::other_ground:
            return "other_ground";
        case class_group::structure:
            return "structure";
        case class_group::street_furniture:
            return "street_furniture";
        case class_group::vegetation:
            return "vegetation";
        case class_group::movable:
            return "movable";
        case class_group::fallback:
            return "fallback";
        }
        return "fallback";
    }

    const class_info* class_table::find(const class_id id) const noexcept
    {
        const auto found = std::ranges::lower_bound(classes_, id, {}, &class_info::id);
        return found != classes_.end() && found->id == id ? &*found : nullptr;
    }

    const class_info* class_table::find(const std::string_view name) const noexcept
    {
        const auto found = std::ranges::find(classes_, name, &class_info::name);
        return found != classes_.end() ? &*found : nullptr;
    }

    bool class_table::is_ground(const class_id id) const noexcept
    {
        const class_info* info = find(id);
        return info != nullptr && info->ground;
    }

    bool class_table::is_drivable(const class_id id) const noexcept
    {
        const class_info* info = find(id);
        return info != nullptr && info->drivable;
    }

    bool class_table::is_obstacle(const class_id id, const double face_slope_deg) const noexcept
    {
        return !(is_ground(id) && face_slope_deg <= slope_limit_deg_);
    }

    const class_table& avis_class_table() noexcept
    {
        return table;
    }
} // namespace avis::world_asset
