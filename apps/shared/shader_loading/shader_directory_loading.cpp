#include "shader_loading/shader_directory_loading.h"

#include "shader_loading/shader_manifest_parser.h"

#include "avis/io/error.h"

#include <format>
#include <string>

namespace avis::shader_loading
{
    namespace detail
    {
        error manifest_read_error(error failure, const std::filesystem::path& directory, const std::string_view hint)
        {
            const std::u8string directory_text = directory.generic_u8string();
            const std::string_view directory_name{ reinterpret_cast<const char*>(directory_text.data()),
                                                   directory_text.size() };
            if (io::is_error(failure, io::error_kind::not_found))
            {
                failure.message = std::format(
                    "{} not found in {}; {} ({})", shader_manifest_file_name, directory_name, hint, failure.message);
            }
            else
            {
                failure.message =
                    std::format("couldn't read the shader manifest in {}: {}", directory_name, failure.message);
            }
            return failure;
        }

        graphics::shader_manifest
            parse_manifest_or_throw(const std::span<const std::byte> bytes, const std::filesystem::path& manifest_path)
        {
            const std::string_view text{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
            const std::u8string source_name = manifest_path.generic_u8string();
            auto manifest = parse_shader_manifest(
                text, std::string_view{ reinterpret_cast<const char*>(source_name.data()), source_name.size() });
            if (!manifest)
            {
                throw avis::runtime_error{ std::move(manifest).error() };
            }
            return std::move(*manifest);
        }
    } // namespace detail

    result<graphics::shader_library> load_shader_directory_now(
        io::io_context& context,
        const std::filesystem::path& directory,
        const std::string_view deployment_hint,
        const std::string_view step)
    {
        auto library = threading::sync_wait_result(load_shader_directory(context, directory, deployment_hint));
        if (!library)
        {
            error failure = std::move(library).error();
            failure.message = std::format("{}: {}", step, failure.message);
            return std::unexpected{ std::move(failure) };
        }
        return library;
    }
} // namespace avis::shader_loading
