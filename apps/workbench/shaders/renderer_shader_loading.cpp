#include "shaders/renderer_shader_loading.h"

namespace avis::workbench::shaders
{
    result<graphics::shader_library> load_renderer_shaders_now(const std::filesystem::path& directory)
    {
        return shader_loading::load_shader_directory_now(
            avis::runtime::io_context(), directory, deployment_hint, shader_loading_step);
    }
} // namespace avis::workbench::shaders
