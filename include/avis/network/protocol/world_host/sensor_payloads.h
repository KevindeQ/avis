#ifndef AVIS_NETWORK_PROTOCOL_WORLD_HOST_SENSOR_PAYLOADS_H
#define AVIS_NETWORK_PROTOCOL_WORLD_HOST_SENSOR_PAYLOADS_H

// Sensor samples (docs/design/02a-world-host-protocol.md §4.1, §5; docs/tasks/13-network.md §13.12): one message per
// kind, each starting with the common header. Samples use the sample class (32 MiB) and are published, never sent as
// query replies.

#include "avis/error.h"
#include "avis/network/byte_views.h"
#include "avis/network/error.h"
#include "avis/network/protocol/common_types.h"
#include "avis/network/protocol/message_type.h"
#include "avis/network/protocol/world_host/sensors.h"
#include "avis/network/serializer.h"

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace avis::network::protocol::world_host
{
    // ---- The header (02a §5.1)

    enum class sample_status : std::uint8_t
    {
        ok,
        no_data, // a capture was due but produced nothing; still published, so the gap is visible (02a §5.2)
        degraded,
        unavailable
    };

    constexpr enum_range<sample_status> enum_values(sample_status) noexcept
    {
        return { sample_status::ok, sample_status::unavailable };
    }

    struct sensor_sample_header
    {
        std::uint32_t sensor_id = 0;
        sensor_kind kind = sensor_kind::camera; // the message's kind; anything else is invalid_value
        std::string model;
        std::uint64_t step_index = 0;
        std::int64_t capture_time_ns = 0; // always t_k
        std::optional<std::int64_t> capture_end_time_ns; // sweeps and rolling shutters
        pose sensor_pose; // the sensor frame in the run frame
        sample_status status = sample_status::ok;
        std::string status_message;

        template<typename View>
        void serialize(View& view)
        {
            view.field(sensor_id);
            view.field(kind);
            view.field(model);
            view.field(step_index);
            view.field(capture_time_ns);
            view.field(capture_end_time_ns);
            view.field(sensor_pose);
            view.field(status);
            view.field(status_message);
        }
    };

    namespace detail
    {
        // The header of a kind's message; a header of another kind is invalid_value both ways
        template<typename View>
        void field_header(View& view, sensor_sample_header& header, const sensor_kind expected)
        {
            view.field(header);
            if (view.ok() && header.kind != expected)
            {
                view.fail(protocol_error_kind::invalid_value, "a sensor sample whose header names another kind");
            }
        }
    } // namespace detail

    // ---- camera (02a §4.1, §5.4)

    struct camera_image
    {
        static constexpr message_type type = message_type::camera_image;

        sensor_sample_header header{ .kind = sensor_kind::camera };
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        pixel_format format = pixel_format::rgb8;
        image_encoding encoding = image_encoding::raw;
        std::uint32_t row_stride = 0; // raw: bytes per row, at least width × bytes_per_pixel; 0 otherwise
        std::vector<std::uint8_t> data; // raw: row_stride × height bytes; else the encoded file
        camera_calibration calibration; // the calibration actually used

        template<typename View>
        void serialize(View& view)
        {
            detail::field_header(view, header, sensor_kind::camera);
            view.field(width);
            view.field(height);
            view.field(format);
            view.field(encoding);
            view.field(row_stride);
            view.field(data);
            view.field(calibration);
        }
    };

    // Pixels in rows of width × bytes_per_pixel(format) bytes, with no padding
    struct decoded_image
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        pixel_format format = pixel_format::rgb8;
        std::vector<std::uint8_t> pixels;
    };

    // The pixels of a raw or qoi image, identical for both: --record-hashes hashes these (02a §5.4). A raw image's
    // data must be row_stride × height bytes; a qoi image must be rgb8 or rgba8 and match its width and height.
    // png and jpeg are invalid_value: their consumers decode them with WIC (see the task's open points).
    result<decoded_image> decode_pixels(const camera_image& image);

    // ---- lidar (02a §4.1, §5.5): points in the sensor frame

    using quantized_position = Eigen::Matrix<std::int16_t, 3, 1>;

    inline constexpr float default_lidar_scale = 0.005f; // 5 mm: ±163 m

    // On the wire: the header, the encoding, scale, point_count and channels, then the positions block in the
    // encoding's type, then one block per present channel in bit order, each of point_count elements and no count of
    // its own. The vectors of absent channels and of the other encoding stay empty; writing a non-empty one is
    // invalid_value.
    struct lidar_points
    {
        static constexpr message_type type = message_type::lidar_points;

        sensor_sample_header header{ .kind = sensor_kind::lidar };
        lidar_encoding encoding = lidar_encoding::quantized16;
        float scale = default_lidar_scale; // m per quantized16 unit
        std::uint32_t point_count = 0;
        lidar_channels channels = lidar_channels::none;
        std::vector<Eigen::Vector3f> positions; // float32
        std::vector<quantized_position> quantized_positions; // quantized16
        std::vector<std::uint8_t> intensity;
        std::vector<std::uint8_t> ring;
        std::vector<color> colors;
        std::vector<std::int32_t> time_offsets; // ns from capture_time_ns
        std::vector<std::uint16_t> labels;

        template<typename View>
        void serialize(View& view)
        {
            detail::field_header(view, header, sensor_kind::lidar);
            view.field(encoding);
            view.field(scale);
            view.field(point_count);
            view.field(channels);
            if (!view.ok())
            {
                return;
            }
            const bool quantized = encoding == lidar_encoding::quantized16;
            block(view, positions, !quantized);
            block(view, quantized_positions, quantized);
            block(view, intensity, has_flag(channels, lidar_channels::intensity));
            block(view, ring, has_flag(channels, lidar_channels::ring));
            block(view, colors, has_flag(channels, lidar_channels::color));
            block(view, time_offsets, has_flag(channels, lidar_channels::time_offset));
            block(view, labels, has_flag(channels, lidar_channels::label));
        }

    private:
        template<typename View, typename T>
        void block(View& view, std::vector<T>& elements, const bool present)
        {
            if (present)
            {
                view.field(bulk_block{ elements, point_count });
            }
            else if constexpr (View::is_reader)
            {
                elements.clear();
            }
            else if (!elements.empty())
            {
                view.fail(
                    protocol_error_kind::invalid_value,
                    "a lidar block that its encoding or channel mask leaves out isn't empty");
            }
        }
    };

    // Positions within scale / 2 of their originals; invalid_value for a non-finite or out-of-range coordinate
    // (|v| / scale must round into an i16) or a scale that isn't positive
    result<std::vector<quantized_position>>
        quantize_positions(std::span<const Eigen::Vector3f> positions, float scale = default_lidar_scale);

    // The positions in metres, whatever the encoding; invalid_value when the block's size isn't point_count
    result<std::vector<Eigen::Vector3f>> decode_positions(const lidar_points& points);

    // A present channel's block as bytes (point_count elements of its type), empty when it's absent. channel names one
    // channel, not a mask.
    std::span<const std::byte> channel(const lidar_points& points, lidar_channels channel);

    // ---- gnss_imu (02a §4.1): a navigation record

    enum class gnss_fix_type : std::uint8_t
    {
        none,
        autonomous,
        differential,
        rtk_float,
        rtk_fixed,
        dead_reckoning
    };

    constexpr enum_range<gnss_fix_type> enum_values(gnss_fix_type) noexcept
    {
        return { gnss_fix_type::none, gnss_fix_type::dead_reckoning };
    }

    // The IMU's own measurements in its sensor frame, before compensation
    struct raw_imu
    {
        Eigen::Vector3d angular_rate = Eigen::Vector3d::Zero(); // rad/s
        Eigen::Vector3d specific_force = Eigen::Vector3d::Zero(); // m/s²

        template<typename View>
        void serialize(View& view)
        {
            view.field(angular_rate);
            view.field(specific_force);
        }
    };

    struct raw_gnss
    {
        std::uint8_t satellites = 0;
        float hdop = 0.0f;
        float vdop = 0.0f;

        template<typename View>
        void serialize(View& view)
        {
            view.field(satellites);
            view.field(hdop);
            view.field(vdop);
        }
    };

    // Accuracies are 1σ, in the value's units and frame
    struct gnss_imu_record
    {
        static constexpr message_type type = message_type::gnss_imu_record;

        sensor_sample_header header{ .kind = sensor_kind::gnss_imu };
        Eigen::Vector3d position_wgs84 = Eigen::Vector3d::Zero(); // latitude, longitude (deg), ellipsoidal height (m)
        Eigen::Vector3d position_run = Eigen::Vector3d::Zero(); // run frame
        Eigen::Vector3d velocity = Eigen::Vector3d::Zero(); // m/s, run frame
        Eigen::Quaterniond attitude = Eigen::Quaterniond::Identity(); // body to run frame
        double heading = 0.0; // rad, compass: clockwise from north
        Eigen::Vector3d angular_rate = Eigen::Vector3d::Zero(); // rad/s, body frame
        Eigen::Vector3d specific_force = Eigen::Vector3d::Zero(); // m/s², body frame
        Eigen::Vector3f position_accuracy = Eigen::Vector3f::Zero(); // m, east, north, up
        Eigen::Vector3f velocity_accuracy = Eigen::Vector3f::Zero();
        Eigen::Vector3f attitude_accuracy = Eigen::Vector3f::Zero(); // rad, roll, pitch, yaw
        float heading_accuracy = 0.0f;
        Eigen::Vector3f angular_rate_accuracy = Eigen::Vector3f::Zero();
        Eigen::Vector3f specific_force_accuracy = Eigen::Vector3f::Zero();
        gnss_fix_type fix_type = gnss_fix_type::none;
        std::optional<world_host::raw_imu> raw_imu;
        std::optional<world_host::raw_gnss> raw_gnss;

        template<typename View>
        void serialize(View& view)
        {
            detail::field_header(view, header, sensor_kind::gnss_imu);
            view.field(position_wgs84);
            view.field(position_run);
            view.field(velocity);
            view.field(attitude);
            view.field(heading);
            view.field(angular_rate);
            view.field(specific_force);
            view.field(position_accuracy);
            view.field(velocity_accuracy);
            view.field(attitude_accuracy);
            view.field(heading_accuracy);
            view.field(angular_rate_accuracy);
            view.field(specific_force_accuracy);
            view.field(fix_type);
            view.field(raw_imu);
            view.field(raw_gnss);
        }
    };
} // namespace avis::network::protocol::world_host

#endif
