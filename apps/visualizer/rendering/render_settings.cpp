#include "rendering/render_settings.h"

namespace avis::visualizer::rendering
{
    std::string_view to_string(const exposure_mode mode) noexcept
    {
        return mode == exposure_mode::manual ? "manual" : "auto";
    }

    std::string_view to_string(const tonemap_operator value) noexcept
    {
        return value == tonemap_operator::agx ? "agx" : "aces";
    }
} // namespace avis::visualizer::rendering
