#ifndef AVIS_SIMULATION_RANDOM_H
#define AVIS_SIMULATION_RANDOM_H

// Seeded random streams (docs/design/03-simulation-core.md §6): SplitMix64 for deriving seeds, the named seed
// derivations every process uses (so the World, the Driver Host and the Workbench can't drift apart), and the two
// engines 03 §6 allows: PCG32 (small state, cheap to fork per object; the default for models and sensor noise) and
// std::mt19937_64 (where a library API needs a standard engine).
//
// Static analysis note: never use std::random_device, rand(), time-based seeds or any other source of entropy in
// simulation logic (03 §6). Every random value in a run comes from scenario.random_seed through these functions, so
// running again gives the same run.

#include "avis/simulation/time.h"

#include <cstdint>
#include <limits>
#include <random>
#include <string_view>

namespace avis::simulation
{
    // One step of SplitMix64 (Steele, Lea and Flood; Vigna's reference splitmix64.c): advances state and returns the
    // next output
    constexpr std::uint64_t splitmix64(std::uint64_t& state) noexcept
    {
        state += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = state;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    // Mixes a value into a seed: SplitMix64 over the seed XOR a fixed odd multiple of the value. The multiplier isn't
    // SplitMix64's increment, so mix_seed(s, v) and the next output after s don't line up.
    constexpr std::uint64_t mix_seed(const std::uint64_t seed, const std::uint64_t value) noexcept
    {
        std::uint64_t state = seed ^ (value * 0xD6E8FEB86659FD93ULL);
        return splitmix64(state);
    }

    // XXH3-64 of a name (seed 0), the hash the seed derivations use
    std::uint64_t name_hash(std::string_view name) noexcept;

    // A host's seed: mix_seed(scenario_seed, xxh3(host_id)), with the scenario's host id (02 §5.4), never the
    // process's. The Workbench sends it in the host's load (02 §5.8, host load's random_seed).
    std::uint64_t host_seed(std::uint64_t scenario_seed, std::string_view host_id) noexcept;

    // A sensor's noise seed: mix_seed(parent_seed, xxh3(sensor_name)), parent_seed being the host's seed (02a §4.5)
    std::uint64_t sensor_seed(std::uint64_t parent_seed, std::string_view sensor_name) noexcept;

    // The seed for an ideal_objects answer's noise (02a §6.3): mix_seed(mix_seed(parent_seed, step), request_index)
    // with the host's seed, where request_index is the host's count of its World requests in the step
    constexpr std::uint64_t ideal_objects_seed(
        const std::uint64_t parent_seed, const step_index step, const std::uint32_t request_index) noexcept
    {
        return mix_seed(mix_seed(parent_seed, step), request_index);
    }

    // A standard engine seeded with seed
    std::mt19937_64 make_engine(std::uint64_t seed);

    // PCG-XSH-RR 64/32 (O'Neill's reference pcg32_srandom_r and pcg32_random_r): 64-bit state, 32-bit output, and a
    // stream selector, so one seed gives independent streams. A UniformRandomBitGenerator, so it works with the
    // <random> distributions (whose results are implementation-defined; use bounded() or the raw output where the
    // values must match across platforms).
    class pcg32
    {
    public:
        using result_type = std::uint32_t;

        static constexpr std::uint64_t default_stream = 0xDA3E39CB94B95BDBULL >> 1;

        constexpr pcg32() noexcept : pcg32{ 0x853C49E6748FEA9BULL, default_stream } {}

        constexpr explicit pcg32(
            const std::uint64_t initial_state, const std::uint64_t stream = default_stream) noexcept
        {
            seed(initial_state, stream);
        }

        constexpr void seed(const std::uint64_t initial_state, const std::uint64_t stream = default_stream) noexcept
        {
            state_ = 0;
            increment_ = (stream << 1) | 1;
            (*this)();
            state_ += initial_state;
            (*this)();
        }

        constexpr result_type operator()() noexcept
        {
            const std::uint64_t old = state_;
            state_ = old * multiplier + increment_;
            const auto xorshifted = static_cast<std::uint32_t>(((old >> 18) ^ old) >> 27);
            const auto rotation = static_cast<std::uint32_t>(old >> 59);
            return (xorshifted >> rotation) | (xorshifted << ((0U - rotation) & 31U));
        }

        // A uniform value in [0, bound), without modulo bias (the reference pcg32_boundedrand_r). bound 0 gives 0.
        constexpr result_type bounded(const result_type bound) noexcept
        {
            if (bound == 0)
            {
                return 0;
            }
            const result_type threshold = (0U - bound) % bound;
            for (;;)
            {
                const result_type r = (*this)();
                if (r >= threshold)
                {
                    return r % bound;
                }
            }
        }

        static constexpr result_type min() noexcept
        {
            return 0;
        }

        static constexpr result_type max() noexcept
        {
            return std::numeric_limits<result_type>::max();
        }

        constexpr bool operator==(const pcg32&) const noexcept = default;

    private:
        static constexpr std::uint64_t multiplier = 6364136223846793005ULL;

        std::uint64_t state_ = 0;
        std::uint64_t increment_ = 0;
    };
} // namespace avis::simulation

#endif
