#include "world/command_line.h"

#include "avis/network/key_expressions.h"

#include <array>
#include <filesystem>
#include <format>
#include <optional>
#include <utility>

namespace avis::world
{
    namespace
    {
        constexpr std::array<std::pair<std::wstring_view, log_level>, 5> level_names{ {
            { L"trace", log_level::trace },
            { L"debug", log_level::debug },
            { L"info", log_level::info },
            { L"warn", log_level::warn },
            { L"error", log_level::error },
        } };

        // UTF-8, for messages
        std::string narrow(const std::wstring_view text)
        {
            const std::u8string bytes = std::filesystem::path{ text }.u8string();
            return std::string{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
        }

        error invalid(std::string message)
        {
            return make_error(generic_error_kind::invalid_configuration, std::move(message));
        }

        // An option that takes a value, "--name value" or "--name=value": its value, advancing `index` past it, or an
        // error when it's missing; nullopt when the argument at `index` isn't this option
        std::optional<result<std::wstring_view>> option_value(
            const std::span<const std::wstring> arguments, std::size_t& index, const std::wstring_view name)
        {
            const std::wstring_view argument = arguments[index];
            std::wstring_view value;
            if (argument == name)
            {
                if (index + 1 == arguments.size())
                {
                    return result<std::wstring_view>{ std::unexpected{
                        invalid(std::format("{} needs a value", narrow(name))) } };
                }
                value = arguments[++index];
            }
            else if (argument.starts_with(name) && argument.size() > name.size() && argument[name.size()] == L'=')
            {
                value = argument.substr(name.size() + 1);
            }
            else
            {
                return std::nullopt;
            }
            if (value.empty())
            {
                return result<std::wstring_view>{ std::unexpected{
                    invalid(std::format("{} needs a value", narrow(name))) } };
            }
            return result<std::wstring_view>{ value };
        }
    } // namespace

    result<command_line_options> parse_command_line(const std::span<const std::wstring> arguments)
    {
        command_line_options options;
        for (std::size_t index = 0; index < arguments.size(); ++index)
        {
            const std::wstring_view argument = arguments[index];
            if (argument == L"--debug")
            {
                options.debug = true;
                continue;
            }
            if (argument == L"--help" || argument == L"-h" || argument == L"/?")
            {
                options.help = true;
                continue;
            }

            if (auto value = option_value(arguments, index, L"--configuration"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                options.configuration = std::filesystem::path{ **value };
                continue;
            }
            if (auto value = option_value(arguments, index, L"--world-id"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                const std::string id = narrow(**value);
                if (!network::keys::is_valid_id(id))
                {
                    return std::unexpected{
                        invalid(std::format("--world-id: expected letters, digits, '_' and '-' only, got '{}'", id)),
                    };
                }
                options.world_id = id;
                continue;
            }
            if (auto value = option_value(arguments, index, L"--log-level"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                options.level.reset();
                for (const auto& [name, level] : level_names)
                {
                    if (**value == name)
                    {
                        options.level = level;
                    }
                }
                if (!options.level)
                {
                    return std::unexpected{ invalid(
                        std::format(
                            "--log-level: expected trace, debug, info, warn or error, got '{}'", narrow(**value))) };
                }
                continue;
            }
            if (auto value = option_value(arguments, index, L"--record-hashes"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                options.record_hashes = std::filesystem::path{ **value };
                continue;
            }
            return std::unexpected{ invalid(std::format("unknown argument '{}' (see --help)", narrow(argument))) };
        }
        return options;
    }

    std::string_view usage()
    {
        return "usage: avis_world [--configuration world.yaml] [--world-id <id>]\n"
               "                  [--log-level trace|debug|info|warn|error] [--record-hashes <file>]\n"
               "                  [--debug] [--help]\n"
               "\n"
               "  --configuration  the configuration file (default: world.yaml next to the executable)\n"
               "  --world-id       the id the World is discovered under, instead of world_id\n"
               "  --log-level      the level of every logger, instead of logging.level and logging.levels\n"
               "  --record-hashes  write per-step hashes of the replies, samples and stream messages to <file>\n"
               "  --debug          debug mode: a long Zenoh lease, and the Workbench relaxes its timeouts\n";
    }

    world_configuration apply_command_line(world_configuration configuration, const command_line_options& options)
    {
        if (options.world_id)
        {
            configuration.world_id = *options.world_id;
        }
        if (options.level)
        {
            configuration.runtime.logging.default_level = *options.level;
            configuration.runtime.logging.levels.clear();
        }
        if (options.debug)
        {
            configuration.debug.enabled = true;
        }
        return configuration;
    }

    bool debug_mode(const world_configuration& configuration, const bool debugger_present)
    {
        return configuration.debug.enabled || debugger_present;
    }
} // namespace avis::world
