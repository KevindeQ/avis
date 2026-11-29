#include "driver_host/sample_decoding.h"

#include "driver_host/model_conversions.h"

#include "avis/network/error.h"
#include "avis/network/framing.h"
#include "avis/threading/parallel_helpers.h"

#include <stdexec/execution.hpp>

#include <exception>
#include <format>
#include <optional>
#include <string>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        namespace wh = network::protocol::world_host;

        std::unexpected<error> invalid(std::string message)
        {
            return std::unexpected{ network::make_error(
                network::protocol_error_kind::invalid_value, std::move(message)) };
        }

        template<typename Message>
        result<decoded_sample> decode_as(const received_sample& sample)
        {
            auto message = network::decode_message<Message>(sample.frame.span());
            if (!message)
            {
                return std::unexpected{ std::move(message).error() };
            }
            return decoded_sample{ .sensor = sample.sensor, .message = std::move(message->second) };
        }

        result<decoded_sample> decode_lidar(const received_sample& sample)
        {
            auto decoded = decode_as<wh::lidar_points>(sample);
            if (!decoded)
            {
                return decoded;
            }
            const auto& points = std::get<wh::lidar_points>(decoded->message);
            if (points.encoding == wh::lidar_encoding::quantized16)
            {
                auto positions = wh::decode_positions(points);
                if (!positions)
                {
                    return std::unexpected{ std::move(positions).error() };
                }
                decoded->positions = std::move(*positions);
            }
            decoded->colors.reserve(points.colors.size());
            for (const network::protocol::color& c : points.colors)
            {
                decoded->colors.push_back({ .r = c.r, .g = c.g, .b = c.b, .a = c.a });
            }
            return decoded;
        }

        const wh::sensor_sample_header& header_of(const decoded_sample& sample)
        {
            return std::visit(
                [](const auto& message) -> const wh::sensor_sample_header& { return message.header; }, sample.message);
        }

        result<decoded_sample> decode_kind(const received_sample& sample, const wh::sensor_kind kind)
        {
            switch (kind)
            {
            case wh::sensor_kind::camera:
                return decode_as<wh::camera_image>(sample);
            case wh::sensor_kind::lidar:
                return decode_lidar(sample);
            case wh::sensor_kind::gnss_imu:
                return decode_as<wh::gnss_imu_record>(sample);
            }
            return invalid("its kind is unknown");
        }

        result<decoded_sample> decode(
            const received_sample& sample,
            const wh::sensor_kind kind,
            const std::uint32_t sensor_id,
            const std::uint64_t step,
            const std::int64_t time_ns)
        {
            auto decoded = decode_kind(sample, kind);
            if (!decoded)
            {
                return decoded;
            }
            const wh::sensor_sample_header& header = header_of(*decoded);
            if (header.sensor_id != sensor_id)
            {
                return invalid(std::format("it's sensor {}'s, not {}'s", header.sensor_id, sensor_id));
            }
            if (header.step_index != step || header.capture_time_ns != time_ns)
            {
                return invalid(
                    std::format(
                        "it's of step {} at {} ns, not of step {} at {} ns",
                        header.step_index,
                        header.capture_time_ns,
                        step,
                        time_ns));
            }
            return decoded;
        }

        model::sample_status status_of(const wh::sample_status status) noexcept
        {
            switch (status)
            {
            case wh::sample_status::ok:
                return model::sample_status::ok;
            case wh::sample_status::no_data:
                return model::sample_status::no_data;
            case wh::sample_status::degraded:
                return model::sample_status::degraded;
            case wh::sample_status::unavailable:
                return model::sample_status::unavailable;
            }
            return model::sample_status::unavailable;
        }

        model::gnss_fix_type fix_of(const wh::gnss_fix_type fix) noexcept
        {
            switch (fix)
            {
            case wh::gnss_fix_type::none:
                return model::gnss_fix_type::none;
            case wh::gnss_fix_type::autonomous:
                return model::gnss_fix_type::autonomous;
            case wh::gnss_fix_type::differential:
                return model::gnss_fix_type::differential;
            case wh::gnss_fix_type::rtk_float:
                return model::gnss_fix_type::rtk_float;
            case wh::gnss_fix_type::rtk_fixed:
                return model::gnss_fix_type::rtk_fixed;
            case wh::gnss_fix_type::dead_reckoning:
                return model::gnss_fix_type::dead_reckoning;
            }
            return model::gnss_fix_type::none;
        }

        model::gnss_imu_record record_of(const wh::gnss_imu_record& record)
        {
            model::gnss_imu_record converted{ .position_wgs84 = record.position_wgs84,
                                              .position_run = record.position_run,
                                              .velocity = record.velocity,
                                              .attitude = record.attitude,
                                              .heading = record.heading,
                                              .angular_rate = record.angular_rate,
                                              .specific_force = record.specific_force,
                                              .position_accuracy = record.position_accuracy,
                                              .velocity_accuracy = record.velocity_accuracy,
                                              .attitude_accuracy = record.attitude_accuracy,
                                              .heading_accuracy = record.heading_accuracy,
                                              .angular_rate_accuracy = record.angular_rate_accuracy,
                                              .specific_force_accuracy = record.specific_force_accuracy,
                                              .fix_type = fix_of(record.fix_type) };
            if (record.raw_imu)
            {
                converted.raw_imu = model::raw_imu{ .angular_rate = record.raw_imu->angular_rate,
                                                    .specific_force = record.raw_imu->specific_force };
            }
            if (record.raw_gnss)
            {
                converted.raw_gnss = model::raw_gnss{ .satellites = record.raw_gnss->satellites,
                                                      .hdop = record.raw_gnss->hdop,
                                                      .vdop = record.raw_gnss->vdop };
            }
            return converted;
        }
    } // namespace

    result<std::vector<decoded_sample>> decode_samples(
        const std::span<const received_sample> samples,
        const std::span<const wh::sensor_subscription> subscriptions,
        const std::span<const wh::subscribed_sensor> sensors,
        const std::uint64_t step,
        const std::int64_t time_ns)
    {
        std::vector<std::optional<result<decoded_sample>>> slots(samples.size());
        if (!samples.empty())
        {
            const auto decode_one = [&](const std::size_t i) noexcept
            {
                const received_sample& sample = samples[i];
                try
                {
                    slots[i] = decode(
                        sample, subscriptions[sample.sensor].kind, sensors[sample.sensor].sensor_id, step, time_ns);
                }
                catch (...)
                {
                    slots[i] = std::unexpected{ make_error(std::current_exception()) };
                }
            };
            const auto joined = threading::sync_wait_result(
                stdexec::bulk(
                    stdexec::schedule(stdexec::get_parallel_scheduler()), stdexec::par, samples.size(), decode_one));
            if (!joined)
            {
                return std::unexpected{ joined.error() };
            }
        }
        std::vector<decoded_sample> decoded;
        decoded.reserve(samples.size());
        for (std::size_t i = 0; i < samples.size(); ++i)
        {
            result<decoded_sample>& slot = slots[i].value();
            if (!slot)
            {
                return invalid(
                    std::format(
                        "sample {} of sensor '{}': {}",
                        samples[i].sequence,
                        sensors[samples[i].sensor].name,
                        slot.error().message));
            }
            decoded.push_back(std::move(*slot));
        }
        return decoded;
    }

    model::sensor_sample_view view_of(const decoded_sample& sample, const std::string_view name)
    {
        const wh::sensor_sample_header& header = header_of(sample);
        model::sensor_sample_view view{ .name = name,
                                        .kind = from_protocol(header.kind),
                                        .model = header.model,
                                        .step_index = header.step_index,
                                        .capture_time_ns = header.capture_time_ns,
                                        .capture_end_time_ns = header.capture_end_time_ns,
                                        .sensor_pose = from_protocol(header.sensor_pose),
                                        .status = status_of(header.status),
                                        .status_message = header.status_message };
        if (view.status == model::sample_status::no_data || view.status == model::sample_status::unavailable)
        {
            return view;
        }
        if (const auto* points = std::get_if<wh::lidar_points>(&sample.message))
        {
            const bool quantized = points->encoding == wh::lidar_encoding::quantized16;
            view.payload = model::lidar_points_view{ .positions = quantized ? sample.positions : points->positions,
                                                     .intensity = points->intensity,
                                                     .ring = points->ring,
                                                     .colors = sample.colors,
                                                     .time_offsets = points->time_offsets,
                                                     .labels = points->labels };
        }
        else if (const auto* record = std::get_if<wh::gnss_imu_record>(&sample.message))
        {
            view.payload = record_of(*record);
        }
        return view;
    }
} // namespace avis::driver_host
