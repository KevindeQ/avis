#include "avis/network/zenoh_configuration.h"

#include "avis/network/error.h"
#include "avis/network/zenoh_log.h"

#include <format>
#include <span>
#include <utility>
#include <vector>

namespace avis::network::detail
{
    namespace
    {
        std::string json_array(const std::span<const std::string> items)
        {
            std::string text = "[";
            for (std::size_t index = 0; index < items.size(); ++index)
            {
                if (index > 0)
                {
                    text += ',';
                }
                text += json_string(items[index]);
            }
            text += ']';
            return text;
        }

        std::string json_bool(const bool value)
        {
            return value ? "true" : "false";
        }

        // The (key, JSON5 value) pairs for a configuration, in the order they're applied
        std::vector<std::pair<std::string, std::string>> zenoh_settings(const session_configuration& configuration)
        {
            std::vector<std::pair<std::string, std::string>> settings;
            settings.emplace_back("mode", json_string(to_string(configuration.mode)));
            // An empty list written to Zenoh would mean no endpoint at all, where its default for a peer listens on a
            // free port of every interface
            if (!configuration.connect.empty())
            {
                settings.emplace_back("connect/endpoints", json_array(configuration.connect));
            }
            if (!configuration.listen.empty())
            {
                settings.emplace_back("listen/endpoints", json_array(configuration.listen));
            }

            const scouting_configuration& scouting = configuration.scouting;
            settings.emplace_back("scouting/multicast/enabled", json_bool(scouting.multicast_enabled));
            if (!scouting.multicast_address.empty())
            {
                settings.emplace_back("scouting/multicast/address", json_string(scouting.multicast_address));
            }
            if (!scouting.multicast_interface.empty())
            {
                settings.emplace_back("scouting/multicast/interface", json_string(scouting.multicast_interface));
            }
            if (scouting.autoconnect)
            {
                // Gossip too: otherwise a World that learns of another World through the Workbench would connect to it
                const std::string kinds = json_array(*scouting.autoconnect);
                settings.emplace_back("scouting/multicast/autoconnect", kinds);
                settings.emplace_back("scouting/gossip/autoconnect", kinds);
            }
            settings.emplace_back("scouting/timeout", std::to_string(scouting.timeout.count()));

            settings.emplace_back("transport/shared_memory/enabled", json_bool(configuration.shared_memory.enabled));
            if (configuration.lease)
            {
                settings.emplace_back("transport/link/tx/lease", std::to_string(configuration.lease->count()));
            }
            // Every message leaves at once rather than waiting up to Zenoh's 1 ms batching time limit for more: on
            // Windows that wait rounds up to the 15.6 ms timer tick, and the lockstep (02 §5) has one small message in
            // flight at a time, so it stalled about one step in six (task 21.5's baseline). Large samples are cut into
            // full fragments either way. extra_json5 can turn it back on.
            settings.emplace_back("transport/link/tx/queue/batching/enabled", "false");

            for (const auto& setting : configuration.extra_json5)
            {
                settings.push_back(setting);
            }
            return settings;
        }
    } // namespace

    std::string json_string(const std::string_view text)
    {
        std::string quoted = "\"";
        for (const char character : text)
        {
            switch (character)
            {
            case '"':
                quoted += "\\\"";
                break;
            case '\\':
                quoted += "\\\\";
                break;
            case '\n':
                quoted += "\\n";
                break;
            case '\r':
                quoted += "\\r";
                break;
            case '\t':
                quoted += "\\t";
                break;
            default:
                if (static_cast<unsigned char>(character) < 0x20)
                {
                    quoted += std::format("\\u{:04x}", static_cast<unsigned int>(character));
                }
                else
                {
                    quoted += character;
                }
                break;
            }
        }
        quoted += '"';
        return quoted;
    }

    result<zenoh::Config> make_zenoh_config(const session_configuration& configuration)
    {
        install_zenoh_logging();

        zenoh::Config config = zenoh::Config::create_default();
        for (const auto& [key, value] : zenoh_settings(configuration))
        {
            const zenoh_error_capture capture;
            zenoh::ZResult status = Z_OK;
            config.insert_json5(key, value, &status);
            if (status != Z_OK)
            {
                return std::unexpected{ make_error(
                    network_error_kind::invalid_configuration,
                    capture.describe(std::format("Zenoh rejected {} = {}", key, value))) };
            }
        }
        return config;
    }
} // namespace avis::network::detail
