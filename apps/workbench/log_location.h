#ifndef AVIS_WORKBENCH_LOG_LOCATION_H
#define AVIS_WORKBENCH_LOG_LOCATION_H

#include <filesystem>

// The Workbench's log file: workbench.yaml's logging.file, or workbench.log next to the executable
// (configuration::resolve_log_file). main() sets the path before it creates the runtime; the startup error dialog names
// it (12 §7).
namespace workbench_log
{
    // Empty until main() sets it
    inline std::filesystem::path& file_path()
    {
        static std::filesystem::path path;
        return path;
    }
} // namespace workbench_log

#endif
