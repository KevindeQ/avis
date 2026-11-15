#ifndef AVIS_VISUALIZER_SHADERS_RENDERER_SHADER_LOADING_H
#define AVIS_VISUALIZER_SHADERS_RENDERER_SHADER_LOADING_H

// The startup load of the renderer's shaders (docs/design/12a-visualizer-shader-manifest.md §5, 12 §10.3): reads the
// build's manifest.yaml, parses it on a parallel worker (shader_manifest_parser.h) and loads the library. The
// Visualizer parses the manifest itself (D-73); the renderer only takes the loaded library (render_system::create).

#include "avis/error.h"
#include "avis/graphics/shader_library.h"
#include "avis/graphics/shader_loading.h"
#include "avis/graphics/shader_manifest.h"
#include "avis/io/file_operations.h"
#include "avis/runtime.h"
#include "avis/sender_of.h"
#include "avis/threading/parallel_helpers.h"

#include <stdexec/execution.hpp>

#include <cstddef>
#include <filesystem>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::visualizer::shaders
{
    // The manifest's file name inside the shader directory
    inline constexpr std::string_view shader_manifest_file_name = "manifest.yaml";

    // The prefix load_renderer_shaders_now gives a failure, which the startup error's dialog names as such (12 §7)
    inline constexpr std::string_view shader_loading_step = "the renderer's shaders could not be loaded";

    namespace detail
    {
        // Names the directory in a failed manifest read: a missing manifest suggests a missing deployment (12a §5).
        // Keeps the IO domain and code.
        error manifest_read_error(error failure, const std::filesystem::path& directory);

        // parse_shader_manifest over the file's bytes; throws avis::runtime_error with the parse error, which
        // into_internal_error turns back into it
        graphics::shader_manifest
            parse_manifest_or_throw(std::span<const std::byte> bytes, const std::filesystem::path& manifest_path);
    } // namespace detail

    // Loads the renderer's shader library from `directory` (12a §5): reads manifest.yaml through `context`, parses it
    // on a parallel worker, then graphics::load_shader_library reads every blob and checks its hash. Completes with
    // the library, or with the first error:
    // - the IO error of the manifest read, naming the directory ("manifest.yaml not found in <directory>; ...");
    // - the parse error, with the manifest's path, line, column and key path;
    // - load_shader_library's errors (a missing blob, a hash mismatch, a duplicate id).
    inline auto load_renderer_shaders(io::io_context& context, const std::filesystem::path& directory)
    {
        // Every capture copies: the operands of | aren't sequenced, so a lambda that moved from a variable could be
        // created before one that copies it
        const std::filesystem::path manifest_path = directory / shader_manifest_file_name;
        auto sender =
            io::read_file(context, manifest_path) |
            stdexec::let_error(
                [directory](error failure) noexcept
                { return stdexec::just_error(detail::manifest_read_error(std::move(failure), directory)); }) |
            stdexec::continues_on(stdexec::get_parallel_scheduler()) |
            stdexec::then([manifest_path](const std::vector<std::byte>& bytes)
                          { return detail::parse_manifest_or_throw(bytes, manifest_path); }) |
            stdexec::let_value([&context, directory](graphics::shader_manifest& manifest)
                               { return graphics::load_shader_library(context, std::move(manifest), directory); }) |
            threading::into_internal_error();
        static_assert(sender_of<decltype(sender), graphics::shader_library>);
        return sender;
    }

    // The same through the runtime's IO context
    inline auto load_renderer_shaders(const std::filesystem::path& directory)
    {
        return load_renderer_shaders(avis::runtime::io_context(), directory);
    }

    // load_renderer_shaders, waited for on the calling thread (allowed at startup, 12 §10.3), with shader_loading_step
    // in front of a failure's message
    result<graphics::shader_library> load_renderer_shaders_now(const std::filesystem::path& directory);
} // namespace avis::visualizer::shaders

#endif
