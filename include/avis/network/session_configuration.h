#ifndef AVIS_NETWORK_SESSION_CONFIGURATION_H
#define AVIS_NETWORK_SESSION_CONFIGURATION_H

// The Zenoh settings of one application (docs/design/02-communication.md §2, 01 §7): the `zenoh:` block of
// workbench.yaml, world.yaml and driver_host.yaml. Only what Avis sets is here; extra_json5 passes anything else (TLS,
// access control, 02 §9) to Zenoh as written. Empty or absent values keep Zenoh's own defaults.

#include "avis/error.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::network
{
    enum class session_mode : std::uint8_t
    {
        peer, // the default: talks to other peers directly
        client // through a router, for networks that block multicast
    };

    std::string_view to_string(session_mode mode) noexcept;

    struct scouting_configuration
    {
        bool multicast_enabled = true; // answer and send multicast scouting messages
        std::string multicast_address; // "<ip>:<port>"; empty = Zenoh's default (224.0.0.224:7446)
        std::string multicast_interface; // empty = Zenoh's default ("auto")

        // The node kinds ("router", "peer", "client") this session connects to by itself when it hears them, on
        // multicast scouting and gossip. Absent = Zenoh's default. Worlds and hosts set [] (02 §2): they answer
        // scouting but connect to nobody, and wait for the Workbench.
        std::optional<std::vector<std::string>> autoconnect;

        // How long network::scout collects replies by default (02 §2: 1 s)
        std::chrono::milliseconds timeout{ 1000 };

        friend bool operator==(const scouting_configuration&, const scouting_configuration&) = default;
    };

    struct shared_memory_configuration
    {
        // Zenoh shared memory for publishers marked shared_memory (02 §2.1). Off until the World and the Driver Host
        // run end to end (task 21); task 13.6's spike found it works with the vendored zenoh-c.
        bool enabled = false;

        // The size of the session's shared-memory pool, which session::allocate takes shared_memory publishers'
        // buffers from. A buffer that doesn't fit while the pool is full goes on the heap instead. Reserved when the
        // session opens, only when enabled.
        std::size_t provider_size = std::size_t{ 256 } << 20;

        friend bool operator==(const shared_memory_configuration&, const shared_memory_configuration&) = default;
    };

    struct session_configuration
    {
        session_mode mode = session_mode::peer;

        // Endpoints as Zenoh writes them: "<protocol>/<address>[?<metadata>][#<config>]", for example
        // "tcp/127.0.0.1:7447" or "tcp/[::1]:7447"
        std::vector<std::string> connect;
        std::vector<std::string> listen;

        scouting_configuration scouting;
        shared_memory_configuration shared_memory;

        // The transport lease after which a silent peer counts as gone. Absent = Zenoh's default (10 s). Debug mode
        // raises it (05a §9: debug.zenoh_lease) so a process paused in a debugger isn't dropped.
        std::optional<std::chrono::milliseconds> lease;

        // Further Zenoh settings as (key, JSON5 value) pairs, applied last and in order, for example
        // { "transport/link/tls/root_ca_certificate", "\"ca.pem\"" }. Keys use Zenoh's '/' separated paths. The session
        // turns Zenoh's message batching off (transport/link/tx/queue/batching/enabled: false); a setting here wins.
        std::vector<std::pair<std::string, std::string>> extra_json5;

        friend bool operator==(const session_configuration&, const session_configuration&) = default;
    };

    // Reads the top-level `zenoh:` section of an application's YAML configuration and ignores the rest:
    //
    //     zenoh:
    //       mode: peer                       # peer | client
    //       connect: ["tcp/192.168.1.10:7447"]
    //       listen: ["tcp/0.0.0.0:7447"]
    //       scouting:
    //         timeout: 1s
    //         multicast: { enabled: true, address: "224.0.0.224:7446", interface: auto, autoconnect: [] }
    //       shared_memory: { enabled: false, provider_size: 256MiB }   # sizes: <integer>[B|KiB|MiB|GiB]
    //       lease: 10s                       # durations: <integer><ms|s|min|h>
    //       extra_json5: { "transport/link/tls/root_ca_certificate": '"ca.pem"' }
    //
    // A missing section or key keeps the default. Endpoint and node-kind syntax is checked here; whether Zenoh
    // accepts a value is checked when the session opens. Errors are error_domain::parse with "line:column" and the
    // key path (for example zenoh.scouting.multicast.autoconnect) in the message.
    result<session_configuration> parse_session_configuration(std::string_view yaml_text);
} // namespace avis::network

#endif
