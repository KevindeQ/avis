#ifndef AVIS_NETWORK_ZENOH_GLUE_H
#define AVIS_NETWORK_ZENOH_GLUE_H

// Private: the one place that includes zenoh-cpp (docs/tasks/13-network.md, "No Zenoh in public headers"). The
// network layer's sources and the white-box tests include this header; nothing under include/avis/ does.
//
// zenoh-cpp runs on the prebuilt zenoh-c release in external/zenoh-c-<version>/ (ZENOHCXX_ZENOHC, set by the
// zenohcxx::zenohc target). That package is built with the shared-memory and unstable-API features, which the
// shared-memory publishers need (docs/design/02-communication.md §2.1).

#include <zenoh.hxx>

#if !defined(ZENOHCXX_ZENOHC)
#error "The Avis network layer runs on zenoh-c: link zenohcxx::zenohc"
#endif

// Updating external/zenoh-c-<version>/ must update external/zenoh-cpp-<version>/ and external/README.md too
static_assert(ZENOH_C_MAJOR == 1 && ZENOH_C_MINOR == 10 && ZENOH_C_PATCH == 2,
              "zenoh-c and zenoh-cpp are vendored at 1.10.2");

namespace avis::network::detail
{
    // Whether the vendored zenoh-c was built with shared memory (Z_FEATURE_SHARED_MEMORY). When it wasn't,
    // zenoh.shared_memory.enabled can't be switched on (docs/tasks/13-network.md §13.6).
#if defined(Z_FEATURE_SHARED_MEMORY) && defined(Z_FEATURE_UNSTABLE_API)
    inline constexpr bool zenoh_has_shared_memory = true;
#else
    inline constexpr bool zenoh_has_shared_memory = false;
#endif
} // namespace avis::network::detail

#endif // AVIS_NETWORK_ZENOH_GLUE_H
