#include "representation/representation_settings.h"

namespace avis::visualizer::representation
{
    namespace
    {
        constexpr std::size_t index_of(const scene::entity_category category)
        {
            return static_cast<std::size_t>(category);
        }
    } // namespace

    per_category<std::string> label_settings::make_default_templates()
    {
        per_category<std::string> templates;
        templates[index_of(scene::entity_category::vehicle)] = "{name}";
        templates[index_of(scene::entity_category::object)] = "{name} · {property:perception.speed:.1f}";
        return templates;
    }

    per_category<trail_category_settings> representation_settings::make_default_trails()
    {
        per_category<trail_category_settings> trails;
        trails[index_of(scene::entity_category::vehicle)] = { .duration_seconds = 30.0f, .minimum_spacing = 0.25f };
        return trails;
    }
} // namespace avis::visualizer::representation
