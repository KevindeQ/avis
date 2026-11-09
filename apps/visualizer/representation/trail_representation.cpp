#include "representation/trail_representation.h"

#include "representation/helper_parts.h"
#include "representation/presentation_state.h"

#include "avis/log.h"
#include "avis/scene/assets/mesh_builder.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/rendering.h"

#include <algorithm>
#include <format>
#include <utility>

namespace avis::visualizer::representation
{
    namespace
    {
        using namespace avis::scene::components;
        using scene::entity;

        constexpr const char* logger_name = "visualizer";

        bool same_settings(const trail_settings& a, const trail_settings& b) noexcept
        {
            return a.duration_seconds == b.duration_seconds && a.minimum_spacing == b.minimum_spacing &&
                   a.line_color == b.line_color && a.line_width == b.line_width;
        }

        // What the blocks' material depends on
        bool same_look(const trail_settings& a, const trail_settings& b) noexcept
        {
            return a.line_color == b.line_color && a.line_width == b.line_width;
        }
    } // namespace

    std::optional<scene::mesh_data>
        build_trail_block(const std::deque<trail_sample>& samples, const std::size_t first, const std::size_t last)
    {
        if (last <= first || last >= samples.size())
        {
            return std::nullopt;
        }
        scene::mesh_builder builder{ scene::mesh_topology::lines };
        builder.reserve(last - first + 1, 2 * (last - first));
        for (std::size_t index = first; index <= last; ++index)
        {
            builder.add_vertex(samples[index].position);
        }
        bool segments = false;
        for (std::size_t index = first; index < last; ++index)
        {
            if (samples[index + 1].starts_segment)
            {
                continue; // no line across a discontinuity
            }
            builder.add_index(static_cast<std::uint32_t>(index - first));
            builder.add_index(static_cast<std::uint32_t>(index + 1 - first));
            segments = true;
        }
        if (!segments)
        {
            return std::nullopt;
        }
        result<scene::mesh_data> data = std::move(builder).build();
        if (!data)
        {
            log::get(logger_name)->warn("representation: a trail block can't be built: {}", data.error());
            return std::nullopt;
        }
        return std::move(*data);
    }

    bool trail_representation::update(scene::scene& scene, const presentation_state& state)
    {
        assign_trails(scene, state);

        entt::registry& registry = scene.registry();
        for (auto& [owner, entry] : trails_)
        {
            entry.seen = false;
        }

        bool changed = false;
        // Creating helpers adds no trail, so the view is stable while it's walked
        for (const entity owner : registry.view<trail>())
        {
            trail_state& entry = trails_[owner];
            entry.seen = true;
            if (entry.helper == entt::null || !scene.alive(entry.helper))
            {
                entry.blocks.clear(); // the helper's subtree went with it
                const result<entity> helper = scene.create_entity(
                    { .name = std::format("{} trail", registry.get<identity>(owner).name),
                      .category = scene::entity_category::helper,
                      .parent = find_helpers_group(scene, group_),
                      .represents = owner });
                if (!helper)
                {
                    log::get(logger_name)
                        ->error(
                            "representation: the trail helper of {:#x} could not be created: {}",
                            registry.get<identity>(owner).id,
                            helper.error());
                    entry.helper = entt::null;
                    continue;
                }
                entry.helper = *helper;
            }
            changed |= refresh(scene, owner, entry);
        }

        for (auto found = trails_.begin(); found != trails_.end();)
        {
            if (found->second.seen)
            {
                ++found;
                continue;
            }
            changed |= !found->second.blocks.empty();
            release(scene, found->second);
            found = trails_.erase(found);
        }
        return changed;
    }

    void trail_representation::assign_trails(scene::scene& scene, const presentation_state& state)
    {
        entt::registry& registry = scene.registry();
        for (const auto [owner, driver, who] : registry.view<driver_entity, identity>().each())
        {
            const bool wanted = who.category != scene::entity_category::helper && state.trail(who.id, who.category);
            if (!wanted)
            {
                if (registry.all_of<trail>(owner))
                {
                    registry.remove<trail>(owner);
                }
                continue;
            }

            // An entity switched on from the tree in a category without a duration gets the default one
            const trail_category_settings& category =
                state.representation.trails[static_cast<std::size_t>(who.category)];
            trail_settings settings;
            if (category.duration_seconds > 0.0f)
            {
                settings.duration_seconds = category.duration_seconds;
            }
            settings.minimum_spacing = category.minimum_spacing;

            if (const trail* current = registry.try_get<trail>(owner); current == nullptr)
            {
                registry.emplace<trail>(owner, trail{ .settings = settings, .samples = {} });
            }
            else if (!same_settings(current->settings, settings))
            {
                // The samples stay: they're the scene's (08 §9.2)
                registry.patch<trail>(owner, [&](trail& path) { path.settings = settings; });
            }
        }
    }

    bool trail_representation::refresh(scene::scene& scene, const entity owner, trail_state& entry)
    {
        const trail& component = scene.registry().get<trail>(owner);
        const std::deque<trail_sample>& samples = component.samples;

        // A new colour or width only swaps the blocks' material
        if (!same_look(entry.settings, component.settings))
        {
            entry.settings = component.settings;
            if (const result<scene::material_handle> material = material_for(entry.settings))
            {
                for (auto& [index, block] : entry.blocks)
                {
                    if (block.mesh.exists(scene))
                    {
                        scene.registry().emplace_or_replace<scene::components::material>(
                            block.mesh.helper, scene::components::material{ .materials = { *material } });
                    }
                }
            }
        }
        entry.settings = component.settings;

        // The scene only appends at the back and expires from the front, with rising times, so the samples since the
        // last update are the ones newer than the last one seen. Anything else (a trail removed and added again)
        // starts the sequence over.
        std::size_t appended = 0;
        if (entry.count == 0)
        {
            appended = samples.size();
        }
        else
        {
            while (appended < samples.size() && samples[samples.size() - 1 - appended].time > entry.back_time)
            {
                ++appended;
            }
        }
        const std::size_t kept = samples.size() - appended;
        bool changed = false;
        if (kept > entry.count || (kept != 0 && samples[kept - 1].time != entry.back_time))
        {
            for (auto& [index, block] : entry.blocks)
            {
                changed |= block.mesh.exists(scene);
                release_dynamic_mesh(scene, block.mesh);
            }
            entry.blocks.clear();
            entry.front = 0;
        }
        else
        {
            entry.front += entry.count - kept; // the expired ones
        }
        entry.count = samples.size();
        if (!samples.empty())
        {
            entry.back_time = samples.back().time;
        }

        // The blocks that hold at least two samples: from the one holding the front to the one holding the last pair
        const std::uint64_t front = entry.front;
        const std::uint64_t end = front + samples.size(); // one past the last sample
        const bool any = samples.size() >= 2;
        const std::uint64_t first_block = front / trail_block_stride;
        const std::uint64_t last_block = any ? (end - 2) / trail_block_stride : 0;

        for (auto block = entry.blocks.begin(); block != entry.blocks.end();)
        {
            if (any && block->first >= first_block && block->first <= last_block)
            {
                ++block;
                continue;
            }
            changed |= block->second.mesh.exists(scene);
            release_dynamic_mesh(scene, block->second.mesh);
            block = entry.blocks.erase(block);
        }
        if (!any)
        {
            return changed;
        }

        for (std::uint64_t index = first_block; index <= last_block; ++index)
        {
            const std::uint64_t first = std::max(index * trail_block_stride, front);
            const std::uint64_t last = std::min(index * trail_block_stride + trail_block_stride, end - 1);
            const auto [found, inserted] = entry.blocks.try_emplace(index);
            block_state& block = found->second;
            if (!inserted && block.first == first && block.last == last)
            {
                continue; // complete, or nothing arrived or expired in it
            }
            block.first = first;
            block.last = last;
            block.mesh.pending.reset();

            std::optional<scene::mesh_data> data = build_trail_block(
                samples, static_cast<std::size_t>(first - front), static_cast<std::size_t>(last - front));
            if (!data)
            {
                // Only discontinuities: nothing to draw
                changed |= block.mesh.exists(scene);
                release_dynamic_mesh(scene, block.mesh);
                block.drawable = false;
                continue;
            }
            block.drawable = true;
            block.mesh.set_pending(std::move(*data));
            block.mesh.changed = true;
            changed = true;
        }
        return changed;
    }

    void trail_representation::collect(const scene::scene& scene, std::vector<budget_item>& items)
    {
        collected_.clear();
        for (const auto& [owner, entry] : trails_)
        {
            for (const auto& [index, block] : entry.blocks)
            {
                if (!block.drawable)
                {
                    continue;
                }
                items.push_back(block.mesh.item(scene, budget_kind::trail));
                collected_.emplace_back(owner, index);
            }
        }
    }

    void trail_representation::execute(scene::scene& scene, const std::size_t index, const budget_decision& decision)
    {
        if (index >= collected_.size() || decision.action == budget_action::keep)
        {
            return;
        }
        const auto [owner, block_index] = collected_[index];
        const auto found = trails_.find(owner);
        if (found == trails_.end())
        {
            return;
        }
        const auto block = found->second.blocks.find(block_index);
        if (block == found->second.blocks.end())
        {
            return;
        }
        if (decision.action == budget_action::release)
        {
            release_dynamic_mesh(scene, block->second.mesh);
            return;
        }
        if (const result<void> built = build(scene, owner, found->second, block_index, block->second); !built)
        {
            log::get(logger_name)
                ->error(
                    "representation: a trail block of {:#x} could not be built: {}",
                    scene.registry().get<identity>(owner).id,
                    built.error());
        }
    }

    void trail_representation::finish() noexcept
    {
        for (auto& [owner, entry] : trails_)
        {
            for (auto& [index, block] : entry.blocks)
            {
                block.mesh.pending.reset();
            }
        }
    }

    std::uint64_t trail_representation::used_bytes(const scene::scene& scene) const noexcept
    {
        std::uint64_t bytes = 0;
        for (const auto& [owner, entry] : trails_)
        {
            for (const auto& [index, block] : entry.blocks)
            {
                bytes += block.mesh.exists(scene) ? block.mesh.current_bytes : 0;
            }
        }
        return bytes;
    }

    entity trail_representation::helper(const entity owner) const noexcept
    {
        const auto found = trails_.find(owner);
        return found != trails_.end() ? found->second.helper : entity{ entt::null };
    }

    std::size_t trail_representation::block_count(const entity owner) const noexcept
    {
        const auto found = trails_.find(owner);
        return found != trails_.end() ? found->second.blocks.size() : 0;
    }

    const dynamic_mesh* trail_representation::block_mesh(const entity owner, const std::size_t index) const noexcept
    {
        const auto found = trails_.find(owner);
        if (found == trails_.end() || index >= found->second.blocks.size())
        {
            return nullptr;
        }
        return &std::next(found->second.blocks.begin(), static_cast<std::ptrdiff_t>(index))->second.mesh;
    }

    void trail_representation::release(scene::scene& scene, trail_state& entry)
    {
        // The blocks are the helper's children: they go with it, and their meshes with them
        if (entry.helper != entt::null && scene.alive(entry.helper))
        {
            static_cast<void>(scene.destroy_entity(entry.helper));
        }
        entry.helper = entt::null;
        entry.blocks.clear();
    }

    result<scene::material_handle> trail_representation::material_for(const trail_settings& settings)
    {
        return materials_.get(
            { .role = material_role::lines, .base_color = settings.line_color, .line_width = settings.line_width });
    }

    result<void> trail_representation::build(
        scene::scene& scene, const entity owner, trail_state& entry, const std::uint64_t index, block_state& block)
    {
        std::optional<scene::mesh_data> data = std::move(block.mesh.pending);
        block.mesh.pending.reset();
        if (!data)
        {
            // A plan after the one this block's data was built for: from the samples, which still hold it
            const std::deque<trail_sample>& samples = scene.registry().get<trail>(owner).samples;
            if (block.first < entry.front || block.last >= entry.front + samples.size())
            {
                return {}; // expired since: the next update rebuilds it
            }
            data = build_trail_block(
                samples,
                static_cast<std::size_t>(block.first - entry.front),
                static_cast<std::size_t>(block.last - entry.front));
            if (!data)
            {
                return {};
            }
        }
        const result<scene::material_handle> material = material_for(entry.settings);
        if (!material)
        {
            return std::unexpected(material.error());
        }
        const auto vertices = static_cast<std::uint32_t>(data->positions.size());
        return build_dynamic_mesh(
            scene,
            block.mesh,
            std::move(*data),
            vertices,
            { .materials = { *material }, .layer = scene::draw_layer::overlay, .flags = overlay_flags },
            entry.helper,
            owner,
            std::format("trail block {}", index));
    }
} // namespace avis::visualizer::representation
