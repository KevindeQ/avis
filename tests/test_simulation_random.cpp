// Seeded random streams (docs/tasks/14-simulation-core.md §14.7)

#include "avis/simulation/random.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <random>
#include <set>
#include <string>

using namespace avis::simulation;

TEST_CASE("random: splitmix64 matches the reference outputs for seed 0", "[simulation][unit]")
{
    // Vigna's splitmix64.c, seeded with 0
    constexpr std::array<std::uint64_t, 5> expected{ 0xE220A8397B1DCDAFULL,
                                                     0x6E789E6AA1B965F4ULL,
                                                     0x06C45D188009454FULL,
                                                     0xF88BB8A8724C81ECULL,
                                                     0x1B39896A51A8749BULL };
    std::uint64_t state = 0;
    for (const std::uint64_t value : expected)
    {
        CHECK(splitmix64(state) == value);
    }

    // constexpr
    static_assert(
        []
        {
            std::uint64_t s = 0;
            return splitmix64(s);
        }() == 0xE220A8397B1DCDAFULL);
}

TEST_CASE("random: pcg32 matches its reference sequence for seed 42 and stream 54", "[simulation][unit]")
{
    // The reference pcg32-demo's first round
    constexpr std::array<std::uint32_t, 6> expected{ 0xA15C02B7U, 0x7B47F409U, 0xBA1D3330U,
                                                     0x83D2F293U, 0xBFA4784BU, 0xCBED606EU };
    pcg32 engine{ 42, 54 };
    for (const std::uint32_t value : expected)
    {
        CHECK(engine() == value);
    }

    // seed() restarts the same sequence
    engine.seed(42, 54);
    CHECK(engine() == expected[0]);

    // A different stream gives a different sequence from the same seed
    pcg32 other_stream{ 42, 55 };
    CHECK(other_stream() != expected[0]);

    static_assert(pcg32{ 42, 54 }() == 0xA15C02B7U);
    static_assert(std::uniform_random_bit_generator<pcg32>);
}

TEST_CASE("random: pcg32 bounded stays in range", "[simulation][unit]")
{
    pcg32 engine{ 7, 3 };
    std::set<std::uint32_t> seen;
    for (int i = 0; i < 2'000; ++i)
    {
        const std::uint32_t value = engine.bounded(10);
        REQUIRE(value < 10);
        seen.insert(value);
    }
    CHECK(seen.size() == 10);
    CHECK(engine.bounded(0) == 0);
    CHECK(engine.bounded(1) == 0);
}

TEST_CASE("random: mix_seed and ideal_objects_seed golden values", "[simulation][unit]")
{
    // mix_seed(0, 0) is splitmix64's first output for seed 0
    static_assert(mix_seed(0, 0) == 0xE220A8397B1DCDAFULL);
    CHECK(mix_seed(1, 2) == 0xB2C19DC41DB344F0ULL);
    CHECK(ideal_objects_seed(0x1234, 7, 3) == 0x357C8F3185E26BF3ULL);
    CHECK(ideal_objects_seed(0x1234, 7, 3) == mix_seed(mix_seed(0x1234, 7), 3));
}

TEST_CASE("random: the seed derivations are stable across runs and builds", "[simulation][unit]")
{
    // Golden values: a change here changes every recorded run
    CHECK(name_hash("") == 0x2D06800538D394C2ULL);
    CHECK(host_seed(42, "ego") == 0x2229660706349CA6ULL);
    CHECK(sensor_seed(host_seed(42, "ego"), "front_camera") == 0xBA5AB2879A220B1EULL);

    // And the engines' sequences from a derived seed
    pcg32 pcg{ sensor_seed(host_seed(42, "ego"), "front_camera"), 1 };
    CHECK(pcg() == 0xB1D9CFAFU);
    std::mt19937_64 mt = make_engine(host_seed(42, "ego"));
    CHECK(mt() == 0xD74915FF1A10E255ULL);

    // make_engine is the standard engine seeded with the seed
    std::mt19937_64 standard{ 5489 };
    std::mt19937_64 made = make_engine(5489);
    CHECK(made == standard);
    CHECK(made() == 14514284786278117030ULL); // mt19937_64's first output for its default seed
}

TEST_CASE("random: different inputs give different seeds", "[simulation][unit]")
{
    constexpr std::uint64_t scenario_seed = 42;
    std::set<std::uint64_t> seeds;
    std::size_t count = 0;

    const auto insert = [&](const std::uint64_t seed)
    {
        seeds.insert(seed);
        ++count;
    };

    for (const char* host_name : { "ego", "ego_2", "traffic_1", "traffic_2", "Ego" })
    {
        const std::uint64_t host = host_seed(scenario_seed, host_name);
        insert(host);
        for (const char* sensor : { "front_camera", "rear_camera", "lidar", "gnss" })
        {
            insert(sensor_seed(host, sensor));
        }
        for (step_index step = 0; step < 4; ++step)
        {
            for (std::uint32_t request = 0; request < 4; ++request)
            {
                insert(ideal_objects_seed(host, step, request));
            }
        }
    }
    CHECK(seeds.size() == count);

    // Another scenario seed gives another host seed
    CHECK(host_seed(43, "ego") != host_seed(42, "ego"));

    // The same inputs give the same seeds and sequences
    CHECK(host_seed(scenario_seed, "ego") == host_seed(scenario_seed, std::string{ "ego" }));
    pcg32 a{ sensor_seed(host_seed(scenario_seed, "ego"), "lidar") };
    pcg32 b{ sensor_seed(host_seed(scenario_seed, "ego"), "lidar") };
    for (int i = 0; i < 100; ++i)
    {
        REQUIRE(a() == b());
    }
}
