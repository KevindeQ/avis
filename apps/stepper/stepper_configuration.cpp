#include "stepper/stepper_configuration.h"

#include "application/configuration.h"
#include "application/executable.h"
#include "yaml_reading/yaml_reading.h"

#include <optional>
#include <utility>

namespace avis::stepper
{
    runtime_configuration stepper_configuration::default_runtime_configuration()
    {
        runtime_configuration runtime;
        runtime.io.threads = 1;
        runtime.logging.console = true;
        return runtime;
    }

    result<stepper_configuration>
        parse_stepper_configuration(const std::string_view yaml_text, const std::string_view source_name)
    {
        stepper_configuration configuration;
        bool has_zenoh = false;
        auto common = application::parse_configuration(
            yaml_text,
            source_name,
            stepper_configuration::default_runtime_configuration(),
            { "zenoh", "runtime", "logging", "lockstep" },
            [&](const yaml_reading::reader& reader, const YAML::Node& root) -> std::optional<error>
            {
                using yaml_reading::section;
                has_zenoh = static_cast<bool>(root["zenoh"]);
                section top{ reader, root, "" };
                section lockstep = top.child("lockstep");
                lockstep.check_keys({ "communication_timeout", "bind_timeout", "unload_timeout" });
                lockstep.read("communication_timeout", configuration.lockstep.communication_timeout);
                lockstep.read("bind_timeout", configuration.lockstep.bind_timeout);
                lockstep.read("unload_timeout", configuration.lockstep.unload_timeout);
                return application::first_failure({ &top, &lockstep });
            });
        if (!common)
        {
            return std::unexpected{ std::move(common).error() };
        }
        configuration.runtime = std::move(common->runtime);
        if (has_zenoh)
        {
            configuration.zenoh = std::move(common->zenoh);
        }
        return configuration;
    }

    result<stepper_configuration> load_stepper_configuration(const std::filesystem::path& path)
    {
        const auto text = application::read_configuration_file(path);
        if (!text)
        {
            return std::unexpected{ text.error() };
        }
        auto configuration = parse_stepper_configuration(*text, application::utf8(path));
        if (configuration && configuration->runtime.logging.file)
        {
            application::resolve_path(
                *configuration->runtime.logging.file, std::filesystem::absolute(path).parent_path());
        }
        return configuration;
    }
} // namespace avis::stepper
