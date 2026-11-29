#ifndef AVIS_TESTS_WORLD_SENSOR_BENCH_H
#define AVIS_TESTS_WORLD_SENSOR_BENCH_H

// One host's sensors on the synthetic world, without an executor (docs/tasks/19-world.md §19.11): subscriptions through
// subscribe_sensors, the sensor_producer of the run they make, and composed states to produce at. Other hosts add only
// their vehicles.

#include "world/composed_state.h"
#include "world/run_loader.h"
#include "world/sensors/sensor_model_registry.h"
#include "world/sensors/sensor_producer.h"
#include "world/step_wiring.h"
#include "world/subscriptions.h"
#include "world/vehicle_registration.h"
#include "world/visibility.h"

#include "avis/network/framing.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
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

        // A producer of the last subscriptions, with `gpu` for its GPU models
        result<std::unique_ptr<world::sensors::sensor_producer>> producer() const;

        // The run with the last subscriptions, as the wiring sees it; until the next call that changes the bench
        world::wired_run wired() const;

        // Another host, in the group; its index
        std::size_t add_host(world::visibility_group group);

        // A host's registration, its contact mesh empty until a test gives one
        world::registered_vehicle& vehicle(const std::size_t host = 0)
        {
            return vehicles_[host];
        }

        world::loaded_run& run() noexcept
        {
            return run_;
        }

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

        // With every host's vehicle, and the run's actors present at the step
        world::composed_state
            fleet_state(std::uint64_t step, std::vector<network::protocol::vehicle_state> vehicles) const;

        std::shared_ptr<const world::active_set> active_tiles; // in every state
        std::function<std::unique_ptr<world::sensors::sensor_gpu>(const world::wired_run& run)> gpu; // none

    private:
        const world::sensors::sensor_model_registry& registry_;
        world::loaded_run run_;
        std::vector<world::run_host> hosts_;
        std::vector<world::registered_vehicle> vehicles_;
        std::vector<world::run_sensor> sensors_; // host 0's
        mutable std::vector<world::wired_host> wired_hosts_;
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
