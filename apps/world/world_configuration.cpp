#include "world/world_configuration.h"

#include "yaml_reading/yaml_reading.h"

#include "avis/io/error.h"
#include "avis/network/key_expressions.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>

namespace avis::world
{
    namespace
    {
        using yaml_reading::is_given;
        using yaml_reading::section;

        // The top-level keys world.yaml may have
        constexpr std::array<std::string_view, 10> known_sections{
            "world_id", "worlds", "datasets", "zenoh", "lockstep", "world_store", "gpu", "runtime", "logging", "debug",
        };

        // "<source>:" in front of an error that has only "<line>:<column>:", so every error names the file
        error with_source(error failure, const std::string_view source_name)
        {
            if (!source_name.empty())
            {
                failure.message = std::format("{}:{}", source_name, failure.message);
            }
            return failure;
        }

        std::string utf8(const std::filesystem::path& path)
        {
            const std::u8string text = path.generic_u8string();
            return std::string{ reinterpret_cast<const char*>(text.data()), text.size() };
        }

        bool equal(const runtime_configuration& left, const runtime_configuration& right)
        {
            return left.logging.default_level == right.logging.default_level &&
                   left.logging.levels == right.logging.levels && left.logging.file == right.logging.file &&
                   left.logging.console == right.logging.console &&
                   left.logging.debugger_output == right.logging.debugger_output &&
                   left.thread_pool.capacity == right.thread_pool.capacity &&
                   left.thread_pool.join_warning == right.thread_pool.join_warning &&
                   left.io.threads == right.io.threads && left.io.shutdown_timeout == right.io.shutdown_timeout &&
                   left.parallel.workers == right.parallel.workers &&
                   left.application_threads == right.application_threads;
        }

        bool given_at(const YAML::Node& root, const std::string_view section_name, const std::string_view key)
        {
            const YAML::Node node = root[std::string{ section_name }];
            return is_given(node) && node.IsMap() && is_given(node[std::string{ key }]);
        }

        // runtime_configuration::parse gives the library's defaults; the World's differ where the file is silent
        void apply_runtime_defaults(const YAML::Node& root, runtime_configuration& runtime)
        {
            const runtime_configuration defaults = world_configuration::default_runtime_configuration();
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

        // world_id, worlds, datasets, lockstep, world_store, gpu and debug
        std::optional<error>
            read_world_sections(const yaml_reading::reader& reader, const YAML::Node& root, world_configuration& out)
        {
            section top{ reader, root, "" };
            top.read("world_id", out.world_id);
            top.check(
                "world_id",
                network::keys::is_valid_id(out.world_id),
                std::format("expected letters, digits, '_' and '-' only, got '{}'", out.world_id));

            section worlds = top.child("worlds");
            worlds.check_keys({ "roots" });
            worlds.read("roots", out.world_roots);

            section datasets = top.child("datasets");
            datasets.check_keys({ "roots" });
            datasets.read("roots", out.dataset_roots);

            section lockstep = top.child("lockstep");
            lockstep.check_keys({ "host_communication_timeout", "long_step_notice" });
            lockstep.read("host_communication_timeout", out.lockstep.host_communication_timeout);
            lockstep.read("long_step_notice", out.lockstep.long_step_notice);

            section store = top.child("world_store");
            store.check_keys({ "memory_budget", "prefetch_horizon" });
            store.read_byte_size("memory_budget", out.world_store.memory_budget);
            store.read("prefetch_horizon", out.world_store.prefetch_horizon);

            section gpu = top.child("gpu");
            gpu.check_keys({ "adapter" });
            gpu.read("adapter", out.gpu.adapter);
            gpu.check("adapter", !out.gpu.adapter.empty(), "expected auto, an adapter's LUID or a part of its name");

            section debug = top.child("debug");
            debug.check_keys({ "enabled", "zenoh_lease" });
            debug.read("enabled", out.debug.enabled);
            debug.read("zenoh_lease", out.debug.zenoh_lease);

            // Each section keeps its own failure (a child starts with its parent's); the first in reading order wins
            std::optional<error> first;
            for (section* part : { &top, &worlds, &datasets, &lockstep, &store, &gpu, &debug })
            {
                if (auto failure = part->take_failure(); failure && !first)
                {
                    first = std::move(*failure);
                }
            }
            return first;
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

    network::session_configuration world_configuration::default_session_configuration()
    {
        network::session_configuration zenoh;
        zenoh.scouting.autoconnect = std::vector<std::string>{};
        return zenoh;
    }

    runtime_configuration world_configuration::default_runtime_configuration()
    {
        runtime_configuration runtime;
        runtime.io.threads = default_io_threads;
        runtime.logging.console = true;
        runtime.logging.file = std::filesystem::path{ default_log_file };
        return runtime;
    }

    bool operator==(const world_configuration& left, const world_configuration& right)
    {
        return left.world_id == right.world_id && left.world_roots == right.world_roots &&
               left.dataset_roots == right.dataset_roots && left.zenoh == right.zenoh &&
               left.lockstep == right.lockstep && left.world_store == right.world_store && left.gpu == right.gpu &&
               equal(left.runtime, right.runtime) && left.debug == right.debug;
    }

    result<world_configuration>
        parse_world_configuration(const std::string_view yaml_text, const std::string_view source_name)
    {
        world_configuration configuration;

        // runtime and logging, with the library's parser (14 §3); it also rejects text that isn't YAML or a mapping
        auto runtime = runtime_configuration::parse(yaml_text);
        if (!runtime)
        {
            return std::unexpected{ with_source(std::move(runtime).error(), source_name) };
        }
        configuration.runtime = std::move(*runtime);

        auto zenoh = network::parse_session_configuration(yaml_text);
        if (!zenoh)
        {
            return std::unexpected{ with_source(std::move(zenoh).error(), source_name) };
        }
        configuration.zenoh = std::move(*zenoh);
        if (!configuration.zenoh.scouting.autoconnect)
        {
            configuration.zenoh.scouting.autoconnect = std::vector<std::string>{};
        }

        const yaml_reading::reader reader;
        try
        {
            const YAML::Node root = YAML::Load(std::string{ yaml_text });
            if (!root.IsMap())
            {
                // Empty: runtime_configuration::parse has rejected anything else
                configuration.runtime = world_configuration::default_runtime_configuration();
                return configuration;
            }
            apply_runtime_defaults(root, configuration.runtime);

            for (const auto& entry : root)
            {
                if (!entry.first.IsScalar())
                {
                    return std::unexpected{
                        with_source(reader.error_at(entry.first, "", "expected a section name"), source_name),
                    };
                }
                if (std::ranges::find(known_sections, std::string_view{ entry.first.Scalar() }) == known_sections.end())
                {
                    return std::unexpected{
                        with_source(reader.error_at(entry.first, entry.first.Scalar(), "unknown key"), source_name),
                    };
                }
            }

            if (auto failure = read_world_sections(reader, root, configuration))
            {
                return std::unexpected{ with_source(std::move(*failure), source_name) };
            }
        }
        catch (const YAML::Exception& exception)
        {
            return std::unexpected{ with_source(reader.error_at(exception.mark, "", exception.msg), source_name) };
        }
        return configuration;
    }

    void resolve_paths(world_configuration& configuration, const std::filesystem::path& base)
    {
        const auto resolve = [&](std::filesystem::path& path)
        {
            if (!path.empty() && path.is_relative())
            {
                path = (base / path).lexically_normal();
            }
        };
        for (std::filesystem::path& root : configuration.world_roots)
        {
            resolve(root);
        }
        for (std::filesystem::path& root : configuration.dataset_roots)
        {
            resolve(root);
        }
        if (configuration.runtime.logging.file)
        {
            resolve(*configuration.runtime.logging.file);
        }
    }

    result<world_configuration> load_world_configuration(const std::filesystem::path& path)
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
        const std::string text{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
        if (file.bad())
        {
            return std::unexpected{ io_failure(
                std::make_error_code(std::errc::io_error), "couldn't read the configuration", path) };
        }

        auto configuration = parse_world_configuration(text, utf8(path));
        if (!configuration)
        {
            return configuration;
        }
        resolve_paths(*configuration, std::filesystem::absolute(path).parent_path());
        return configuration;
    }

    std::filesystem::path default_configuration_path(const std::filesystem::path& executable_directory)
    {
        return executable_directory / default_configuration_file_name;
    }

    network::session_configuration effective_session_configuration(const world_configuration& configuration)
    {
        network::session_configuration zenoh = configuration.zenoh;
        if (configuration.debug.enabled)
        {
            zenoh.lease = configuration.debug.zenoh_lease;
        }
        return zenoh;
    }
} // namespace avis::world
