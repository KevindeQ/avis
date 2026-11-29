#include "world/sensors/sensor_producer.h"

#include "avis/network/framing.h"

#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace avis::world::sensors
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        using cpu_model = std::unique_ptr<cpu_sensor_model>;
        using gpu_model = std::unique_ptr<gpu_sensor_model>;

        geo::rigid_transform to_transform(const protocol::pose& pose)
        {
            return { .translation = pose.position, .rotation = pose.orientation.cast<double>().normalized() };
        }

        protocol::pose to_pose(const geo::rigid_transform& transform)
        {
            return { .position = transform.translation, .orientation = transform.rotation.cast<float>().normalized() };
        }

        sample_payload empty_payload(const wh::sensor_kind kind)
        {
            switch (kind)
            {
            case wh::sensor_kind::camera:
                return wh::camera_image{};
            case wh::sensor_kind::lidar:
                return wh::lidar_points{};
            case wh::sensor_kind::gnss_imu:
                return wh::gnss_imu_record{};
            }
            return wh::gnss_imu_record{};
        }

        // Fails for a payload of another kind than the header's
        result<network::message_buffer>
            framed(sample_payload payload, const wh::sensor_sample_header& header, const std::uint64_t sequence)
        {
            return std::visit(
                [&](auto& message)
                {
                    message.header = header;
                    return network::encode_message(sequence, message);
                },
                payload);
        }

        // A capture due in this step
        struct due_capture
        {
            std::size_t host = 0;
            std::size_t sensor = 0; // in the host's
            sensor_capture capture;
            sensor_output output;
        };
    } // namespace

    geo::rigid_transform sensor_pose(const run_sensor& sensor, const protocol::pose& vehicle)
    {
        const geo::rigid_transform mount = to_transform(sensor.mount);
        return sensor.pose_binding == wh::pose_binding::world ? mount : to_transform(vehicle) * mount;
    }

    result<std::unique_ptr<sensor_producer>> sensor_producer::create(
        const sensor_model_registry& registry, const wired_run& run, std::unique_ptr<sensor_gpu> gpu)
    {
        std::unique_ptr<sensor_producer> producer{ new sensor_producer{ std::move(gpu) } };
        for (const wired_host& host : run.hosts)
        {
            auto& sensors = producer->hosts_.emplace_back();
            for (const run_sensor& sensor : host.sensors)
            {
                const std::string who = std::format("host {}'s sensor '{}'", host.host->request.host_id, sensor.name);
                const auto fail = [&](const std::string_view why) -> std::unexpected<error>
                {
                    return std::unexpected{ make_error(
                        generic_error_kind::logic_error,
                        std::format("{}: the model '{}' {}", who, sensor.model, why)) };
                };
                const sensor_model_registry::entry* entry = registry.find(sensor.model);
                if (entry == nullptr || !entry->descriptor.create)
                {
                    return fail("can't be created");
                }
                auto model = entry->descriptor.create(
                    { .sensor = sensor,
                      .frame = run.run->frame,
                      .world = run.run->manifest,
                      .run = *run.run,
                      .timestep_ns = run.run->timestep_ns });
                if (!model)
                {
                    error failure = std::move(model).error();
                    failure.message = std::format("{}: {}", who, failure.message);
                    return std::unexpected{ std::move(failure) };
                }
                if (producer->gpu_ == nullptr && std::holds_alternative<gpu_model>(*model))
                {
                    return fail("needs the GPU, and the run's sensors have none");
                }
                sensors.push_back({ .subscription = sensor, .model = std::move(*model) });
            }
        }
        return producer;
    }

    result<sensor_step> sensor_producer::produce(const composed_state& state)
    {
        std::vector<due_capture> due; // in host-index and sensor order
        bool any_gpu = false;
        for (std::size_t host = 0; host < hosts_.size(); ++host)
        {
            for (std::size_t i = 0; i < hosts_[host].size(); ++i)
            {
                const producing_sensor& sensor = hosts_[host][i];
                if (!sensor.subscription.schedule.captures(state.step_index))
                {
                    continue;
                }
                due.push_back(
                    { .host = host,
                      .sensor = i,
                      .capture = { .state = state,
                                   .previous = previous_ ? &*previous_ : nullptr,
                                   .host_index = host,
                                   .pose = sensor_pose(sensor.subscription, state.vehicles[host].state.pose) },
                      .output = {} });
                any_gpu = any_gpu || std::holds_alternative<gpu_model>(sensor.model);
            }
        }

        if (any_gpu)
        {
            auto submitted = gpu_->submit(
                state,
                [&](const sensor_pass& pass) -> result<void>
                {
                    for (const due_capture& d : due)
                    {
                        if (const auto* model = std::get_if<gpu_model>(&hosts_[d.host][d.sensor].model))
                        {
                            if (auto recorded = (*model)->record_gpu_work(d.capture, pass); !recorded)
                            {
                                return recorded;
                            }
                        }
                    }
                    return {};
                });
            if (!submitted)
            {
                return std::unexpected{ std::move(submitted).error() };
            }
        }

        sensor_step step;
        for (due_capture& d : due)
        {
            const producing_sensor& producing = hosts_[d.host][d.sensor];
            const run_sensor& sensor = producing.subscription;
            const composed_vehicle& vehicle = state.vehicles[d.host];
            const auto* cpu = std::get_if<cpu_model>(&producing.model);
            auto produced =
                cpu != nullptr ? (*cpu)->produce(d.capture) : std::get<gpu_model>(producing.model)->finish(d.capture);
            auto frame = produced.and_then(
                [&](sensor_output& output) -> result<network::message_buffer>
                {
                    if (!output.payload)
                    {
                        output.status = wh::sample_status::no_data;
                    }
                    const wh::sensor_sample_header header{ .sensor_id = sensor.sensor_id,
                                                           .kind = sensor.kind,
                                                           .model = sensor.model,
                                                           .step_index = state.step_index,
                                                           .capture_time_ns = state.simulation_time_ns,
                                                           .capture_end_time_ns = std::nullopt,
                                                           .sensor_pose = to_pose(output.pose.value_or(d.capture.pose)),
                                                           .status = output.status,
                                                           .status_message = output.status_message };
                    return framed(
                        output.payload ? std::move(*output.payload) : empty_payload(sensor.kind),
                        header,
                        producing.next_sequence);
                });
            if (!frame)
            {
                error failure = std::move(frame).error();
                failure.message =
                    std::format("host {}'s sensor '{}': {}", vehicle.host_id, sensor.name, failure.message);
                return std::unexpected{ std::move(failure) };
            }
            step.samples.push_back({ .key = sensor.key, .frame = std::move(*frame) });
            d.output = std::move(*produced);

            const auto mark = [&](const protocol::timeline_event_kind kind, const std::string_view message)
            {
                step.events.push_back(
                    { .kind = kind,
                      .host_id = vehicle.host_id,
                      .entity = vehicle.entity,
                      .other = protocol::no_entity,
                      .name = sensor.name,
                      .message = std::format("{}'s sensor '{}': {}", vehicle.host_id, sensor.name, message) });
            };
            const std::string& message = d.output.status_message;
            if (d.output.status != producing.status && d.output.status == wh::sample_status::no_data)
            {
                mark(
                    protocol::timeline_event_kind::sensor_no_data,
                    message.empty() ? std::string_view{ "no data" } : message);
            }
            if (d.output.status != producing.status && d.output.status == wh::sample_status::degraded)
            {
                mark(
                    protocol::timeline_event_kind::sensor_degraded,
                    message.empty() ? std::string_view{ "degraded" } : message);
            }
            for (const std::string& warning : d.output.warnings)
            {
                mark(protocol::timeline_event_kind::warning, warning);
            }
        }

        // Nothing can fail any more: the statuses and sequences move
        for (const std::vector<producing_sensor>& host : hosts_)
        {
            auto& ranges = step.ranges.emplace_back();
            for (const producing_sensor& sensor : host)
            {
                ranges.push_back(
                    { .sensor_id = sensor.subscription.sensor_id,
                      .first = sensor.next_sequence,
                      .end = sensor.next_sequence });
            }
        }
        for (const due_capture& d : due)
        {
            producing_sensor& sensor = hosts_[d.host][d.sensor];
            sensor.status = d.output.status;
            step.ranges[d.host][d.sensor].end = ++sensor.next_sequence;
        }
        previous_ = state;
        return step;
    }
} // namespace avis::world::sensors
