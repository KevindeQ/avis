#ifndef AVIS_TESTS_WORLD_SENSOR_BENCH_H
#define AVIS_TESTS_WORLD_SENSOR_BENCH_H

// One host's sensors on the synthetic world, without an executor (docs/tasks/19-world.md §19.11): subscriptions through
// subscribe_sensors, the sensor_producer of the run they make, and composed states to produce at.

#include "world/composed_state.h"
#include "world/run_loader.h"
#include "world/sensors/sensor_model_registry.h"
#include "world/sensors/sensor_producer.h"
#include "world/step_wiring.h"
#include "world/subscriptions.h"
#include "world/vehicle_registration.h"

#include "avis/network/framing.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace avis::tests
{
    inline constexpr std::int64_t bench_step_ns = 20'000'000;

    class sensor_bench
    {
    public:
        explicit sensor_bench(const world::sensors::sensor_model_registry& registry);

        // The subscriptions, which must be accepted
        world::subscription_outcome subscribe(std::vector<network::protocol::world_host::sensor_subscription> sensors);

        // A producer of the last subscriptions
        result<std::unique_ptr<world::sensors::sensor_producer>> producer() const;

        const geo::run_frame& frame() const noexcept
        {
            return run_.frame;
        }

        // The road's surface at the synthetic world's centre, in the run frame
        Eigen::Vector3d road() const noexcept
        {
            return road_;
        }

        // State k with the host's vehicle, its time set
        world::composed_state state(std::uint64_t step, network::protocol::vehicle_state vehicle) const;

        std::shared_ptr<const world::active_set> active_tiles; // in every state

    private:
        const world::sensors::sensor_model_registry& registry_;
        world::loaded_run run_;
        world::run_host host_;
        world::registered_vehicle vehicle_;
        std::vector<world::run_sensor> sensors_;
        Eigen::Vector3d road_;
    };

    // The sample as its message
    template<typename Message>
    Message decoded(const world::produced_sample& sample)
    {
        auto message = network::decode_message<Message>(sample.frame.span());
        REQUIRE(message.has_value());
        return std::move(message->second);
    }
} // namespace avis::tests

#endif
