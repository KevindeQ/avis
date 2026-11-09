#include "representation/stale_representation.h"

#include "representation/presentation_state.h"

#include "avis/log.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/rendering.h"
#include "avis/scene/components/viewing.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace avis::visualizer::representation
{
    namespace
    {
        using namespace avis::scene::components;
        using scene::entity;

        constexpr const char* logger_name = "visualizer";

        // Rec. 709 luminance of a linear colour
        float luminance(const float red, const float green, const float blue) noexcept
        {
            return 0.2126f * red + 0.7152f * green + 0.0722f * blue;
        }

        float toward(const float value, const float target) noexcept
        {
            return target + (value - target) * dimmed_saturation;
        }
    } // namespace

    scene::material_description dim(const scene::material_description& base)
    {
        scene::material_description dimmed = base;
        scene::color& color = dimmed.base_color_factor;
        const float grey = luminance(color.red, color.green, color.blue);
        color.red = toward(color.red, grey);
        color.green = toward(color.green, grey);
        color.blue = toward(color.blue, grey);
        color.alpha *= dimmed_opacity;

        Eigen::Vector3f& emissive = dimmed.emissive_factor;
        const float emissive_grey = luminance(emissive.x(), emissive.y(), emissive.z());
        emissive = emissive.unaryExpr([&](const float value) { return toward(value, emissive_grey); });

        dimmed.alpha = scene::alpha_mode::blend;
        dimmed.debug_name = base.debug_name.empty() ? "stale" : base.debug_name + " (stale)";
        return dimmed;
    }

    stale_representation::~stale_representation()
    {
        for (const auto& [base, dimmed] : variants_)
        {
            assets_.release(dimmed);
            assets_.release(base);
        }
    }

    void stale_representation::update(
        scene::scene& scene, const presentation_state& state, const avis::simulation::simulation_duration time)
    {
        entt::registry& registry = scene.registry();

        // Which entities are stale now
        std::unordered_map<entity, scene::object_id> stale;
        if (state.stale)
        {
            const stale_settings& settings = state.representation.stale;
            const auto after = std::chrono::duration_cast<avis::simulation::simulation_duration>(
                std::chrono::duration<double>{ settings.after_seconds });
            for (const auto [candidate, who, stamp] : registry.view<identity, update_stamp>().each())
            {
                if (std::ranges::find(settings.categories, who.category) != settings.categories.end() &&
                    time - stamp.latest().time > after)
                {
                    stale.emplace(candidate, who.id);
                }
            }
        }
        for (const auto& [candidate, id] : stale_)
        {
            if (!stale.contains(candidate))
            {
                changes_.push_back({ .id = id, .stale = false });
            }
        }
        for (const auto& [candidate, id] : stale)
        {
            if (!stale_.contains(candidate))
            {
                changes_.push_back({ .id = id, .stale = true });
            }
        }
        stale_ = std::move(stale);
        if (stale_.empty() && !dimmed_)
        {
            return; // nothing to dim, and nothing to restore
        }

        // Every instance: dimmed when its owner is stale, its base material otherwise. Patching a component doesn't
        // change the view's membership.
        dimmed_ = false;
        std::vector<scene::material_handle> wanted;
        for (const auto [instance, assigned] : registry.view<material>().each())
        {
            if (const render_options* options = registry.try_get<render_options>(instance);
                options != nullptr && options->flags.count(scene::instance_flags::screen_aligned) != 0)
            {
                continue; // labels
            }
            const represents* link = registry.try_get<represents>(instance);
            const bool dimmed = stale_.contains(link != nullptr ? link->owner : instance);

            wanted.assign(assigned.materials.begin(), assigned.materials.end());
            for (scene::material_handle& handle : wanted)
            {
                if (!handle.valid())
                {
                    continue;
                }
                const auto base = bases_.find(handle);
                if (dimmed && base == bases_.end())
                {
                    if (const scene::material_handle variant_handle = variant(handle); variant_handle.valid())
                    {
                        handle = variant_handle;
                    }
                }
                else if (!dimmed && base != bases_.end())
                {
                    handle = base->second;
                }
                dimmed_ |= dimmed && bases_.contains(handle);
            }
            if (!std::ranges::equal(wanted, assigned.materials))
            {
                registry.patch<material>(
                    instance, [&](material& target) { target.materials.assign(wanted.begin(), wanted.end()); });
            }
        }
    }

    void stale_representation::clear() noexcept
    {
        stale_.clear();
        changes_.clear();
        dimmed_ = false;
    }

    std::vector<stale_change> stale_representation::take_changes()
    {
        return std::exchange(changes_, {});
    }

    scene::material_handle stale_representation::variant(const scene::material_handle base)
    {
        if (const auto found = variants_.find(base); found != variants_.end())
        {
            return found->second;
        }
        const scene::versioned_material current = assets_.current(base);
        if (current.data == nullptr)
        {
            return {};
        }
        result<scene::material_handle> created = assets_.create_material(dim(*current.data));
        if (!created)
        {
            log::get(logger_name)->warn("representation: a stale material variant can't be made: {}", created.error());
            return {};
        }
        // The base too, so a stale instance can always go back to it
        assets_.retain(base);
        variants_.emplace(base, *created);
        bases_.emplace(*created, base);
        return *created;
    }
} // namespace avis::visualizer::representation
