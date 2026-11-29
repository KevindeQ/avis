#include "driver_host/model/registry.h"

#include <algorithm>

namespace avis::driver_host::model
{
    namespace
    {
        constexpr auto name_of = [](const model_info* const info) { return info->name; };

        // A function's static, so it exists when the first registration runs
        model_registry& mutable_built_in_models()
        {
            static model_registry registry;
            return registry;
        }
    } // namespace

    void model_registry::add(const model_info& info)
    {
        models_.insert(std::ranges::upper_bound(models_, info.name, {}, name_of), &info);
    }

    const model_info* model_registry::find(const std::string_view name) const noexcept
    {
        const auto found = std::ranges::lower_bound(models_, name, {}, name_of);
        return found != models_.end() && (*found)->name == name ? *found : nullptr;
    }

    const model_registry& built_in_models()
    {
        return mutable_built_in_models();
    }

    detail::registration::registration(const model_info& info)
    {
        mutable_built_in_models().add(info);
    }
} // namespace avis::driver_host::model
