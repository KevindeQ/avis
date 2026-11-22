#ifndef AVIS_SIMULATION_YAML_BLOCK_H
#define AVIS_SIMULATION_YAML_BLOCK_H

// Private to lib/avis/simulation: free-form YAML blocks (parameter blocks, a camera's calibration) in block style, so
// the text the loader keeps is the text canonical saving writes (docs/tasks/15-scenario.md §15.6)

#include <yaml-cpp/yaml.h>

#include <string>

namespace avis::simulation::detail
{
    // Every map and list of node (recursively) in block style
    inline void to_block_style(YAML::Node node)
    {
        if (node.IsMap())
        {
            node.SetStyle(YAML::EmitterStyle::Block);
            for (auto entry : node)
            {
                to_block_style(entry.second);
            }
        }
        else if (node.IsSequence())
        {
            node.SetStyle(YAML::EmitterStyle::Block);
            for (auto element : node)
            {
                to_block_style(element);
            }
        }
    }

    // A copy of node in block style, as text
    inline std::string emit_block(const YAML::Node& node)
    {
        YAML::Node copy = YAML::Clone(node);
        to_block_style(copy);
        YAML::Emitter out;
        out.SetIndent(2);
        out << copy;
        return out.c_str();
    }
} // namespace avis::simulation::detail

#endif
