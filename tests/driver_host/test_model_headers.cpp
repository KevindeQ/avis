// Compile-time check that models need neither the network nor yaml-cpp (docs/tasks/20-driver-host.md §20.2): the model
// interface has its own value types. These includes must come first in this file: anything included before them could
// hide a leak. A configure-time check in tests/CMakeLists.txt covers the models' own includes.

#include "driver_host/model/model.h"
#include "driver_host/model/registry.h"
#include "driver_host/model/request_error.h"

#if defined(AVIS_NETWORK_SERIALIZER_H) || defined(AVIS_NETWORK_PROTOCOL_COMMON_TYPES_H) || \
    defined(AVIS_NETWORK_KEY_EXPRESSIONS_H)
#    error "a model header includes the network"
#endif

#ifdef YAML_CPP_API
#    error "a model header includes yaml-cpp"
#endif

#include <catch2/catch_test_macros.hpp>

TEST_CASE("the model interface includes neither the network nor yaml-cpp", "[driver_host][unit][headers]")
{
    // The check is the #error directives above; reaching this test means the file compiled
    SUCCEED();
}
