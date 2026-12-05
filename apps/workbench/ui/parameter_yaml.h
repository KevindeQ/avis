#ifndef AVIS_WORKBENCH_UI_PARAMETER_YAML_H
#define AVIS_WORKBENCH_UI_PARAMETER_YAML_H

// A parameter block's values by dotted path (docs/design/05a-driver-host.md §4), for the run editor's parameter forms
// (12 §6.1): what a field shows, and the block with one field changed. Blocks are YAML text, as run_files keeps them.

#include "avis/error.h"

#include <string>
#include <string_view>

namespace avis::workbench::ui
{
    // The value at path ("pid.kp") in flow style ("0.5", "[1, 2, 3]"); empty when the block has none there or doesn't
    // parse
    std::string parameter_value_at(std::string_view block, std::string_view path);

    // The block with the value at path replaced by value_yaml (a scalar or a flow list), creating the maps on the way,
    // or removed when value_yaml is empty (the field takes its default). The block is written in block style; an empty
    // result means no parameters. Fails with error_domain::parse when the block or the value doesn't parse, or a part
    // of the path isn't a map.
    result<std::string> set_parameter_value(std::string_view block, std::string_view path, std::string_view value_yaml);
} // namespace avis::workbench::ui

#endif
