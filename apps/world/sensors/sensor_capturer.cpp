#include "world/sensors/sensor_capturer.h"

#include "world/geometry/two_level_bvh.h"
#include "world/sensors/sample_framing.h"
#include "world/subscriptions.h"

#include "avis/log.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <string_view>
#include <utility>
#include <variant>

namespace avis::world::sensors
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        // The subscription a capture is checked as
        constexpr std::string_view capture_host = "capture";

        capture_outcome refused(const wh::request_status status, std::string path, std::string message)
        {
            capture_outcome outcome{ .status = status };
            outcome.diagnostics.push_back(
                { .severity = protocol::severity::error, .path = std::move(path), .message = std::move(message) });
            return outcome;
        }

        // "capture.sensors[0].parameters.range" → "parameters.range"; the pose is the mount
        std::string request_path(std::string path)
        {
            constexpr std::string_view prefix = "capture.sensors[0]";
            if (path.starts_with(prefix))
            {
                path.erase(0, prefix.size());
                if (path.starts_with('.'))
                {
                    path.erase(0, 1);
                }
            }
            return path == "mount" ? "world_pose" : path;
        }
    } // namespace

    mesh_check check_against_mesh(
        const wh::lidar_points& points, const geo::rigid_transform& sensor_pose, const geometry::two_level_bvh& bvh)
    {
        mesh_check check;
        const std::size_t count = points.point_count;
        const std::size_t stride = std::max<std::size_t>(1, (count + mesh_check_rays - 1) / mesh_check_rays);
        struct sum
        {
            std::size_t rays = 0;
            double distance = 0.0;
        };
        std::map<geo::cell_id, sum> tiles;
        double total = 0.0;
        std::size_t hits = 0;
        for (std::size_t i = 0; i < count; i += stride)
        {
            const Eigen::Vector3d point =
                points.encoding == wh::lidar_encoding::float32 ?
                    Eigen::Vector3d{ points.positions[i].cast<double>() } :
                    Eigen::Vector3d{ static_cast<double>(points.scale) * points.quantized_positions[i].cast<double>() };
            const double distance = point.norm();
            if (distance < 0.1)
            {
                continue;
            }
            ++check.rays;
            const auto hit = bvh.intersect(
                { .origin = sensor_pose.translation,
                  .direction = sensor_pose.rotation * (point / distance),
                  .t_min = 0.0,
                  .t_max = distance + mesh_check_reach_m },
                {});
            if (!hit)
            {
                ++check.missing;
                continue;
            }
            const double apart = std::abs(hit->hit.distance - distance);
            ++hits;
            total += apart;
            const geometry::bvh_instance& instance = bvh.instances()[hit->instance];
            if (instance.kind == geometry::instance_kind::tile)
            {
                sum& tile = tiles[instance.tile];
                ++tile.rays;
                tile.distance += apart;
            }
        }
        check.mean_distance_m = hits == 0 ? 0.0 : total / static_cast<double>(hits);
        for (const auto& [tile, measured] : tiles)
        {
            check.worst.push_back(
                { .tile = tile,
                  .rays = measured.rays,
                  .mean_distance_m = measured.distance / static_cast<double>(measured.rays) });
        }
        std::ranges::stable_sort(check.worst, std::ranges::greater{}, &mesh_check::tile::mean_distance_m);
        check.worst.resize(std::min<std::size_t>(3, check.worst.size()));
        return check;
    }

    sensor_capturer::sensor_capturer(
        const sensor_model_registry& registry,
        tile_source& tiles,
        const wired_run& run,
        std::shared_ptr<sensor_gpu> gpu) :
        registry_{ registry },
        tiles_{ tiles },
        run_{ *run.run },
        session_id_{ run.session_id },
        world_id_{ run.world_id },
        gpu_{ std::move(gpu) }
    {
        shapes_.actors = actor_boxes(run_.actors);
        for (const wired_host& host : run.hosts)
        {
            shapes_.vehicles.push_back(host.vehicle->contact_bvh);
        }
    }

    result<std::shared_ptr<const active_set>>
        sensor_capturer::tiles_around(const geo::rigid_transform& pose, const double radius_m)
    {
        auto around = std::make_shared<active_set>(active_set{ .radius_m = radius_m });
        for (const geo::cell_id tile : tiles_.tiles_near(pose.translation, radius_m))
        {
            auto handle = tiles_.read_now(tile);
            if (!handle)
            {
                return std::unexpected{ std::move(handle).error() };
            }
            around->tiles.push_back(std::move(*handle));
        }
        return around;
    }

    capture_outcome sensor_capturer::capture(const wh::capture_request& request, const composed_state& committed)
    {
        // As a subscription with the world binding, on nobody's vehicle
        subscription_outcome checked = subscribe_sensors(
            { .host_id = std::string{ capture_host },
              .sensors = { { .name = std::string{ capture_host },
                             .kind = request.kind,
                             .model = request.model,
                             .pose_binding = wh::pose_binding::world,
                             .mount = request.world_pose,
                             .kind_parameters = request.kind_parameters,
                             .parameters = request.parameters } } },
            { .session_id = session_id_,
              .world_id = world_id_,
              .host_id = std::string{ capture_host },
              .host_seed = run_.random_seed,
              .step_ns = run_.timestep_ns,
              .registry = &registry_,
              .world = &run_.manifest });
        capture_outcome outcome;
        const auto add = [&](std::vector<protocol::diagnostic>& diagnostics)
        {
            for (protocol::diagnostic& d : diagnostics)
            {
                d.path = request_path(std::move(d.path));
                outcome.diagnostics.push_back(std::move(d));
            }
        };
        if (checked.reply.status != wh::subscribe_status::ok)
        {
            outcome.status = wh::request_status::invalid_request;
            add(checked.reply.diagnostics);
            return outcome;
        }
        add(checked.reply.sensors.front().diagnostics);
        const run_sensor& sensor = checked.sensors.front();

        const geo::rigid_transform pose{ .translation = request.world_pose.position,
                                         .rotation = request.world_pose.orientation.cast<double>().normalized() };
        composed_state state = committed;
        if (sensor.radius_m)
        {
            auto around = tiles_around(pose, *sensor.radius_m);
            if (!around)
            {
                return refused(
                    wh::request_status::failed,
                    {},
                    std::format("a tile around the capture didn't load: {}", around.error().message));
            }
            state.active_tiles = std::move(*around);
        }

        auto model = registry_.find(sensor.model)
                         ->descriptor.create(
                             { .sensor = sensor,
                               .frame = run_.frame,
                               .world = run_.manifest,
                               .run = run_,
                               .timestep_ns = run_.timestep_ns });
        if (!model)
        {
            return refused(wh::request_status::failed, "model", model.error().message);
        }
        const sensor_capture due{ .state = state, .host_index = state.vehicles.size(), .pose = pose };
        result<sensor_output> output;
        if (auto* const cpu = std::get_if<std::unique_ptr<cpu_sensor_model>>(&*model))
        {
            output = (*cpu)->produce(due);
        }
        else
        {
            if (!gpu_)
            {
                return refused(wh::request_status::failed, "model", "it needs the GPU, and the run has none");
            }
            gpu_sensor_model& gpu_model = *std::get<std::unique_ptr<gpu_sensor_model>>(*model);
            auto submitted =
                gpu_->submit(state, [&](const sensor_pass& pass) { return gpu_model.record_gpu_work(due, pass); });
            if (!submitted)
            {
                return refused(wh::request_status::failed, {}, submitted.error().message);
            }
            output = gpu_model.finish(due);
        }
        auto framed = std::move(output).and_then([&](sensor_output&& produced)
                                                 { return frame_sample(produced, sensor, state, pose, 0); });
        if (!framed)
        {
            return refused(wh::request_status::failed, {}, framed.error().message);
        }
        outcome.sample = std::move(*framed);
        if (request.recorded_frame)
        {
            add_recorded(request, pose, state, outcome);
        }
        return outcome;
    }

    void sensor_capturer::add_recorded(
        const wh::capture_request& request,
        const geo::rigid_transform& pose,
        const composed_state& state,
        capture_outcome& outcome)
    {
        const auto warn = [&](std::string message)
        {
            outcome.diagnostics.push_back(
                { .severity = protocol::severity::warning, .path = "recorded_frame", .message = std::move(message) });
        };
        for (const sensor_model_registry::entry& entry : registry_.entries())
        {
            if (!entry.descriptor.recorded || entry.descriptor.info.kind != request.kind)
            {
                continue;
            }
            auto recorded = entry.descriptor.recorded(
                { .run = run_,
                  .simulation_time_ns = state.simulation_time_ns,
                  .pose = pose,
                  .kind_parameters = request.kind_parameters });
            if (!recorded || !recorded->payload)
            {
                warn(recorded ? std::move(recorded->status_message) : std::move(recorded).error().message);
                return;
            }
            if (const auto* points = std::get_if<wh::lidar_points>(&*recorded->payload))
            {
                const mesh_check check =
                    check_against_mesh(*points, recorded->pose.value_or(pose), build_step_bvh(state, shapes_));
                std::string worst;
                for (const mesh_check::tile& tile : check.worst)
                {
                    worst += std::format(
                        "{}{} {:.3f} m ({} rays)",
                        worst.empty() ? "" : ", ",
                        tile.tile.to_string(),
                        tile.mean_distance_m,
                        tile.rays);
                }
                log::get("world")->info(
                    "capture at step {}: {:.2f}% of {} recorded returns meet no mesh, the others are {:.3f} m from it "
                    "on average; worst tiles: {}",
                    state.step_index,
                    100.0 * check.missing_rate(),
                    check.rays,
                    check.mean_distance_m,
                    worst.empty() ? "none" : worst);
            }
            const run_sensor sensor{ .kind = request.kind, .model = entry.descriptor.info.name };
            auto framed = frame_sample(*recorded, sensor, state, pose, 0);
            if (!framed)
            {
                warn(std::move(framed).error().message);
                return;
            }
            outcome.recorded = std::move(*framed);
            return;
        }
        warn("no sensor model serves recordings of this kind");
    }
} // namespace avis::world::sensors
