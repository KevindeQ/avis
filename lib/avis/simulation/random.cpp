// Seeded random streams (docs/design/03-simulation-core.md §6)

#include "avis/simulation/random.h"

#include <xxhash.h>

namespace avis::simulation
{
    std::uint64_t name_hash(const std::string_view name) noexcept
    {
        return XXH3_64bits(name.data(), name.size());
    }

    std::uint64_t host_seed(const std::uint64_t scenario_seed, const std::string_view host_id) noexcept
    {
        return mix_seed(scenario_seed, name_hash(host_id));
    }

    std::uint64_t sensor_seed(const std::uint64_t parent_seed, const std::string_view sensor_name) noexcept
    {
        return mix_seed(parent_seed, name_hash(sensor_name));
    }

    std::mt19937_64 make_engine(const std::uint64_t seed)
    {
        return std::mt19937_64{ seed };
    }
} // namespace avis::simulation
