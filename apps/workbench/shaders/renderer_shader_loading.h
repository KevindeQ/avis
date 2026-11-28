#ifndef AVIS_WORKBENCH_SHADERS_RENDERER_SHADER_LOADING_H
#define AVIS_WORKBENCH_SHADERS_RENDERER_SHADER_LOADING_H

// The startup load of the renderer's shaders (docs/design/12a-workbench-shader-manifest.md §5, 12 §10.3), through
// AVIS_SHADER_LOADING's load_shader_directory: reads the build's manifest.yaml, parses it on a parallel worker and
// loads the library. The Workbench parses the manifest itself (D-73); the renderer only takes the loaded library
// (render_system::create).

#include "shader_loading/shader_directory_loading.h"

#include "avis/error.h"
#include "avis/graphics/shader_library.h"
#include "avis/io/io_context.h"
#include "avis/runtime.h"

#include <filesystem>
#include <string_view>

namespace avis::workbench::shaders
{
    // The prefix load_renderer_shaders_now gives a failure, which the startup error's dialog names as such (12 §7)
    inline constexpr std::string_view shader_loading_step = "the renderer's shaders could not be loaded";

    // What a missing manifest suggests (12a §5)
    inline constexpr std::string_view deployment_hint = "was the Workbench built and deployed with its shaders?";

    // Loads the renderer's shader library from `directory` (12a §5) with shader_loading::load_shader_directory.
    // Completes with the library, or with the first error:
    // - the IO error of the manifest read, naming the directory ("manifest.yaml not found in <directory>; ...");
    // - the parse error, with the manifest's path, line, column and key path;
    // - load_shader_library's errors (a missing blob, a hash mismatch, a duplicate id).
    inline auto load_renderer_shaders(io::io_context& context, const std::filesystem::path& directory)
    {
        return shader_loading::load_shader_directory(context, directory, deployment_hint);
    }

    // The same through the runtime's IO context
    inline auto load_renderer_shaders(const std::filesystem::path& directory)
    {
        return load_renderer_shaders(avis::runtime::io_context(), directory);
    }

    // load_renderer_shaders, waited for on the calling thread (allowed at startup, 12 §10.3), with shader_loading_step
    // in front of a failure's message
    result<graphics::shader_library> load_renderer_shaders_now(const std::filesystem::path& directory);
} // namespace avis::workbench::shaders

#endif
