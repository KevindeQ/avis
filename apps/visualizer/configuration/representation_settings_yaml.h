#ifndef AVIS_VISUALIZER_CONFIGURATION_REPRESENTATION_SETTINGS_YAML_H
#define AVIS_VISUALIZER_CONFIGURATION_REPRESENTATION_SETTINGS_YAML_H

// The `representation` section of visualizer.yaml (docs/design/12-visualizer.md §9), read into and written from
// representation::representation_settings, and the category lists the `ui` section reuses

#include "representation/representation_settings.h"

#include "avis/error.h"
#include "avis/scene/types.h"

#include <yaml-cpp/yaml.h>

#include <string_view>
#include <vector>

namespace avis::visualizer::yaml_reading
{
    class section;
} // namespace avis::visualizer::yaml_reading

namespace avis::visualizer::configuration
{
    // Parses the `representation` section. A missing or null section, and every missing key, keeps the default of
    // 12 §9; `labels.templates` and `trails` merge per category, and `stale.categories` replaces the list. Unknown keys
    // are ignored, but unknown category names are errors. Errors are error_domain::parse and name the position and the
    // key path ("4:22: representation.labels.maximum_count: expected an unsigned integer, got '-1'"). Pure: safe on
    // any thread.
    result<representation::representation_settings> parse_representation_settings(const YAML::Node& section);

    // The `representation` section with every key, for writing visualizer.yaml; parse_representation_settings reads it
    // back unchanged
    YAML::Node to_yaml(const representation::representation_settings& settings);

    // A sequence of distinct entity category names, every category but helper, replacing `target`: "[vehicle,
    // object]". A failure (an unknown or repeated name) goes to `parent`, naming the element's key path.
    void read_category_list(
        yaml_reading::section& parent, std::string_view key, std::vector<scene::entity_category>& target);

    // The same list as a flow sequence, for writing
    YAML::Node category_list_to_yaml(const std::vector<scene::entity_category>& categories);
} // namespace avis::visualizer::configuration

#endif
