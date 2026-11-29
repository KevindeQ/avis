#include "driver_host/command_line.h"

namespace avis::driver_host
{
    result<command_line_options> parse_command_line(const std::span<const std::wstring> arguments)
    {
        return application::parse_command_line(arguments, L"--host-id");
    }

    std::string_view usage()
    {
        return "usage: avis_driver_host [--configuration driver_host.yaml] [--host-id <id>]\n"
               "                        [--log-level trace|debug|info|warn|error] [--record-hashes <file>]\n"
               "                        [--debug] [--help]\n"
               "\n"
               "  --configuration  the configuration file (default: driver_host.yaml next to the executable)\n"
               "  --host-id        the id the host is discovered under, instead of host_id\n"
               "  --log-level      the level of every logger, instead of logging.level and logging.levels\n"
               "  --record-hashes  write per-step hashes of the replies and stream messages to <file>\n"
               "  --debug          debug mode: a long Zenoh lease, no hang dumps, and nobody times out on this host\n";
    }

    driver_host_configuration
        apply_command_line(driver_host_configuration configuration, const command_line_options& options)
    {
        if (options.id)
        {
            configuration.host_id = *options.id;
        }
        application::apply_log_level(configuration.runtime, options.level);
        if (options.debug)
        {
            configuration.debug.enabled = true;
        }
        return configuration;
    }

    bool debug_mode(const driver_host_configuration& configuration, const bool debugger_present)
    {
        return configuration.debug.enabled || debugger_present;
    }
} // namespace avis::driver_host
