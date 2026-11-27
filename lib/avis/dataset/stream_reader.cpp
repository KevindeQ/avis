#include "avis/dataset/stream_reader.h"

#include "little_endian.h"

#include <cstddef>
#include <cstdint>

namespace avis::dataset
{
    using detail::byte_cursor;

    frame_record frame_record::decode(const std::span<const std::byte> bytes) noexcept
    {
        byte_cursor cursor{ bytes };
        frame_record record;
        record.timestamp_ns = cursor.next<std::int64_t>();
        record.has_pose = cursor.next<std::uint8_t>() != 0;
        return record;
    }

    geo::rigid_transform pose_record::pose() const noexcept
    {
        return geo::rigid_transform::from_matrix(transform.leftCols<3>(), transform.col(3));
    }

    pose_record pose_record::decode(const std::span<const std::byte> bytes) noexcept
    {
        byte_cursor cursor{ bytes };
        pose_record record;
        record.timestamp_ns = cursor.next<std::int64_t>();
        for (Eigen::Index row = 0; row < 3; ++row)
        {
            for (Eigen::Index column = 0; column < 4; ++column)
            {
                record.transform(row, column) = cursor.next<double>();
            }
        }
        record.quality = cursor.next<std::uint8_t>();
        for (float& sigma : record.sigma)
        {
            sigma = cursor.next<float>();
        }
        return record;
    }

    ins_record ins_record::decode(const std::span<const std::byte> bytes) noexcept
    {
        byte_cursor cursor{ bytes };
        ins_record record;
        record.timestamp_ns = cursor.next<std::int64_t>();
        for (double* field : {
                 &record.latitude_deg,
                 &record.longitude_deg,
                 &record.altitude_m,
                 &record.roll,
                 &record.pitch,
                 &record.yaw,
                 &record.velocity_north,
                 &record.velocity_east,
                 &record.velocity_forward,
                 &record.velocity_left,
                 &record.velocity_up,
                 &record.acceleration_x,
                 &record.acceleration_y,
                 &record.acceleration_z,
                 &record.acceleration_forward,
                 &record.acceleration_left,
                 &record.acceleration_up,
                 &record.angular_rate_x,
                 &record.angular_rate_y,
                 &record.angular_rate_z,
                 &record.angular_rate_forward,
                 &record.angular_rate_left,
                 &record.angular_rate_up,
                 &record.accuracy_position,
                 &record.accuracy_velocity,
             })
        {
            *field = cursor.next<double>();
        }
        for (std::int32_t* field : {
                 &record.navigation_status,
                 &record.number_of_satellites,
                 &record.position_mode,
                 &record.velocity_mode,
                 &record.orientation_mode,
             })
        {
            *field = cursor.next<std::int32_t>();
        }
        return record;
    }

    blob_index_record blob_index_record::decode(const std::span<const std::byte> bytes) noexcept
    {
        byte_cursor cursor{ bytes };
        blob_index_record record;
        record.timestamp_ns = cursor.next<std::int64_t>();
        record.offset = cursor.next<std::uint64_t>();
        record.size = cursor.next<std::uint32_t>();
        return record;
    }

    camera_index_exposure_record camera_index_exposure_record::decode(const std::span<const std::byte> bytes) noexcept
    {
        byte_cursor cursor{ bytes };
        camera_index_exposure_record record;
        record.timestamp_ns = cursor.next<std::int64_t>();
        record.offset = cursor.next<std::uint64_t>();
        record.size = cursor.next<std::uint32_t>();
        record.exposure_us = cursor.next<float>();
        record.gain = cursor.next<float>();
        return record;
    }
} // namespace avis::dataset
