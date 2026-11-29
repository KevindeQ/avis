#include "application/configuration.h"

#include "application/executable.h"

#include "avis/io/error.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>
#include <vector>

namespace avis::application
{
    namespace
    {
        using yaml_reading::is_given;

        // "<source>:" in front of an error that has only "<line>:<column>:", so every error names the file
        error with_source(error failure, const std::string_view source_name)
        {
            if (!source_name.empty())
            {
                failure.message = std::format("{}:{}", source_name, failure.message);
            }
            return failure;
        }

        bool given_at(const YAML::Node& root, const std::string_view section_name, const std::string_view key)
        {
            const YAML::Node node = root[std::string{ section_name }];
            return is_given(node) && node.IsMap() && is_given(node[std::string{ key }]);
        }

        // runtime_configuration::parse gives the library's defaults; the application's differ where the file is silent
        void apply_runtime_defaults(
            const YAML::Node& root, const runtime_configuration& defaults, runtime_configuration& runtime)
        {
            if (!given_at(root, "runtime", "io_threads"))
            {
                runtime.io.threads = defaults.io.threads;
            }
            if (!given_at(root, "logging", "console"))
            {
                runtime.logging.console = defaults.logging.console;
            }
            if (!given_at(root, "logging", "file"))
            {
                runtime.logging.file = defaults.logging.file;
            }
        }

        error io_failure(const std::error_code& code, const std::string_view what, const std::filesystem::path& path)
        {
            io::error_kind kind = io::error_kind::system_error;
            if (code == std::errc::no_such_file_or_directory)
            {
                kind = io::error_kind::not_found;
            }
            else if (code == std::errc::permission_denied)
            {
                kind = io::error_kind::permission_denied;
            }
            return io::make_error(kind, std::format("{} {}: {}", what, utf8(path), code.message()));
        }
    } // namespace

    network::session_configuration default_session_configuration()
    {
        network::session_configuration zenoh;
        zenoh.scouting.autoconnect = std::vector<std::string>{};
        return zenoh;
    }

    runtime_configuration
        default_runtime_configuration(const std::size_t io_threads, const std::filesystem::path& log_file)
    {
        runtime_configuration runtime;
        runtime.io.threads = io_threads;
        runtime.logging.console = true;
        runtime.logging.file = log_file;
        return runtime;
    }

    bool equal(const runtime_configuration& left, const runtime_configuration& right)
    {
        return left.logging.default_level == right.logging.default_level &&
               left.logging.levels == right.logging.levels && left.logging.file == right.logging.file &&
               left.logging.console == right.logging.console &&
               left.logging.debugger_output == right.logging.debugger_output &&
               left.thread_pool.capacity == right.thread_pool.capacity &&
               left.thread_pool.join_warning == right.thread_pool.join_warning && left.io.threads == right.io.threads &&
               left.io.shutdown_timeout == right.io.shutdown_timeout &&
               left.parallel.workers == right.parallel.workers && left.application_threads == right.application_threads;
    }

    result<common_sections> parse_configuration(
        const std::string_view yaml_text,
        const std::string_view source_name,
        const runtime_configuration& runtime_defaults,
        const std::initializer_list<std::string_view> known_keys,
        const std::function<std::optional<error>(const yaml_reading::reader&, const YAML::Node&)>& read_sections)
    {
        common_sections common;

        // runtime and logging, with the library's parser (14 §3); it also rejects text that isn't YAML or a mapping
        auto runtime = runtime_configuration::parse(yaml_text);
        if (!runtime)
        {
            return std::unexpected{ with_source(std::move(runtime).error(), source_name) };
        }
        common.runtime = std::move(*runtime);

        auto zenoh = network::parse_session_configuration(yaml_text);
        if (!zenoh)
        {
            return std::unexpected{ with_source(std::move(zenoh).error(), source_name) };
        }
        common.zenoh = std::move(*zenoh);
        if (!common.zenoh.scouting.autoconnect)
        {
            common.zenoh.scouting.autoconnect = std::vector<std::string>{};
        }

        const yaml_reading::reader reader;
        try
        {
            const YAML::Node root = YAML::Load(std::string{ yaml_text });
            if (!root.IsMap())
            {
                // Empty: runtime_configuration::parse has rejected anything else
                common.runtime = runtime_defaults;
                return common;
            }
            apply_runtime_defaults(root, runtime_defaults, common.runtime);

            for (const auto& entry : root)
            {
                if (!entry.first.IsScalar())
                {
                    return std::unexpected{
                        with_source(reader.error_at(entry.first, "", "expected a section name"), source_name),
                    };
                }
                if (std::ranges::find(known_keys, std::string_view{ entry.first.Scalar() }) == known_keys.end())
                {
                    return std::unexpected{
                        with_source(reader.error_at(entry.first, entry.first.Scalar(), "unknown key"), source_name),
                    };
                }
            }

            if (auto failure = read_sections(reader, root))
            {
                return std::unexpected{ with_source(std::move(*failure), source_name) };
            }
        }
        catch (const YAML::Exception& exception)
        {
            return std::unexpected{ with_source(reader.error_at(exception.mark, "", exception.msg), source_name) };
        }
        return common;
    }

    void read_debug(yaml_reading::section& section, debug_settings& out)
    {
        section.check_keys({ "enabled", "zenoh_lease" });
        section.read("enabled", out.enabled);
        section.read("zenoh_lease", out.zenoh_lease);
    }

    std::optional<error> first_failure(const std::initializer_list<yaml_reading::section*> sections)
    {
        // Each section keeps its own failure (a child starts with its parent's)
        for (yaml_reading::section* const section : sections)
        {
            if (auto failure = section->take_failure())
            {
                return failure;
            }
        }
        return std::nullopt;
    }

    void resolve_path(std::filesystem::path& path, const std::filesystem::path& base)
    {
        if (!path.empty() && path.is_relative())
        {
            path = (base / path).lexically_normal();
        }
    }

    result<std::string> read_configuration_file(const std::filesystem::path& path)
    {
        std::error_code status;
        if (!std::filesystem::is_regular_file(path, status))
        {
            return std::unexpected{ io_failure(
                status ? status : std::make_error_code(std::errc::no_such_file_or_directory),
                "no configuration file at",
                path) };
        }
        std::ifstream file{ path, std::ios::binary };
        if (!file)
        {
            return std::unexpected{ io_failure(
                std::make_error_code(std::errc::permission_denied), "couldn't open the configuration", path) };
        }
        std::string text{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
        if (file.bad())
        {
            return std::unexpected{ io_failure(
                std::make_error_code(std::errc::io_error), "couldn't read the configuration", path) };
        }
        return text;
    }

    network::session_configuration
        effective_session_configuration(network::session_configuration zenoh, const debug_settings& debug)
    {
        if (debug.enabled)
        {
            zenoh.lease = debug.zenoh_lease;
        }
        return zenoh;
    }
} // namespace avis::application
