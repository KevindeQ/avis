#ifndef AVIS_VISUALIZER_FONTS_FONT_ATLAS_H
#define AVIS_VISUALIZER_FONTS_FONT_ATLAS_H

// The label font atlas (docs/design/08-scene-management.md §8.1, 13 §5): white glyphs whose alpha is their coverage,
// baked by `dt font-atlas` into <base>.png and <base>@2x.png, and their metrics in <base>.json, which both scales
// share. Metrics are in pixels at 1x and at the atlas's pixel_height (the em size), with y pointing up from the
// baseline; uv rectangles are normalised, so they hold at either scale.
//
// The controller loads the atlas once at startup, at the scale that suits the screen (fonts/font_atlas_loading.h),
// and hands it to the representation, which makes the texture and the label material (label_representation.h).
// Header-only, so the Qt-free libraries (representation, simulation) can use it while the loader stays in the
// Visualizer target.

#include "avis/scene/assets/texture_data.h"

#include <Eigen/Dense>

#include <cstdint>
#include <unordered_map>

namespace avis::visualizer::fonts
{
    struct glyph_metrics
    {
        float advance = 0.0f; // from this glyph's pen position to the next one's
        Eigen::Vector2f bearing = Eigen::Vector2f::Zero(); // the bitmap's left edge, and its top above the baseline
        Eigen::Vector2f size = Eigen::Vector2f::Zero(); // 0 × 0: nothing drawn (a space)
        Eigen::Vector4f uv = Eigen::Vector4f::Zero(); // u0, v0 (top left), u1, v1
    };

    // The key of a kerning pair: left << 32 | right
    constexpr std::uint64_t kerning_pair_key(const char32_t left, const char32_t right) noexcept
    {
        return (std::uint64_t{ left } << 32) | std::uint64_t{ right };
    }

    struct font_metrics
    {
        float pixel_height = 0.0f; // the em size the metrics are measured at
        float ascender = 0.0f;
        float descender = 0.0f; // negative: below the baseline
        float line_height = 0.0f;
        std::uint32_t width = 0; // the 1x atlas; the 2x one is twice as large
        std::uint32_t height = 0;
        Eigen::Vector4f solid = Eigen::Vector4f::Zero(); // an opaque block, for background quads
        std::unordered_map<char32_t, glyph_metrics> glyphs;
        std::unordered_map<std::uint64_t, float> kerning_pairs; // kerning_pair_key → added to left's advance

        // null when the font has no glyph for it
        const glyph_metrics* find(const char32_t codepoint) const noexcept
        {
            const auto found = glyphs.find(codepoint);
            return found != glyphs.end() ? &found->second : nullptr;
        }

        // 0 for a pair without kerning
        float kerning(const char32_t left, const char32_t right) const noexcept
        {
            const auto found = kerning_pairs.find(kerning_pair_key(left, right));
            return found != kerning_pairs.end() ? found->second : 0.0f;
        }
    };

    // A loaded atlas: the metrics and the texture at one scale
    struct font_atlas
    {
        font_metrics metrics;
        scene::texture_data texture; // RGBA8 sRGB, one mip
        float scale = 1.0f; // texels per atlas pixel: 1 or 2
    };
} // namespace avis::visualizer::fonts

#endif
