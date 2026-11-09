#ifndef AVIS_VISUALIZER_REPRESENTATION_FONT_ATLAS_H
#define AVIS_VISUALIZER_REPRESENTATION_FONT_ATLAS_H

// The label font atlas (docs/design/08-scene-management.md §8.1, 13 §5): white glyphs whose alpha is their coverage,
// baked by `dt font-atlas` into <base>.png and <base>@2x.png, and their metrics in <base>.json, which both scales
// share. Metrics are in pixels at 1x and at the atlas's pixel_height (the em size), with y pointing up from the
// baseline; uv rectangles are normalised, so they hold at either scale.
//
// The controller loads the atlas once at startup, at the scale that suits the screen, and hands it to the
// representation, which makes the texture and the label material (label_representation.h). Pure functions: safe on
// any thread.

#include "avis/error.h"
#include "avis/scene/assets/texture_data.h"

#include <Eigen/Dense>

#include <cstdint>
#include <filesystem>
#include <string_view>
#include <unordered_map>

namespace avis::visualizer::representation
{
    struct glyph_metrics
    {
        float advance = 0.0f; // from this glyph's pen position to the next one's
        Eigen::Vector2f bearing = Eigen::Vector2f::Zero(); // the bitmap's left edge, and its top above the baseline
        Eigen::Vector2f size = Eigen::Vector2f::Zero(); // 0 × 0: nothing drawn (a space)
        Eigen::Vector4f uv = Eigen::Vector4f::Zero(); // u0, v0 (top left), u1, v1
    };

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
        std::unordered_map<std::uint64_t, float> kerning_pairs; // (left << 32 | right) → added to left's advance

        // null when the font has no glyph for it
        const glyph_metrics* find(char32_t codepoint) const noexcept;

        // 0 for a pair without kerning
        float kerning(char32_t left, char32_t right) const noexcept;
    };

    // Parses <base>.json (`avis_font_atlas: 1`). Strict, as the file is generated: a missing key, a wrong type, a
    // repeated glyph or a uv outside [0, 1] is an error_domain::parse error with its position and key path
    // ("labels.json:12:5: glyphs[3].uv: ...").
    result<font_metrics> parse_font_metrics(std::string_view json, std::string_view source_name = {});

    // A loaded atlas: the metrics and the texture at one scale
    struct font_atlas
    {
        font_metrics metrics;
        scene::texture_data texture; // RGBA8 sRGB, one mip
        float scale = 1.0f; // texels per atlas pixel: 1 or 2
    };

    // The 2x atlas is chosen above this device pixel ratio
    inline constexpr float high_dpi_threshold = 1.25f;

    // <base>.json, and <base>.png or <base>@2x.png
    std::filesystem::path font_metrics_path(const std::filesystem::path& base);
    std::filesystem::path font_texture_path(const std::filesystem::path& base, float scale);

    // Reads and decodes the atlas at the scale for `device_pixel_ratio`. A missing file is an io not_found error naming
    // it; a texture whose size doesn't match the metrics is an error too.
    result<font_atlas> load_font_atlas(const std::filesystem::path& base, float device_pixel_ratio);
} // namespace avis::visualizer::representation

#endif
