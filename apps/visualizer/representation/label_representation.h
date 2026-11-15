#ifndef AVIS_VISUALIZER_REPRESENTATION_LABEL_REPRESENTATION_H
#define AVIS_VISUALIZER_REPRESENTATION_LABEL_REPRESENTATION_H

// Labels to glyph-quad meshes on the font atlas (docs/design/08-scene-management.md §8.1, 12 §9):
// - adds a `label` to every Driver entity whose category has labels on (the View menu) and a template in
//   representation.labels.templates, anchored above its display shape, and removes it otherwise
// - formats each label's text with scene::format_label and lays it out into a mesh in pixels (glyph quads on a
//   background quad), rebuilt only when the text changes, at most every rebuild_interval per label
// - draws it through a child helper at the anchor: overlay_on_top, screen_aligned, not pickable, with the style's
//   maximum_view_distance and a layer_priority above the box edges
// - keeps labels.maximum_count of them, the nearest to the primary vehicle, and hides the others' helpers
//
// One material for every label: unlit, blended, the atlas times the vertex colours, which carry the text and
// background colours. Without a font nothing is drawn. Owned by the simulation thread.

#include "fonts/font_atlas.h"
#include "representation/helper_parts.h"

#include "avis/error.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/assets/mesh_data.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/viewing.h"
#include "avis/scene/scene.h"

#include <Eigen/Dense>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace avis::visualizer::representation
{
    struct presentation_state;

    // A label's padding around the text, in pixels at the atlas's pixel height (scaled with the label's)
    inline constexpr float label_padding_x = 4.0f;
    inline constexpr float label_padding_y = 2.0f;

    // The text as codepoints; an invalid UTF-8 sequence becomes U+FFFD
    std::u32string decode_utf8(std::string_view text);

    // The label's mesh, in pixels around the anchor, y up: the background quad first (when its alpha isn't 0), then
    // one quad per glyph with ink, centred horizontally, with the background's bottom edge on the anchor, all moved
    // by `pixel_offset`. Glyphs advance by the metrics plus kerning, scaled by pixel_height over the atlas's. A
    // codepoint the atlas lacks draws '?'. Triangles with uv0 and color0 (the colours in sRGB). Fails only for an
    // empty layout (no background and nothing drawn).
    result<scene::mesh_data> layout_label(
        const fonts::font_metrics& metrics,
        std::string_view text,
        const scene::components::label_style& style,
        const Eigen::Vector2f& pixel_offset = Eigen::Vector2f::Zero());

    // The label's default anchor: the top of the entity's display shape plus anchor_clearance, in its frame
    Eigen::Vector3f default_label_anchor(const scene::components::display_shape* shape) noexcept;

    class label_representation
    {
    public:
        using clock = std::chrono::steady_clock;

        static constexpr std::chrono::milliseconds rebuild_interval{ 250 }; // per label, for text changes
        static constexpr float anchor_clearance = 0.3f; // metres above the display shape
        static constexpr std::uint8_t layer_priority = 1; // above box edges (0)

        // Creates the atlas texture and the label material when `font` isn't null. The cache must outlive this
        // object.
        static result<std::unique_ptr<label_representation>>
            create(scene::asset_cache& assets, std::shared_ptr<const fonts::font_atlas> font);

        ~label_representation(); // releases this object's references: meshes, material, texture

        label_representation(const label_representation&) = delete;
        label_representation& operator=(const label_representation&) = delete;

        // Labels added, rebuilt, hidden and removed as described above, at `now`
        void update(scene::scene& scene, const presentation_state& state, clock::time_point now);

        // Forgets every label, releasing their meshes, without touching the scene (it's about to be destroyed)
        void clear() noexcept;

        // When a throttled text change is due; nullopt when none is waiting
        std::optional<clock::time_point> next_due() const noexcept;

        bool has_font() const noexcept
        {
            return font_ != nullptr;
        }

        // The owner's label helper, or null
        scene::entity helper(scene::entity owner) const noexcept;

        // The text the owner's mesh shows, or empty
        std::string_view shown_text(scene::entity owner) const noexcept;

        // Meshes built since creation (created or updated), for tests
        std::size_t builds() const noexcept
        {
            return builds_;
        }

        scene::material_handle material() const noexcept
        {
            return material_;
        }

        std::size_t size() const noexcept
        {
            return labels_.size();
        }

    private:
        struct label_state
        {
            scene::entity helper = entt::null;
            scene::mesh_handle mesh; // this object's reference
            std::string text; // what the mesh shows
            scene::components::label_style style;
            Eigen::Vector2f pixel_offset = Eigen::Vector2f::Zero();
            clock::time_point built{}; // when the mesh was last built
            std::optional<clock::time_point> due; // a text change waits until then
            bool keep = false; // seen this update
            bool shown = true; // among the maximum_count nearest
        };

        label_representation(scene::asset_cache& assets, std::shared_ptr<const fonts::font_atlas> font);

        // Adds and removes the label components of Driver entities by category
        static void assign_labels(scene::scene& scene, const presentation_state& state);

        // The mesh for the label's current text and style, rebuilt or deferred; false when nothing is to be drawn
        bool refresh(scene::scene& scene, scene::entity owner, label_state& label, clock::time_point now);

        // Hides all but the maximum_count nearest to the primary vehicle
        void limit(scene::scene& scene, std::uint32_t maximum_count);

        void release(scene::scene* scene, label_state& label) noexcept;

        scene::asset_cache& assets_;
        std::shared_ptr<const fonts::font_atlas> font_;
        scene::texture_handle texture_;
        scene::material_handle material_;
        std::unordered_map<scene::entity, label_state> labels_;
        std::size_t builds_ = 0;
    };
} // namespace avis::visualizer::representation

#endif
