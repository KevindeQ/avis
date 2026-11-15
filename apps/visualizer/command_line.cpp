#include "command_line.h"

#include <string_view>

namespace avis::visualizer
{
    result<command_line_options> parse_command_line(const std::span<const std::wstring> arguments)
    {
        constexpr std::wstring_view configuration_option = L"--configuration";
        constexpr std::wstring_view demo_scene_option = L"--demo-scene";

        command_line_options options;
        for (std::size_t index = 0; index < arguments.size(); ++index)
        {
            const std::wstring_view argument = arguments[index];
            std::wstring_view value;
            if (argument == demo_scene_option)
            {
                options.demo_scene = true;
                continue;
            }
            if (argument == configuration_option)
            {
                if (index + 1 == arguments.size())
                {
                    return std::unexpected{
                        make_error(generic_error_kind::invalid_configuration, "--configuration needs a path"),
                    };
                }
                value = arguments[++index];
            }
            else if (
                argument.starts_with(configuration_option) && argument.size() > configuration_option.size() &&
                argument[configuration_option.size()] == L'=')
            {
                value = argument.substr(configuration_option.size() + 1);
            }
            else
            {
                continue; // Qt's, or not an option
            }

            if (value.empty())
            {
                return std::unexpected{
                    make_error(generic_error_kind::invalid_configuration, "--configuration needs a path"),
                };
            }
            options.configuration = std::filesystem::path{ value };
        }
        return options;
    }
} // namespace avis::visualizer
