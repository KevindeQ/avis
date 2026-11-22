#ifndef AVIS_LIB_SIMULATION_YAML_LOCATION_H
#define AVIS_LIB_SIMULATION_YAML_LOCATION_H

// Private to the library: yaml-cpp's positions as diagnostics' source locations (docs/tasks/15-scenario.md §15.3)

#include "avis/simulation/diagnostic.h"

#include <yaml-cpp/yaml.h>

#include <string>
#include <string_view>

namespace avis::simulation::detail
{
    // yaml-cpp counts from 0 and uses -1 when it has no position; a source_location counts from 1, with 0 for none
    inline source_location to_source_location(const std::string_view file, const YAML::Mark& mark)
    {
        return source_location{
            .file = std::string{ file },
            .line = mark.line >= 0 ? mark.line + 1 : 0,
            .column = mark.column >= 0 ? mark.column + 1 : 0,
        };
    }
} // namespace avis::simulation::detail

#endif
