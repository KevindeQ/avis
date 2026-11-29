#include "world/command_line.h"

namespace avis::world
{
    result<command_line_options> parse_command_line(const std::span<const std::wstring> arguments)
    {
        return application::parse_command_line(arguments, L"--world-id");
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
        if (options.id)
        {
            configuration.world_id = *options.id;
        }
        application::apply_log_level(configuration.runtime, options.level);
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
