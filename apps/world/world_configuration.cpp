#include "world/world_configuration.h"

#include "application/executable.h"
#include "yaml_reading/yaml_reading.h"

#include "avis/network/key_expressions.h"

#include <format>
#include <optional>
#include <utility>

namespace avis::world
{
    namespace
    {
        using yaml_reading::section;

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
            application::read_debug(debug, out.debug);

            return application::first_failure({ &top, &worlds, &datasets, &lockstep, &store, &gpu, &debug });
        }
    } // namespace

    runtime_configuration world_configuration::default_runtime_configuration()
    {
        return application::default_runtime_configuration(default_io_threads, default_log_file);
    }

    bool operator==(const world_configuration& left, const world_configuration& right)
    {
        return left.world_id == right.world_id && left.world_roots == right.world_roots &&
               left.dataset_roots == right.dataset_roots && left.zenoh == right.zenoh &&
               left.lockstep == right.lockstep && left.world_store == right.world_store && left.gpu == right.gpu &&
               application::equal(left.runtime, right.runtime) && left.debug == right.debug;
    }

    result<world_configuration>
        parse_world_configuration(const std::string_view yaml_text, const std::string_view source_name)
    {
        world_configuration configuration;
        auto common = application::parse_configuration(
            yaml_text,
            source_name,
            world_configuration::default_runtime_configuration(),
            { "world_id",
              "worlds",
              "datasets",
              "zenoh",
              "lockstep",
              "world_store",
              "gpu",
              "runtime",
              "logging",
              "debug" },
            [&](const yaml_reading::reader& reader, const YAML::Node& root)
            { return read_world_sections(reader, root, configuration); });
        if (!common)
        {
            return std::unexpected{ std::move(common).error() };
        }
        configuration.runtime = std::move(common->runtime);
        configuration.zenoh = std::move(common->zenoh);
        return configuration;
    }

    void resolve_paths(world_configuration& configuration, const std::filesystem::path& base)
    {
        for (std::filesystem::path& root : configuration.world_roots)
        {
            application::resolve_path(root, base);
        }
        for (std::filesystem::path& root : configuration.dataset_roots)
        {
            application::resolve_path(root, base);
        }
        if (configuration.runtime.logging.file)
        {
            application::resolve_path(*configuration.runtime.logging.file, base);
        }
    }

    result<world_configuration> load_world_configuration(const std::filesystem::path& path)
    {
        const auto text = application::read_configuration_file(path);
        if (!text)
        {
            return std::unexpected{ text.error() };
        }
        auto configuration = parse_world_configuration(*text, application::utf8(path));
        if (configuration)
        {
            resolve_paths(*configuration, std::filesystem::absolute(path).parent_path());
        }
        return configuration;
    }

    std::filesystem::path default_configuration_path(const std::filesystem::path& executable_directory)
    {
        return executable_directory / default_configuration_file_name;
    }

    network::session_configuration effective_session_configuration(const world_configuration& configuration)
    {
        return application::effective_session_configuration(configuration.zenoh, configuration.debug);
    }
} // namespace avis::world
