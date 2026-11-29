#ifndef AVIS_SHARED_APPLICATION_CONFIGURATION_H
#define AVIS_SHARED_APPLICATION_CONFIGURATION_H

// What the configuration files of the headless applications (world.yaml, driver_host.yaml;
// docs/design/01-system-architecture.md §7) share: the zenoh, runtime, logging and debug sections, the strictness
// (they're only read, so an unknown key is an error, anywhere but under `runtime` and `logging`) and the file's
// reading. Read by main() before the runtime starts, so nothing here uses the runtime's services.

#include "yaml_reading/yaml_reading.h"

#include "avis/error.h"
#include "avis/network/session_configuration.h"
#include "avis/runtime_configuration.h"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>

namespace avis::application
{
    // `debug` (05 §10, 05a §9)
    struct debug_settings
    {
        bool enabled = false; // also on with --debug, or when started under a debugger
        std::chrono::milliseconds zenoh_lease{ 3'600'000 }; // the Zenoh lease in debug mode

        friend bool operator==(const debug_settings&, const debug_settings&) = default;
    };

    // The headless applications answer scouting but connect to nobody (02 §2): scouting.multicast.autoconnect is []
    network::session_configuration default_session_configuration();

    // Console output on, and a log file
    runtime_configuration default_runtime_configuration(std::size_t io_threads, const std::filesystem::path& log_file);

    bool equal(const runtime_configuration& left, const runtime_configuration& right);

    struct common_sections
    {
        runtime_configuration runtime; // `runtime` and `logging`, with the defaults where the file is silent
        network::session_configuration zenoh = default_session_configuration(); // `zenoh`, likewise
    };

    // Parses a configuration's text: the common sections, and the application's own with `read_sections`, which gets
    // the root mapping and returns the first failure (it isn't called for an empty text). A top-level key that isn't
    // in `known_keys` is an error. Errors are error_domain::parse and read
    // "<source_name>:<line>:<column>: <key path>: <message>".
    result<common_sections> parse_configuration(
        std::string_view yaml_text,
        std::string_view source_name,
        const runtime_configuration& runtime_defaults,
        std::initializer_list<std::string_view> known_keys,
        const std::function<std::optional<error>(const yaml_reading::reader&, const YAML::Node&)>& read_sections);

    // `debug: { enabled, zenoh_lease }`
    void read_debug(yaml_reading::section& section, debug_settings& out);

    // The first failure of `sections`, which are in reading order
    std::optional<error> first_failure(std::initializer_list<yaml_reading::section*> sections);

    // Makes a relative path absolute against `base`, normally the configuration file's directory
    void resolve_path(std::filesystem::path& path, const std::filesystem::path& base);

    // The file's text. An unreadable or missing file is error_domain::io and names it.
    result<std::string> read_configuration_file(const std::filesystem::path& path);

    // `zenoh`, with the lease raised to debug.zenoh_lease in debug mode (05 §10, 05a §9)
    network::session_configuration
        effective_session_configuration(network::session_configuration zenoh, const debug_settings& debug);
} // namespace avis::application

#endif
