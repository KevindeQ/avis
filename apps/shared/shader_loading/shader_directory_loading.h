#ifndef AVIS_SHARED_SHADER_LOADING_SHADER_DIRECTORY_LOADING_H
#define AVIS_SHARED_SHADER_LOADING_SHADER_DIRECTORY_LOADING_H

// Loading a shader directory that avis_add_shaders wrote (docs/design/12-workbench.md §10): read its manifest.yaml,
// parse it on a parallel worker (shader_manifest_parser.h), then load every blob into a graphics::shader_library
// with its hash checked. The applications own where their shaders come from (D-73): the Workbench loads the
// renderer's directory with it, the World its own (05 §12).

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
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::shader_loading
{
    // The manifest's file name inside a shader directory
    inline constexpr std::string_view shader_manifest_file_name = "manifest.yaml";

    namespace detail
    {
        // Names the directory in a failed manifest read. A missing manifest suggests a missing deployment, so its
        // message adds `deployment_hint` ("was the World built and deployed with its shaders?"). Keeps the IO domain
        // and code.
        error manifest_read_error(error failure, const std::filesystem::path& directory, std::string_view hint);

        // parse_shader_manifest over the file's bytes; throws avis::runtime_error with the parse error, which
        // into_internal_error turns back into it
        graphics::shader_manifest
            parse_manifest_or_throw(std::span<const std::byte> bytes, const std::filesystem::path& manifest_path);
    } // namespace detail

    // Loads the shader library in `directory`: reads manifest.yaml through `context`, parses it on a parallel worker,
    // then graphics::load_shader_library reads every blob and checks its hash. Completes with the library, or with the
    // first error:
    // - the IO error of the manifest read, naming the directory ("manifest.yaml not found in <directory>; <hint>
    //   (...)");
    // - the parse error, with the manifest's path, line, column and key path;
    // - load_shader_library's errors (a missing blob, a hash mismatch, a duplicate id).
    inline auto load_shader_directory(
        io::io_context& context, const std::filesystem::path& directory, const std::string_view deployment_hint)
    {
        // Every capture copies: the operands of | aren't sequenced, so a lambda that moved from a variable could be
        // created before one that copies it
        const std::filesystem::path manifest_path = directory / shader_manifest_file_name;
        auto sender =
            io::read_file(context, manifest_path) |
            stdexec::let_error(
                [directory, hint = std::string{ deployment_hint }](error failure) noexcept
                { return stdexec::just_error(detail::manifest_read_error(std::move(failure), directory, hint)); }) |
            stdexec::continues_on(stdexec::get_parallel_scheduler()) |
            stdexec::then([manifest_path](const std::vector<std::byte>& bytes)
                          { return detail::parse_manifest_or_throw(bytes, manifest_path); }) |
            stdexec::let_value([&context, directory](graphics::shader_manifest& manifest)
                               { return graphics::load_shader_library(context, std::move(manifest), directory); }) |
            threading::into_internal_error();
        static_assert(sender_of<decltype(sender), graphics::shader_library>);
        return sender;
    }

    // load_shader_directory, waited for on the calling thread (allowed at startup), with "<step>: " in front of a
    // failure's message
    result<graphics::shader_library> load_shader_directory_now(
        io::io_context& context,
        const std::filesystem::path& directory,
        std::string_view deployment_hint,
        std::string_view step);
} // namespace avis::shader_loading

#endif
