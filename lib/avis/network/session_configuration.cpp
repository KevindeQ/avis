#include "avis/network/session_configuration.h"

#include "avis/network/session_configuration_yaml.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <format>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace avis::network
{
    namespace
    {
        error parse_error(const YAML::Mark& mark, const std::string_view path, const std::string_view message)
        {
            // yaml-cpp counts from 0 and uses -1 when it has no position
            const int line = mark.line >= 0 ? mark.line + 1 : 0;
            const int column = mark.column >= 0 ? mark.column + 1 : 0;
            return error{
                .domain = error_domain::parse,
                .code = 0,
                .message = path.empty() ? std::format("{}:{}: {}", line, column, message) :
                                          std::format("{}:{}: {}: {}", line, column, path, message),
            };
        }

        bool is_present(const YAML::Node& node)
        {
            return node.IsDefined() && !node.IsNull();
        }

        // "<protocol>/<address>[?<metadata>][#<config>]" with a protocol of letters, digits, '-' and '_' and a
        // non-empty address. Zenoh checks the address itself when the session opens.
        bool is_endpoint(const std::string_view text)
        {
            const auto slash = text.find('/');
            if (slash == std::string_view::npos || slash == 0)
            {
                return false;
            }
            const std::string_view protocol = text.substr(0, slash);
            const bool protocol_ok = std::ranges::all_of(
                protocol,
                [](const char character)
                {
                    return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
                           (character >= '0' && character <= '9') || character == '-' || character == '_';
                });
            const std::string_view address = text.substr(slash + 1, text.find_first_of("?#", slash + 1) - slash - 1);
            return protocol_ok && !address.empty();
        }

        // "<integer><unit>" with unit ms, s, m or min, h; a positive value that fits in milliseconds
        std::optional<std::chrono::milliseconds> to_duration(const std::string_view text)
        {
            std::int64_t value = 0;
            const auto [end, failure] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (failure != std::errc{} || end == text.data() || value <= 0)
            {
                return std::nullopt;
            }

            struct unit
            {
                std::string_view suffix;
                std::int64_t milliseconds;
            };
            constexpr std::array<unit, 5> units{ {
                { "ms", 1 },
                { "s", 1'000 },
                { "m", 60'000 },
                { "min", 60'000 },
                { "h", 3'600'000 },
            } };

            const std::string_view suffix{ end, static_cast<std::size_t>(text.data() + text.size() - end) };
            for (const auto& [name, milliseconds] : units)
            {
                if (suffix == name)
                {
                    if (value > std::numeric_limits<std::int64_t>::max() / milliseconds)
                    {
                        return std::nullopt;
                    }
                    return std::chrono::milliseconds{ value * milliseconds };
                }
            }
            return std::nullopt;
        }

        // "<integer>[B|KiB|MiB|GiB]" (no unit: bytes); a positive value that fits in std::size_t
        std::optional<std::size_t> to_size(const std::string_view text)
        {
            std::uint64_t value = 0;
            const auto [end, failure] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (failure != std::errc{} || end == text.data() || value == 0)
            {
                return std::nullopt;
            }

            struct unit
            {
                std::string_view suffix;
                int shift;
            };
            constexpr std::array<unit, 5> units{ {
                { "", 0 },
                { "B", 0 },
                { "KiB", 10 },
                { "MiB", 20 },
                { "GiB", 30 },
            } };

            const std::string_view suffix{ end, static_cast<std::size_t>(text.data() + text.size() - end) };
            for (const auto& [name, shift] : units)
            {
                if (suffix == name)
                {
                    if (value > (std::numeric_limits<std::size_t>::max() >> shift))
                    {
                        return std::nullopt;
                    }
                    return static_cast<std::size_t>(value << shift);
                }
            }
            return std::nullopt;
        }

        // Reads one mapping, names keys by path, and rejects keys it doesn't know so a typo isn't silently ignored
        class mapping_reader
        {
        public:
            mapping_reader(YAML::Node node, std::string path) : node_{ std::move(node) }, path_{ std::move(path) } {}

            std::string path(const std::string_view key) const
            {
                return std::format("{}.{}", path_, key);
            }

            YAML::Node operator[](const std::string_view key) const
            {
                return node_[std::string{ key }];
            }

            std::optional<error> check_keys(const std::initializer_list<std::string_view> known) const
            {
                for (const auto& entry : node_)
                {
                    const std::string& key = entry.first.Scalar();
                    if (std::ranges::find(known, std::string_view{ key }) == known.end())
                    {
                        return parse_error(entry.first.Mark(), path(key), "unknown key");
                    }
                }
                return std::nullopt;
            }

            std::optional<error> read_flag(const std::string_view key, bool& target) const
            {
                const YAML::Node node = (*this)[key];
                if (!is_present(node))
                {
                    return std::nullopt;
                }
                if (node.IsScalar())
                {
                    bool value = false;
                    if (YAML::convert<bool>::decode(node, value))
                    {
                        target = value;
                        return std::nullopt;
                    }
                }
                return parse_error(node.Mark(), path(key), "expected true or false");
            }

            std::optional<error> read_text(const std::string_view key, std::string& target) const
            {
                const YAML::Node node = (*this)[key];
                if (!is_present(node))
                {
                    return std::nullopt;
                }
                if (!node.IsScalar() || node.Scalar().empty())
                {
                    return parse_error(node.Mark(), path(key), "expected a non-empty string");
                }
                target = node.Scalar();
                return std::nullopt;
            }

            std::optional<error> read_duration(const std::string_view key, std::chrono::milliseconds& target) const
            {
                const YAML::Node node = (*this)[key];
                if (!is_present(node))
                {
                    return std::nullopt;
                }
                if (node.IsScalar())
                {
                    if (const auto duration = to_duration(node.Scalar()))
                    {
                        target = *duration;
                        return std::nullopt;
                    }
                }
                return parse_error(
                    node.Mark(), path(key), "expected a positive duration such as 500ms, 10s, 5min or 1h");
            }

            std::optional<error> read_size(const std::string_view key, std::size_t& target) const
            {
                const YAML::Node node = (*this)[key];
                if (!is_present(node))
                {
                    return std::nullopt;
                }
                if (node.IsScalar())
                {
                    if (const auto size = to_size(node.Scalar()))
                    {
                        target = *size;
                        return std::nullopt;
                    }
                }
                return parse_error(
                    node.Mark(), path(key), "expected a positive size such as 4096, 64KiB, 256MiB or 1GiB");
            }

            // A sequence of endpoints; null keeps the target
            std::optional<error> read_endpoints(const std::string_view key, std::vector<std::string>& target) const
            {
                const YAML::Node node = (*this)[key];
                if (!is_present(node))
                {
                    return std::nullopt;
                }
                if (!node.IsSequence())
                {
                    return parse_error(node.Mark(), path(key), "expected a list of endpoints");
                }

                std::vector<std::string> endpoints;
                for (std::size_t index = 0; index < node.size(); ++index)
                {
                    const YAML::Node item = node[index];
                    if (!item.IsScalar() || !is_endpoint(item.Scalar()))
                    {
                        return parse_error(
                            item.Mark(),
                            std::format("{}[{}]", path(key), index),
                            "expected an endpoint <protocol>/<address>[?<metadata>][#<config>], "
                            "for example tcp/127.0.0.1:7447");
                    }
                    endpoints.push_back(item.Scalar());
                }
                target = std::move(endpoints);
                return std::nullopt;
            }

            // A nested mapping, or nullopt (and no error) when it's absent
            result<std::optional<mapping_reader>> mapping(const std::string_view key) const
            {
                const YAML::Node node = (*this)[key];
                if (!is_present(node))
                {
                    return std::optional<mapping_reader>{};
                }
                if (!node.IsMap())
                {
                    return std::unexpected{ parse_error(node.Mark(), path(key), "expected a mapping") };
                }
                return std::optional<mapping_reader>{ mapping_reader{ node, path(key) } };
            }

        private:
            YAML::Node node_;
            std::string path_;
        };

        std::optional<error> read_autoconnect(const mapping_reader& multicast, scouting_configuration& target)
        {
            const YAML::Node node = multicast["autoconnect"];
            if (!is_present(node))
            {
                return std::nullopt;
            }
            const std::string key_path = multicast.path("autoconnect");
            if (!node.IsSequence())
            {
                return parse_error(node.Mark(), key_path, "expected a list of node kinds (router, peer, client)");
            }

            std::vector<std::string> kinds;
            for (std::size_t index = 0; index < node.size(); ++index)
            {
                const YAML::Node item = node[index];
                const bool known = item.IsScalar() &&
                                   (item.Scalar() == "router" || item.Scalar() == "peer" || item.Scalar() == "client");
                if (!known)
                {
                    return parse_error(
                        item.Mark(), std::format("{}[{}]", key_path, index), "expected router, peer or client");
                }
                if (std::ranges::find(kinds, item.Scalar()) == kinds.end())
                {
                    kinds.push_back(item.Scalar());
                }
            }
            target.autoconnect = std::move(kinds);
            return std::nullopt;
        }

        std::optional<error> read_scouting(const mapping_reader& scouting, scouting_configuration& target)
        {
            if (auto failure = scouting.check_keys({ "multicast", "timeout" }))
            {
                return failure;
            }
            if (auto failure = scouting.read_duration("timeout", target.timeout))
            {
                return failure;
            }

            const auto multicast = scouting.mapping("multicast");
            if (!multicast)
            {
                return multicast.error();
            }
            if (!*multicast)
            {
                return std::nullopt;
            }
            const mapping_reader& reader = **multicast;
            if (auto failure = reader.check_keys({ "enabled", "address", "interface", "autoconnect" }))
            {
                return failure;
            }
            if (auto failure = reader.read_flag("enabled", target.multicast_enabled))
            {
                return failure;
            }
            if (auto failure = reader.read_text("address", target.multicast_address))
            {
                return failure;
            }
            if (auto failure = reader.read_text("interface", target.multicast_interface))
            {
                return failure;
            }
            return read_autoconnect(reader, target);
        }

        std::optional<error> read_extra_json5(const mapping_reader& zenoh, session_configuration& target)
        {
            const YAML::Node node = zenoh["extra_json5"];
            if (!is_present(node))
            {
                return std::nullopt;
            }
            const std::string key_path = zenoh.path("extra_json5");
            if (!node.IsMap())
            {
                return parse_error(node.Mark(), key_path, "expected a mapping of Zenoh keys to JSON5 values");
            }
            for (const auto& entry : node)
            {
                const std::string& key = entry.first.Scalar();
                if (key.empty() || !entry.second.IsScalar())
                {
                    return parse_error(
                        entry.second.Mark(),
                        std::format("{}.{}", key_path, key),
                        "expected a JSON5 value written as a string, for example '\"ca.pem\"' or 'true'");
                }
                target.extra_json5.emplace_back(key, entry.second.Scalar());
            }
            return std::nullopt;
        }

        std::optional<error> read_zenoh(const mapping_reader& zenoh, session_configuration& target)
        {
            if (auto failure = zenoh.check_keys(
                    { "mode", "connect", "listen", "scouting", "shared_memory", "lease", "extra_json5" }))
            {
                return failure;
            }

            if (const YAML::Node mode = zenoh["mode"]; is_present(mode))
            {
                if (mode.IsScalar() && mode.Scalar() == "peer")
                {
                    target.mode = session_mode::peer;
                }
                else if (mode.IsScalar() && mode.Scalar() == "client")
                {
                    target.mode = session_mode::client;
                }
                else
                {
                    return parse_error(mode.Mark(), zenoh.path("mode"), "expected peer or client");
                }
            }

            if (auto failure = zenoh.read_endpoints("connect", target.connect))
            {
                return failure;
            }
            if (auto failure = zenoh.read_endpoints("listen", target.listen))
            {
                return failure;
            }

            const auto scouting = zenoh.mapping("scouting");
            if (!scouting)
            {
                return scouting.error();
            }
            if (*scouting)
            {
                if (auto failure = read_scouting(**scouting, target.scouting))
                {
                    return failure;
                }
            }

            const auto shared_memory = zenoh.mapping("shared_memory");
            if (!shared_memory)
            {
                return shared_memory.error();
            }
            if (*shared_memory)
            {
                if (auto failure = (*shared_memory)->check_keys({ "enabled", "provider_size" }))
                {
                    return failure;
                }
                if (auto failure = (*shared_memory)->read_flag("enabled", target.shared_memory.enabled))
                {
                    return failure;
                }
                if (auto failure = (*shared_memory)->read_size("provider_size", target.shared_memory.provider_size))
                {
                    return failure;
                }
            }

            if (is_present(zenoh["lease"]))
            {
                std::chrono::milliseconds lease{};
                if (auto failure = zenoh.read_duration("lease", lease))
                {
                    return failure;
                }
                target.lease = lease;
            }

            return read_extra_json5(zenoh, target);
        }
    } // namespace

    std::string_view to_string(const session_mode mode) noexcept
    {
        switch (mode)
        {
        case session_mode::peer:
            return "peer";
        case session_mode::client:
            return "client";
        }
        return "unknown";
    }

    namespace detail
    {
        result<session_configuration>
            parse_session_configuration(const YAML::Node& zenoh, const std::string_view key_path)
        {
            session_configuration configuration;
            if (!is_present(zenoh))
            {
                return configuration;
            }
            if (!zenoh.IsMap())
            {
                return std::unexpected{ parse_error(zenoh.Mark(), key_path, "expected a mapping") };
            }

            try
            {
                if (auto failure = read_zenoh(mapping_reader{ zenoh, std::string{ key_path } }, configuration))
                {
                    return std::unexpected{ std::move(*failure) };
                }
            }
            catch (const YAML::Exception& exception)
            {
                return std::unexpected{ parse_error(exception.mark, key_path, exception.msg) };
            }
            return configuration;
        }
    } // namespace detail

    result<session_configuration> parse_session_configuration(const std::string_view yaml_text)
    {
        YAML::Node root;
        try
        {
            root = YAML::Load(std::string{ yaml_text });
        }
        catch (const YAML::Exception& exception)
        {
            return std::unexpected{ parse_error(exception.mark, "", exception.msg) };
        }

        if (root.IsNull())
        {
            return session_configuration{};
        }
        if (!root.IsMap())
        {
            return std::unexpected{ parse_error(root.Mark(), "", "the configuration must be a mapping") };
        }
        return detail::parse_session_configuration(root["zenoh"], "zenoh");
    }
} // namespace avis::network
