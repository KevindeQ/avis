#include "representation/font_atlas.h"

namespace avis::visualizer::representation
{
    const glyph_metrics* font_metrics::find(const char32_t codepoint) const noexcept
    {
        const auto found = glyphs.find(codepoint);
        return found != glyphs.end() ? &found->second : nullptr;
    }

    float font_metrics::kerning(const char32_t left, const char32_t right) const noexcept
    {
        const auto found = kerning_pairs.find(kerning_pair_key(left, right));
        return found != kerning_pairs.end() ? found->second : 0.0f;
    }
} // namespace avis::visualizer::representation
