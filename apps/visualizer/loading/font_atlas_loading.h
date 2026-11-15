#ifndef AVIS_VISUALIZER_LOADING_FONT_ATLAS_LOADING_H
#define AVIS_VISUALIZER_LOADING_FONT_ATLAS_LOADING_H

// Reading the label font atlas that `dt font-atlas` bakes (docs/design/08-scene-management.md §8.1, 13 §5): <base>.json
// for the metrics, and <base>.png or <base>@2x.png. The result is a representation::font_atlas, which the controller
// hands to the representation. Pure functions: safe on any thread.

#include "representation/font_atlas.h"

#include "avis/error.h"

#include <filesystem>
#include <string_view>

namespace avis::visualizer::loading
{
    // Parses <base>.json (`avis_font_atlas: 1`). Strict, as the file is generated: a missing key, a wrong type, a
    // repeated glyph or a uv outside [0, 1] is an error_domain::parse error with its position and key path
    // ("labels.json:12:5: glyphs[3].uv: ...").
    result<representation::font_metrics> parse_font_metrics(std::string_view json, std::string_view source_name = {});

    // The 2x atlas is chosen above this device pixel ratio
    inline constexpr float high_dpi_threshold = 1.25f;

    // <base>.json, and <base>.png or <base>@2x.png
    std::filesystem::path font_metrics_path(const std::filesystem::path& base);
    std::filesystem::path font_texture_path(const std::filesystem::path& base, float scale);

    // Reads and decodes the atlas at the scale for `device_pixel_ratio`. A missing file is an io not_found error naming
    // it; a texture whose size doesn't match the metrics is an error too.
    result<representation::font_atlas> load_font_atlas(const std::filesystem::path& base, float device_pixel_ratio);
} // namespace avis::visualizer::loading

#endif
