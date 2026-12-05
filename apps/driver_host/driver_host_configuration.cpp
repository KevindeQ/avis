#include "driver_host/driver_host_configuration.h"

#include "application/executable.h"
#include "yaml_reading/yaml_reading.h"

#include "avis/network/key_expressions.h"

#include <format>
#include <optional>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        // host_id, tile_cache, debug and watchdog
        std::optional<error> read_driver_host_sections(
            const yaml_reading::reader& reader, const YAML::Node& root, driver_host_configuration& out)
        {
            using yaml_reading::section;

            section top{ reader, root, "" };
            top.read("host_id", out.host_id);
            top.check(
                "host_id",
                network::keys::is_valid_id(out.host_id),
                std::format("expected letters, digits, '_' and '-' only, got '{}'", out.host_id));

            section tile_cache = top.child("tile_cache");
            tile_cache.check_keys({ "path", "size_limit" });
            tile_cache.read("path", out.tile_cache.path);
            tile_cache.check("path", !out.tile_cache.path.empty(), "expected a directory");
            tile_cache.read_byte_size("size_limit", out.tile_cache.size_limit);

            section debug = top.child("debug");
            application::read_debug(debug, out.debug);

            section watchdog = top.child("watchdog");
            watchdog.check_keys({ "hang_dump_after" });
            watchdog.read("hang_dump_after", out.watchdog.hang_dump_after);

#ifdef AVIS_BUILD_TEST_MODELS
            section testing = top.child("testing");
            testing.check_keys({ "observe_delay" });
            testing.read("observe_delay", out.testing.observe_delay);
            return application::first_failure({ &top, &tile_cache, &debug, &watchdog, &testing });
#else
            return application::first_failure({ &top, &tile_cache, &debug, &watchdog });
#endif
        }
    } // namespace

    runtime_configuration driver_host_configuration::default_runtime_configuration()
    {
        return application::default_runtime_configuration(default_io_threads, default_log_file);
    }

    bool operator==(const driver_host_configuration& left, const driver_host_configuration& right)
    {
        return left.host_id == right.host_id && left.zenoh == right.zenoh &&
               application::equal(left.runtime, right.runtime) && left.tile_cache == right.tile_cache &&
               left.debug == right.debug && left.watchdog == right.watchdog && left.testing == right.testing;
    }

    result<driver_host_configuration>
        parse_driver_host_configuration(const std::string_view yaml_text, const std::string_view source_name)
    {
        driver_host_configuration configuration;
        auto common = application::parse_configuration(
            yaml_text,
            source_name,
            driver_host_configuration::default_runtime_configuration(),
            {
                "host_id",
                "zenoh",
                "runtime",
                "logging",
                "tile_cache",
                "debug",
                "watchdog",
#ifdef AVIS_BUILD_TEST_MODELS
                "testing",
#endif
            },
            [&](const yaml_reading::reader& reader, const YAML::Node& root)
            { return read_driver_host_sections(reader, root, configuration); });
        if (!common)
        {
            return std::unexpected{ std::move(common).error() };
        }
        configuration.runtime = std::move(common->runtime);
        configuration.zenoh = std::move(common->zenoh);
        return configuration;
    }

    void resolve_paths(driver_host_configuration& configuration, const std::filesystem::path& base)
    {
        application::resolve_path(configuration.tile_cache.path, base);
        if (configuration.runtime.logging.file)
        {
            application::resolve_path(*configuration.runtime.logging.file, base);
        }
    }

    result<driver_host_configuration> load_driver_host_configuration(const std::filesystem::path& path)
    {
        const auto text = application::read_configuration_file(path);
        if (!text)
        {
            return std::unexpected{ text.error() };
        }
        auto configuration = parse_driver_host_configuration(*text, application::utf8(path));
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

    network::session_configuration effective_session_configuration(const driver_host_configuration& configuration)
    {
        return application::effective_session_configuration(configuration.zenoh, configuration.debug);
    }
} // namespace avis::driver_host
