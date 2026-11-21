#ifndef AVIS_NETWORK_ZENOH_CONFIGURATION_H
#define AVIS_NETWORK_ZENOH_CONFIGURATION_H

// Private: maps a session_configuration onto zenoh::Config, one insert_json5 per key on top of Zenoh's defaults
// (docs/tasks/13-network.md §13.2).

#include "avis/network/session_configuration.h"
#include "avis/network/zenoh_glue.h"

#include <string>
#include <string_view>

namespace avis::network::detail
{
    // The Zenoh configuration, or network_error_kind::invalid_configuration naming the key and value Zenoh rejected,
    // with Zenoh's reason
    result<zenoh::Config> make_zenoh_config(const session_configuration& configuration);

    // A JSON string literal for text: quoted, with '"', '\' and control characters escaped
    std::string json_string(std::string_view text);
} // namespace avis::network::detail

#endif
