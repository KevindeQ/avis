#include "stepper/command_line.h"

#include "avis/network/key_expressions.h"

#include <array>
#include <charconv>
#include <format>
#include <ranges>
#include <utility>

namespace avis::stepper
{
    namespace
    {
        constexpr std::array<std::pair<std::string_view, log_level>, 5> level_names{ {
            { "trace", log_level::trace },
            { "debug", log_level::debug },
            { "info", log_level::info },
            { "warn", log_level::warn },
            { "error", log_level::error },
        } };

        std::string narrow(const std::wstring_view text)
        {
            const std::u8string bytes = std::filesystem::path{ text }.u8string();
            return std::string{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
        }

        error invalid(std::string message)
        {
            return make_error(generic_error_kind::invalid_configuration, std::move(message));
        }

        // The value of an option that takes one, "--name value" or "--name=value", advancing `index` past it; an error
        // when it's missing or empty; nullopt when the argument at `index` isn't this option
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

        result<std::string> valid_id(const std::string_view option, std::string id)
        {
            if (!network::keys::is_valid_id(id))
            {
                return std::unexpected{ invalid(
                    std::format("{}: expected letters, digits, '_' and '-' only, got '{}'", option, id)) };
            }
            return id;
        }

        // Applies one option to `options`; false when the argument isn't one of these options
        result<bool> read_option(
            const std::span<const std::wstring> arguments, std::size_t& index, command_line_options& options)
        {
            const auto take = [&](const std::wstring_view name) { return option_value(arguments, index, name); };
            if (auto value = take(L"--scenario"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                options.scenario = std::filesystem::path{ **value };
                return true;
            }
            if (auto value = take(L"--world"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                auto id = valid_id("--world", narrow(**value));
                if (!id)
                {
                    return std::unexpected{ std::move(id).error() };
                }
                options.world = std::move(*id);
                return true;
            }
            if (auto value = take(L"--host"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                const std::string text = narrow(**value);
                const std::size_t equals = text.find('=');
                if (equals == std::string::npos)
                {
                    return std::unexpected{ invalid(
                        std::format("--host: expected <scenario id>=<process id>, got '{}'", text)) };
                }
                auto slot = valid_id("--host", text.substr(0, equals));
                auto process = slot ? valid_id("--host", text.substr(equals + 1)) : result<std::string>{};
                if (!slot || !process)
                {
                    return std::unexpected{ (slot ? process : slot).error() };
                }
                options.hosts.insert_or_assign(std::move(*slot), std::move(*process));
                return true;
            }
            if (auto value = take(L"--steps"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                const std::string text = narrow(**value);
                std::uint64_t steps = 0;
                const auto [end, failure] = std::from_chars(text.data(), text.data() + text.size(), steps);
                if (failure != std::errc{} || end != text.data() + text.size() || steps == 0)
                {
                    return std::unexpected{ invalid(
                        std::format("--steps: expected a whole number from 1, got '{}'", text)) };
                }
                options.steps = steps;
                return true;
            }
            if (auto value = take(L"--until-marker"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                const std::string text = narrow(**value);
                std::vector<std::string> kinds;
                for (const auto part : std::views::split(text, ','))
                {
                    kinds.emplace_back(part.begin(), part.end());
                }
                auto pauses = simulation::pause_set::from_strings(kinds);
                if (!pauses)
                {
                    return std::unexpected{ invalid(std::format("--until-marker: {}", pauses.error().message)) };
                }
                options.until_marker = std::move(*pauses);
                return true;
            }
            if (auto value = take(L"--connect"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                options.connect.push_back(narrow(**value));
                return true;
            }
            if (auto value = take(L"--configuration"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                options.configuration = std::filesystem::path{ **value };
                return true;
            }
            if (auto value = take(L"--record-hashes"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                options.record_hashes = std::filesystem::path{ **value };
                return true;
            }
            if (auto value = take(L"--record-timings"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                options.record_timings = std::filesystem::path{ **value };
                return true;
            }
            if (auto value = take(L"--log-level"))
            {
                if (!*value)
                {
                    return std::unexpected{ std::move(*value).error() };
                }
                const std::string text = narrow(**value);
                const auto found = std::ranges::find(level_names, text, &std::pair<std::string_view, log_level>::first);
                if (found == level_names.end())
                {
                    return std::unexpected{ invalid(
                        std::format("--log-level: expected trace, debug, info, warn or error, got '{}'", text)) };
                }
                options.level = found->second;
                return true;
            }
            return false;
        }
    } // namespace

    result<command_line_options> parse_command_line(const std::span<const std::wstring> arguments)
    {
        command_line_options options;
        for (std::size_t index = 0; index < arguments.size(); ++index)
        {
            const std::wstring_view argument = arguments[index];
            if (argument == L"--help" || argument == L"-h" || argument == L"/?")
            {
                options.help = true;
                continue;
            }
            const result<bool> read = read_option(arguments, index, options);
            if (!read)
            {
                return std::unexpected{ read.error() };
            }
            if (!*read)
            {
                return std::unexpected{ invalid(std::format("unknown argument '{}'", narrow(argument))) };
            }
        }
        if (options.help)
        {
            return options;
        }
        if (options.scenario.empty())
        {
            return std::unexpected{ invalid("--scenario is required") };
        }
        if (options.steps && options.until_marker)
        {
            return std::unexpected{ invalid("--steps and --until-marker can't be used together") };
        }
        return options;
    }

    std::string_view usage()
    {
        return "usage: avis_stepper --scenario <file> [--world <id>] [--host <scenario id>=<process id>]...\n"
               "                    [--steps N | --until-marker <kind>[,<kind>...]] [--connect <endpoint>]...\n"
               "                    [--configuration stepper.yaml] [--record-hashes <file>] [--record-timings <file>]\n"
               "                    [--log-level trace|debug|info|warn|error] [--help]\n"
               "\n"
               "Binds a World and the scenario's hosts, loads the run and steps it as fast as it goes.\n"
               "\n"
               "  --scenario       the scenario file; its world setup and host setups are read from beside it\n"
               "  --world          the World's id (default: the only World found)\n"
               "  --host           the process id of a scenario host (default: the scenario's id)\n"
               "  --steps          stop after N committed steps (default: at the end of data)\n"
               "  --until-marker   stop at the first committed marker of these kinds (pause_on names)\n"
               "  --connect        a Zenoh endpoint to connect to, besides scouting (repeatable)\n"
               "  --configuration  the configuration file (default: stepper.yaml next to the executable)\n"
               "  --record-hashes  write per-step hashes of the step results, stream messages and samples to <file>\n"
               "  --record-timings write per-step phase timings and stream and sample bytes to <file> (CSV)\n"
               "  --log-level      the level of every logger\n"
               "\n"
               "Exit codes: 0 at the end of data or the requested stop; 2 a command-line error; 3 a configuration or\n"
               "startup error; 4 the World or a host not found or not bound; 5 a refused load; 6 a fault; 7 a "
               "lockstep\n"
               "failure.\n";
    }
} // namespace avis::stepper
