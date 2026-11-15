#include "rendering/renderer_shaders.h"

namespace avis::visualizer::rendering
{
    std::filesystem::path
        resolve_shader_directory(const render_settings& settings, const std::filesystem::path& executable_directory)
    {
        if (settings.shader_directory.empty())
        {
            return (executable_directory / default_shader_subdirectory).lexically_normal();
        }
        if (settings.shader_directory.is_absolute())
        {
            return settings.shader_directory.lexically_normal();
        }
        return (executable_directory / settings.shader_directory).lexically_normal();
    }
} // namespace avis::visualizer::rendering
