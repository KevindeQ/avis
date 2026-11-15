#ifndef AVIS_VISUALIZER_CONFIGURATION_RENDER_SETTINGS_YAML_H
#define AVIS_VISUALIZER_CONFIGURATION_RENDER_SETTINGS_YAML_H

// The `render` section of visualizer.yaml (docs/design/11-renderer.md §14), read into and written from
// rendering::render_settings

#include "rendering/render_settings.h"

#include "avis/error.h"

#include <yaml-cpp/yaml.h>

namespace avis::visualizer::configuration
{
    // Parses the `render` section. A missing or null section, and every missing key, keeps the default of 11 §14;
    // unknown keys are ignored, as runtime_configuration::parse does. Errors are error_domain::parse and name the
    // position and the key path ("12:16: render.shadows.cascades: expected 1 to 4, got 6"). Pure: safe on any thread.
    result<rendering::render_settings> parse_render_settings(const YAML::Node& section);

    // The `render` section with every key, for writing visualizer.yaml; parse_render_settings reads it back unchanged
    YAML::Node to_yaml(const rendering::render_settings& settings);
} // namespace avis::visualizer::configuration

#endif
