#ifndef AVIS_WORKBENCH_SIMULATION_LAST_BINDING_H
#define AVIS_WORKBENCH_SIMULATION_LAST_BINDING_H

#include <map>
#include <string>

namespace avis::workbench::simulation
{
    // What was bound last (12 §6.2; workbench.yaml's ui.last_world and ui.last_hosts), by the processes' own ids
    struct last_binding
    {
        std::string world; // empty: none
        std::map<std::string, std::string> hosts; // by the scenario's id

        friend bool operator==(const last_binding&, const last_binding&) = default;
    };
} // namespace avis::workbench::simulation

#endif
