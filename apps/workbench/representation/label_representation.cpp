#include "representation/label_representation.h"

#include "representation/presentation_state.h"

#include "avis/log.h"
#include "avis/scene/assets/material.h"
#include "avis/scene/assets/mesh_builder.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/rendering.h"
#include "avis/scene/components/spatial.h"
#include "avis/scene/components/vehicle.h"
#include "avis/scene/error.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <tuple>
#include <utility>
#include <vector>

namespace avis::workbench::representation
{
    namespace
    {
        using namespace avis::scene::components;
        using scene::entity;

        constexpr const char* logger_name = "workbench";
        constexpr char32_t replacement_character = 0xFFFD;
        constexpr char32_t fallback_glyph = U'?';

        std::uint8_t to_srgb8(const float linear) noexcept
        {
            const float clamped = std::clamp(linear, 0.0f, 1.0f);
            const float encoded =
                clamped <= 0.0031308f ? 12.92f * clamped : 1.055f * std::pow(clamped, 1.0f / 2.4f) - 0.055f;
            return static_cast<std::uint8_t>(std::lround(encoded * 255.0f));
        }

        std::array<std::uint8_t, 4> to_srgb8(const scene::color& color) noexcept
        {
            return { to_srgb8(color.red),
                     to_srgb8(color.green),
                     to_srgb8(color.blue),
                     static_cast<std::uint8_t>(std::lround(std::clamp(color.alpha, 0.0f, 1.0f) * 255.0f)) };
        }

        // Four corners, counter-clockwise from the bottom left in y-up pixels; uv rows run top to bottom
        void add_quad(
            scene::mesh_builder& builder,
            std::uint32_t& vertex_count,
            const Eigen::Vector2f& minimum,
            const Eigen::Vector2f& maximum,
            const Eigen::Vector4f& uv,
            const std::array<std::uint8_t, 4> color)
        {
            builder.add_vertex({ minimum.x(), minimum.y(), 0.0f }).uv({ uv[0], uv[3] }).color(color);
            builder.add_vertex({ maximum.x(), minimum.y(), 0.0f }).uv({ uv[2], uv[3] }).color(color);
            builder.add_vertex({ maximum.x(), maximum.y(), 0.0f }).uv({ uv[2], uv[1] }).color(color);
            builder.add_vertex({ minimum.x(), maximum.y(), 0.0f }).uv({ uv[0], uv[1] }).color(color);
            for (const std::uint32_t corner : { 0u, 1u, 2u, 0u, 2u, 3u })
            {
                builder.add_index(vertex_count + corner);
            }
            vertex_count += 4;
        }

        bool same_style(const label_style& a, const label_style& b) noexcept
        {
            return a.text_color == b.text_color && a.background == b.background && a.pixel_height == b.pixel_height &&
                   a.maximum_view_distance == b.maximum_view_distance;
        }

        bool same_label(const label& a, const label& b) noexcept
        {
            return a.text_template == b.text_template && a.anchor_offset == b.anchor_offset &&
                   a.pixel_offset == b.pixel_offset && same_style(a.style, b.style);
        }

        scene::transform anchor_transform(const label& component)
        {
            scene::transform local;
            local.position = component.anchor_offset;
            return local;
        }
    } // namespace

    std::u32string decode_utf8(const std::string_view text)
    {
        std::u32string decoded;
        decoded.reserve(text.size());
        std::size_t index = 0;
        while (index < text.size())
        {
            const auto lead = static_cast<unsigned char>(text[index]);
            std::size_t length = 0;
            char32_t codepoint = 0;
            char32_t minimum = 0;
            if (lead < 0x80)
            {
                decoded.push_back(lead);
                ++index;
                continue;
            }
            if ((lead & 0xE0) == 0xC0)
            {
                length = 2;
                codepoint = lead & 0x1F;
                minimum = 0x80;
            }
            else if ((lead & 0xF0) == 0xE0)
            {
                length = 3;
                codepoint = lead & 0x0F;
                minimum = 0x800;
            }
            else if ((lead & 0xF8) == 0xF0)
            {
                length = 4;
                codepoint = lead & 0x07;
                minimum = 0x10000;
            }
            bool valid = length != 0 && index + length <= text.size();
            for (std::size_t continuation = 1; valid && continuation < length; ++continuation)
            {
                const auto next = static_cast<unsigned char>(text[index + continuation]);
                valid = (next & 0xC0) == 0x80;
                codepoint = (codepoint << 6) | (next & 0x3F);
            }
            valid =
                valid && codepoint >= minimum && codepoint <= 0x10FFFF && (codepoint < 0xD800 || codepoint > 0xDFFF);
            decoded.push_back(valid ? codepoint : replacement_character);
            index += valid ? length : 1;
        }
        return decoded;
    }

    result<scene::mesh_data> layout_label(
        const fonts::font_metrics& metrics,
        const std::string_view text,
        const label_style& style,
        const Eigen::Vector2f& pixel_offset)
    {
        const float scale = style.pixel_height / metrics.pixel_height;

        // Pen positions first: the text is centred on the anchor, so its width is needed before any quad
        struct placed_glyph
        {
            const fonts::glyph_metrics* glyph = nullptr;
            float pen = 0.0f;
        };
        std::vector<placed_glyph> placed;
        float pen = 0.0f;
        std::optional<char32_t> previous;
        for (char32_t codepoint : decode_utf8(text))
        {
            const fonts::glyph_metrics* glyph = metrics.find(codepoint);
            if (glyph == nullptr)
            {
                codepoint = fallback_glyph;
                glyph = metrics.find(codepoint);
            }
            if (glyph == nullptr)
            {
                continue;
            }
            if (previous)
            {
                pen += metrics.kerning(*previous, codepoint) * scale;
            }
            placed.push_back({ glyph, pen });
            pen += glyph->advance * scale;
            previous = codepoint;
        }

        // The background spans the descender to the cap height (the ascender leaves room for accents and would look
        // top-heavy), plus the padding
        const fonts::glyph_metrics* capital = metrics.find(U'H');
        const float cap_height = capital != nullptr ? capital->bearing.y() : metrics.ascender;
        const float padding_x = label_padding_x * scale;
        const float padding_y = label_padding_y * scale;
        const float baseline = padding_y - metrics.descender * scale;
        const float top = baseline + cap_height * scale + padding_y;
        const float left = -0.5f * pen;

        scene::mesh_builder builder{ scene::mesh_topology::triangles };
        builder.reserve(4 * (placed.size() + 1), 6 * (placed.size() + 1));
        std::uint32_t vertex_count = 0;
        if (style.background.alpha > 0.0f)
        {
            const Eigen::Vector4f& solid = metrics.solid;
            const float u = 0.5f * (solid[0] + solid[2]);
            const float v = 0.5f * (solid[1] + solid[3]);
            add_quad(
                builder,
                vertex_count,
                Eigen::Vector2f{ left - padding_x, 0.0f } + pixel_offset,
                Eigen::Vector2f{ -left + padding_x, top } + pixel_offset,
                { u, v, u, v },
                to_srgb8(style.background));
        }
        const std::array<std::uint8_t, 4> text_color = to_srgb8(style.text_color);
        for (const placed_glyph& glyph : placed)
        {
            if (glyph.glyph->size.x() <= 0.0f || glyph.glyph->size.y() <= 0.0f)
            {
                continue; // a space: it only advances
            }
            const float x0 = left + glyph.pen + glyph.glyph->bearing.x() * scale;
            const float y1 = baseline + glyph.glyph->bearing.y() * scale;
            add_quad(
                builder,
                vertex_count,
                Eigen::Vector2f{ x0, y1 - glyph.glyph->size.y() * scale } + pixel_offset,
                Eigen::Vector2f{ x0 + glyph.glyph->size.x() * scale, y1 } + pixel_offset,
                glyph.glyph->uv,
                text_color);
        }
        if (vertex_count == 0)
        {
            return std::unexpected(
                scene::make_error(scene::error_kind::invalid_mesh, "the label has no background and no glyphs"));
        }
        return std::move(builder).build();
    }

    Eigen::Vector3f default_label_anchor(const display_shape* const shape) noexcept
    {
        float top = 0.0f;
        if (shape != nullptr)
        {
            switch (shape->shape)
            {
            case shape_kind::box:
                top = 0.5f * shape->extent.z(); // centred on the entity
                break;
            case shape_kind::vehicle:
            case shape_kind::mesh_asset:
            case shape_kind::axes:
                top = shape->extent.z(); // standing on the entity's origin
                break;
            case shape_kind::none:
            case shape_kind::frustum:
                break;
            }
        }
        return { 0.0f, 0.0f, top + label_representation::anchor_clearance };
    }

    // ---- label_representation ----

    result<std::unique_ptr<label_representation>>
        label_representation::create(scene::asset_cache& assets, std::shared_ptr<const fonts::font_atlas> font)
    {
        std::unique_ptr<label_representation> made{ new label_representation{ assets, std::move(font) } };
        if (made->font_ == nullptr)
        {
            return made;
        }

        result<scene::texture_handle> texture = assets.create_texture(made->font_->texture);
        if (!texture)
        {
            return std::unexpected(std::move(texture).error());
        }
        made->texture_ = *texture;

        scene::material_description description;
        description.base_color_factor = { 1.0f, 1.0f, 1.0f, 1.0f };
        description.metallic_factor = 0.0f;
        description.base_color_texture = made->texture_;
        description.shading = scene::shading_model::unlit;
        description.alpha = scene::alpha_mode::blend;
        description.double_sided = true;
        description.use_vertex_color = true;
        description.debug_name = "labels";
        result<scene::material_handle> material = assets.create_material(std::move(description));
        if (!material)
        {
            return std::unexpected(std::move(material).error());
        }
        made->material_ = *material;
        return made;
    }

    label_representation::label_representation(
        scene::asset_cache& assets, std::shared_ptr<const fonts::font_atlas> font) :
        assets_{ assets },
        font_{ std::move(font) }
    {}

    label_representation::~label_representation()
    {
        clear();
        if (material_.valid())
        {
            assets_.release(material_);
        }
        if (texture_.valid())
        {
            assets_.release(texture_);
        }
    }

    void label_representation::update(scene::scene& scene, const presentation_state& state, const clock::time_point now)
    {
        if (font_ == nullptr)
        {
            return;
        }
        assign_labels(scene, state);

        entt::registry& registry = scene.registry();
        for (auto& [owner, entry] : labels_)
        {
            entry.keep = false;
        }
        // Creating helpers adds no label, so the view is stable while it's walked
        for (const entity owner : registry.view<label, node_reference>())
        {
            label_state& entry = labels_[owner];
            entry.keep = refresh(scene, owner, entry, now);
        }
        for (auto found = labels_.begin(); found != labels_.end();)
        {
            if (found->second.keep)
            {
                ++found;
                continue;
            }
            release(&scene, found->second);
            found = labels_.erase(found);
        }

        limit(scene, state.representation.labels.maximum_count);

        for (auto& [owner, entry] : labels_)
        {
            const label& component = registry.get<label>(owner);
            avis::flags<scene::instance_flags> flags{ scene::instance_flags::screen_aligned };
            if (entry.shown)
            {
                flags |= scene::instance_flags::visible;
            }
            apply_part(
                scene,
                entry.helper,
                { .name = "label",
                  .mesh = entry.mesh,
                  .materials = { material_ },
                  .layer = scene::draw_layer::overlay_on_top,
                  .flags = flags,
                  .layer_priority = layer_priority,
                  .maximum_view_distance = component.style.maximum_view_distance,
                  .local = anchor_transform(component) });
        }
    }

    void label_representation::clear() noexcept
    {
        for (auto& [owner, entry] : labels_)
        {
            release(nullptr, entry);
        }
        labels_.clear();
    }

    std::optional<label_representation::clock::time_point> label_representation::next_due() const noexcept
    {
        std::optional<clock::time_point> due;
        for (const auto& [owner, entry] : labels_)
        {
            if (entry.due && (!due || *entry.due < *due))
            {
                due = entry.due;
            }
        }
        return due;
    }

    entity label_representation::helper(const entity owner) const noexcept
    {
        const auto found = labels_.find(owner);
        return found != labels_.end() ? found->second.helper : entity{ entt::null };
    }

    std::string_view label_representation::shown_text(const entity owner) const noexcept
    {
        const auto found = labels_.find(owner);
        return found != labels_.end() ? std::string_view{ found->second.text } : std::string_view{};
    }

    void label_representation::assign_labels(scene::scene& scene, const presentation_state& state)
    {
        entt::registry& registry = scene.registry();
        const label_settings& settings = state.representation.labels;
        for (const auto [owner, driver, who] : registry.view<streamed_entity, identity>().each())
        {
            const auto category = static_cast<std::size_t>(who.category);
            const std::string& text_template = settings.templates[category];
            const bool wanted =
                who.category != scene::entity_category::helper && state.labels[category] && !text_template.empty();
            if (!wanted)
            {
                if (registry.all_of<label>(owner))
                {
                    registry.remove<label>(owner);
                }
                continue;
            }

            label component;
            component.text_template = text_template;
            component.anchor_offset = default_label_anchor(registry.try_get<display_shape>(owner));
            component.style.pixel_height = settings.style.pixel_height;
            component.style.maximum_view_distance = settings.style.maximum_view_distance;
            if (const label* current = registry.try_get<label>(owner);
                current == nullptr || !same_label(*current, component))
            {
                registry.emplace_or_replace<label>(owner, std::move(component));
            }
        }
    }

    bool label_representation::refresh(
        scene::scene& scene, const entity owner, label_state& entry, const clock::time_point now)
    {
        entt::registry& registry = scene.registry();
        const label& component = registry.get<label>(owner);
        std::string text = scene.format_label(owner);
        if (text.empty())
        {
            return false;
        }

        const bool restyled = !same_style(entry.style, component.style) || entry.pixel_offset != component.pixel_offset;
        if (!entry.mesh.valid() || restyled || text != entry.text)
        {
            // A text change waits for the interval; a new label or a new style is built at once
            if (entry.mesh.valid() && !restyled && now < entry.built + rebuild_interval)
            {
                entry.due = entry.built + rebuild_interval;
            }
            else
            {
                const identity& who = registry.get<identity>(owner);
                result<scene::mesh_data> data =
                    layout_label(font_->metrics, text, component.style, component.pixel_offset);
                result<void> stored{};
                if (!data)
                {
                    stored = std::unexpected(std::move(data).error());
                }
                else if (entry.mesh.valid())
                {
                    stored = assets_.update_mesh(entry.mesh, std::move(*data));
                }
                else if (result<scene::mesh_handle> created = assets_.create_mesh(std::move(*data)))
                {
                    entry.mesh = *created;
                }
                else
                {
                    stored = std::unexpected(std::move(created).error());
                }
                entry.built = now;
                entry.due.reset();
                if (!stored)
                {
                    log::get(logger_name)
                        ->warn("representation: the label of {:#x} can't be drawn: {}", who.id, stored.error());
                    return entry.mesh.valid(); // an update keeps the previous text
                }
                ++builds_;
                entry.text = std::move(text);
                entry.style = component.style;
                entry.pixel_offset = component.pixel_offset;
            }
        }
        else
        {
            entry.due.reset(); // back to the text it shows
        }

        if (entry.helper == entt::null || !scene.alive(entry.helper))
        {
            const identity& who = registry.get<identity>(owner);
            const result<entity> helper = scene.create_entity(
                { .name = std::format("{} · label", who.name),
                  .category = scene::entity_category::helper,
                  .parent = owner,
                  .local = anchor_transform(component),
                  .represents = owner });
            if (!helper)
            {
                log::get(logger_name)
                    ->warn("representation: the label of {:#x} can't be drawn: {}", who.id, helper.error());
                return false;
            }
            entry.helper = *helper;
        }
        return true;
    }

    void label_representation::limit(scene::scene& scene, const std::uint32_t maximum_count)
    {
        for (auto& [owner, entry] : labels_)
        {
            entry.shown = true;
        }
        if (labels_.size() <= maximum_count)
        {
            return;
        }

        entt::registry& registry = scene.registry();
        Eigen::Vector3f centre = Eigen::Vector3f::Zero(); // the origin, without a primary vehicle
        for (const auto [candidate, state] : registry.view<vehicle>().each())
        {
            if (state.primary && registry.all_of<node_reference>(candidate))
            {
                centre = scene.world(candidate).translation();
                break;
            }
        }

        // Nearest first; the id breaks ties, so the choice doesn't depend on the map's order
        std::vector<std::tuple<float, scene::object_id, label_state*>> ranked;
        ranked.reserve(labels_.size());
        for (auto& [owner, entry] : labels_)
        {
            entry.shown = false;
            ranked.emplace_back(
                (scene.world(owner).translation() - centre).squaredNorm(), registry.get<identity>(owner).id, &entry);
        }
        const auto nearest = ranked.begin() + maximum_count;
        std::ranges::nth_element(
            ranked,
            nearest,
            [](const auto& a, const auto& b)
            { return std::tie(std::get<0>(a), std::get<1>(a)) < std::tie(std::get<0>(b), std::get<1>(b)); });
        for (auto kept = ranked.begin(); kept != nearest; ++kept)
        {
            std::get<2>(*kept)->shown = true;
        }
    }

    void label_representation::release(scene::scene* const scene, label_state& entry) noexcept
    {
        if (scene != nullptr && entry.helper != entt::null && scene->alive(entry.helper))
        {
            static_cast<void>(scene->destroy_entity(entry.helper));
        }
        entry.helper = entt::null;
        if (entry.mesh.valid())
        {
            assets_.release(entry.mesh);
            entry.mesh = {};
        }
    }
} // namespace avis::workbench::representation
