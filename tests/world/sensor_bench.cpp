#include "world/sensor_bench.h"

#include "world/synthetic_world.h"

#include "avis/geo/cell_id.h"
#include "avis/simulation/random.h"

#include <array>
#include <utility>

namespace avis::tests
{
    namespace wh = network::protocol::world_host;

    sensor_bench::sensor_bench(const world::sensors::sensor_model_registry& registry) : registry_{ registry }
    {
        const geo::cell_id cell =
            geo::cell_id::containing(geo::geodetic{ .latitude_deg = 49.0094, .longitude_deg = 8.4044 }, 19);
        auto frame = geo::make_run_frame(cell);
        REQUIRE(frame.has_value());
        run_.frame = *frame;
        run_.manifest = synthetic_manifest();
        run_.timestep_ns = bench_step_ns;
        road_ = geo::geodetic_to_anchor(geo::cell_centre_geodetic(cell), frame->anchor) +
                Eigen::Vector3d{ 0.0, 0.0, 162.0 };
        host_.request = synthetic_host("host-a", 0);
        host_.vehicle = world::vehicle_entity(0);
        host_.seed = simulation::host_seed(42, "host-a");
    }

    world::subscription_outcome sensor_bench::subscribe(std::vector<wh::sensor_subscription> sensors)
    {
        world::subscription_outcome outcome = world::subscribe_sensors(
            { .host_id = "host-a", .sensors = std::move(sensors) },
            { .session_id = "0123456789abcdef",
              .world_id = "world-0",
              .host_id = "host-a",
              .host_seed = host_.seed,
              .step_ns = bench_step_ns,
              .registry = &registry_,
              .world = &run_.manifest });
        for (const auto& diagnostic : outcome.reply.diagnostics)
        {
            UNSCOPED_INFO(diagnostic.path << ": " << diagnostic.message);
        }
        REQUIRE(outcome.reply.status == wh::subscribe_status::ok);
        sensors_ = outcome.sensors;
        return outcome;
    }

    result<std::unique_ptr<world::sensors::sensor_producer>> sensor_bench::producer() const
    {
        const std::array hosts{ world::wired_host{ .host = &host_, .vehicle = &vehicle_, .sensors = sensors_ } };
        return world::sensors::sensor_producer::create(
            registry_, { .session_id = "0123456789abcdef", .world_id = "world-0", .run = &run_, .hosts = hosts });
    }

    world::composed_state sensor_bench::state(const std::uint64_t step, network::protocol::vehicle_state vehicle) const
    {
        world::composed_state state{ .step_index = step,
                                     .simulation_time_ns = static_cast<std::int64_t>(step) * bench_step_ns,
                                     .actors = {},
                                     .vehicles = {},
                                     .active_tiles = active_tiles };
        vehicle.simulation_time_ns = state.simulation_time_ns;
        world::composed_vehicle placed{ .host_id = "host-a", .entity = host_.vehicle, .group = { 0 } };
        placed.state = std::move(vehicle);
        state.vehicles.push_back(std::move(placed));
        return state;
    }
} // namespace avis::tests
