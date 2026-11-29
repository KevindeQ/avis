#include "world/sensor_bench.h"

#include "world/synthetic_world.h"

#include "avis/geo/cell_id.h"
#include "avis/simulation/random.h"

#include <format>
#include <string>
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
        (void)add_host({ 0 });
    }

    std::size_t sensor_bench::add_host(const world::visibility_group group)
    {
        const std::size_t index = hosts_.size();
        const std::string id = std::format("host-{}", static_cast<char>('a' + index));
        world::run_host host;
        host.request = synthetic_host(id, static_cast<std::uint8_t>(index));
        host.vehicle = world::vehicle_entity(static_cast<std::uint8_t>(index));
        host.group = group;
        host.seed = simulation::host_seed(42, id);
        hosts_.push_back(std::move(host));
        vehicles_.emplace_back();
        return index;
    }

    world::subscription_outcome sensor_bench::subscribe(std::vector<wh::sensor_subscription> sensors)
    {
        world::subscription_outcome outcome = world::subscribe_sensors(
            { .host_id = "host-a", .sensors = std::move(sensors) },
            { .session_id = "0123456789abcdef",
              .world_id = "world-0",
              .host_id = "host-a",
              .host_seed = hosts_[0].seed,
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
        const world::wired_run run = wired();
        return world::sensors::sensor_producer::create(registry_, run, gpu ? gpu(run) : nullptr);
    }

    world::wired_run sensor_bench::wired() const
    {
        wired_hosts_.clear();
        for (std::size_t i = 0; i < hosts_.size(); ++i)
        {
            wired_hosts_.push_back({ .host = &hosts_[i], .vehicle = &vehicles_[i] });
        }
        wired_hosts_[0].sensors = sensors_;
        return { .session_id = "0123456789abcdef", .world_id = "world-0", .run = &run_, .hosts = wired_hosts_ };
    }

    world::composed_state sensor_bench::state(const std::uint64_t step, network::protocol::vehicle_state vehicle) const
    {
        return fleet_state(step, std::vector{ std::move(vehicle) });
    }

    world::composed_state sensor_bench::fleet_state(
        const std::uint64_t step, std::vector<network::protocol::vehicle_state> vehicles) const
    {
        REQUIRE(vehicles.size() == hosts_.size());
        world::composed_state state{ .step_index = step,
                                     .simulation_time_ns = static_cast<std::int64_t>(step) * bench_step_ns,
                                     .actors = {},
                                     .vehicles = {},
                                     .active_tiles = active_tiles };
        state.actors = run_.actors.at(state.simulation_time_ns);
        for (std::size_t i = 0; i < hosts_.size(); ++i)
        {
            vehicles[i].simulation_time_ns = state.simulation_time_ns;
            world::composed_vehicle placed{ .host_id = hosts_[i].request.host_id,
                                            .entity = hosts_[i].vehicle,
                                            .group = hosts_[i].group };
            placed.state = std::move(vehicles[i]);
            state.vehicles.push_back(std::move(placed));
        }
        return state;
    }
} // namespace avis::tests
