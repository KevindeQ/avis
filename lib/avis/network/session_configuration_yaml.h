#ifndef AVIS_NETWORK_SESSION_CONFIGURATION_YAML_H
#define AVIS_NETWORK_SESSION_CONFIGURATION_YAML_H

// Private: the yaml-cpp side of parse_session_configuration, for configuration readers inside the library that already
// hold a parsed document. The public header takes YAML text so yaml-cpp stays out of include/avis/.

#include "avis/network/session_configuration.h"

#include <yaml-cpp/yaml.h>

#include <string_view>

namespace avis::network::detail
{
    // Reads a `zenoh:` block (a mapping, or null/undefined for the defaults). key_path names the block in errors, for
    // example "zenoh".
    result<session_configuration> parse_session_configuration(const YAML::Node& zenoh, std::string_view key_path);
} // namespace avis::network::detail

#endif
