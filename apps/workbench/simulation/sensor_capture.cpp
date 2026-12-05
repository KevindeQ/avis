#include "simulation/sensor_capture.h"

#include "avis/threading/parallel_helpers.h"

#include <stdexec/execution.hpp>

#include <utility>

namespace avis::workbench::simulation
{
    namespace
    {
        namespace world_host = network::protocol::world_host;

        result<scene::components::geometry_chunk> points_chunk(
            const world_host::lidar_points& points, const std::uint32_t id, const std::array<std::uint8_t, 4>& color)
        {
            auto positions = world_host::decode_positions(points);
            if (!positions)
            {
                return std::unexpected{ std::move(positions).error() };
            }
            scene::components::geometry_chunk chunk{ .id = id,
                                                     .topology = scene::components::geometry_topology::points };
            chunk.style.lit = false;
            chunk.style.point_size = 0.06f;
            // Around the sensor, so the positions stay small: the sensor frame turned into the world's
            const world_host::sensor_sample_header& header = points.header;
            chunk.origin = header.sensor_pose.position;
            chunk.positions.reserve(positions->size());
            for (const Eigen::Vector3f& position : *positions)
            {
                chunk.positions.push_back(header.sensor_pose.orientation * position);
            }
            chunk.colors.assign(chunk.positions.size(), color);
            return chunk;
        }
    } // namespace

    network::protocol::world_host::capture_request lidar_capture_request(
        std::string model, const network::protocol::pose& world_pose, std::string parameters, const bool recorded_frame)
    {
        return { .kind = world_host::sensor_kind::lidar,
                 .model = std::move(model),
                 .world_pose = world_pose,
                 .kind_parameters = world_host::default_kind_parameters(world_host::sensor_kind::lidar),
                 .parameters = std::move(parameters),
                 .recorded_frame = recorded_frame };
    }

    any_sender_of<capture_result>
        request_capture(std::shared_ptr<world_endpoint> world, network::protocol::world_host::capture_request request)
    {
        if (world == nullptr)
        {
            return stdexec::just_error(make_error(generic_error_kind::logic_error, "there's no World to capture from"));
        }
        any_sender_of<world_host::capture_reply> asked = world->capture(request);
        return std::move(asked) |
               stdexec::let_value(
                   [world](world_host::capture_reply& reply) -> any_sender_of<capture_result>
                   {
                       if (reply.status != world_host::request_status::ok)
                       {
                           return stdexec::just(capture_result{ .reply = std::move(reply) });
                       }
                       any_sender_of<world_host::lidar_points> sample = world->capture_lidar(reply.sample_key);
                       if (!reply.recorded_key)
                       {
                           return std::move(sample) |
                                  stdexec::then(
                                      [reply = std::move(reply)](world_host::lidar_points points) mutable noexcept
                                      {
                                          return capture_result{ .reply = std::move(reply),
                                                                 .sample = std::move(points) };
                                      });
                       }
                       any_sender_of<world_host::lidar_points> recorded = world->capture_lidar(*reply.recorded_key);
                       return stdexec::when_all(std::move(sample), std::move(recorded)) |
                              stdexec::then(
                                  [reply = std::move(reply)](
                                      world_host::lidar_points points, world_host::lidar_points frame) mutable noexcept
                                  {
                                      return capture_result{ .reply = std::move(reply),
                                                             .sample = std::move(points),
                                                             .recorded = std::move(frame) };
                                  });
                   }) |
               threading::into_internal_error();
    }

    result<scene::components::belief_geometry> capture_geometry(const capture_result& result)
    {
        scene::components::belief_geometry geometry;
        if (result.sample)
        {
            auto chunk = points_chunk(*result.sample, 0, synthetic_points_color);
            if (!chunk)
            {
                return std::unexpected{ std::move(chunk).error() };
            }
            geometry.replace(std::move(*chunk));
        }
        if (result.recorded)
        {
            auto chunk = points_chunk(*result.recorded, 1, recorded_points_color);
            if (!chunk)
            {
                return std::unexpected{ std::move(chunk).error() };
            }
            geometry.replace(std::move(*chunk));
        }
        return geometry;
    }
} // namespace avis::workbench::simulation
