#ifndef AVIS_DATASET_STREAM_READER_H
#define AVIS_DATASET_STREAM_READER_H

// Typed access to one stream of a pack file (docs/design/04-scenario-and-dataset.md §4.2): a record type declares its
// field types, timestamp first; stream_reader<Record> checks the stream's descriptor against them and decodes records
// by index, by time, or in order. The stream types the packer writes (data_trace/types/) are here too.

#include "avis/dataset/error.h"
#include "avis/dataset/pack_file.h"
#include "avis/error.h"
#include "avis/geo/frames.h"

#include <Eigen/Core>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <span>
#include <string_view>

namespace avis::dataset
{
    // A record type of a stream: its fields' types in order, timestamp (int64) first, and a decoder of one record's
    // bytes (exactly the record's size, checked against layout by stream_reader)
    template<typename Record>
    concept pack_record = requires(std::span<const std::byte> bytes) {
        { std::span<const data_type>{ Record::layout } };
        { Record::decode(bytes) } -> std::same_as<Record>;
    };

    // True when the stream's descriptor is exactly the packed layout of types
    bool layout_matches(const stream_info& stream, std::span<const data_type> types);

    // "int64, uint8, …", for messages
    std::string describe_layout(std::span<const field_descriptor> fields);

    template<pack_record Record>
    class stream_reader
    {
    public:
        // Iterates the records in order, decoding each one
        class iterator
        {
        public:
            using iterator_concept = std::forward_iterator_tag;
            using value_type = Record;
            using difference_type = std::ptrdiff_t;

            iterator() = default;

            Record operator*() const
            {
                return (*reader_)[index_];
            }

            iterator& operator++() noexcept
            {
                ++index_;
                return *this;
            }

            iterator operator++(int) noexcept
            {
                iterator previous = *this;
                ++index_;
                return previous;
            }

            bool operator==(const iterator& other) const noexcept
            {
                return index_ == other.index_;
            }

        private:
            friend class stream_reader;

            iterator(const stream_reader* reader, const std::size_t index) noexcept : reader_{ reader }, index_{ index }
            {}

            const stream_reader* reader_ = nullptr;
            std::size_t index_ = 0;
        };

        // The stream-th stream of file read as Record. The file must outlive the reader and not move.
        // Fails with record_out_of_range when the file has no such stream and stream_layout_mismatch when its field
        // layout isn't Record's.
        static result<stream_reader> open(const pack_file& file, const std::size_t stream = 0)
        {
            if (stream >= file.streams().size())
            {
                return std::unexpected(make_error(
                    dataset_error_kind::record_out_of_range,
                    std::format(
                        "{}: there's no stream {}; the file has {}", file.source(), stream, file.streams().size())));
            }
            const stream_info& info = file.streams()[stream];
            if (!layout_matches(info, Record::layout))
            {
                return std::unexpected(make_error(
                    dataset_error_kind::stream_layout_mismatch,
                    std::format(
                        "{}: stream {} has the fields ({}), not the record type's ({})",
                        file.source(),
                        stream,
                        describe_layout(info.fields),
                        describe_layout(packed_layout(Record::layout)))));
            }
            return stream_reader{ file, stream };
        }

        std::size_t size() const noexcept
        {
            return file_->streams()[stream_].record_count;
        }

        bool empty() const noexcept
        {
            return size() == 0;
        }

        // The record at index; index < size()
        Record operator[](const std::size_t index) const
        {
            return Record::decode(file_->record(stream_, index));
        }

        // record_out_of_range past the end
        result<Record> at(const std::size_t index) const
        {
            if (index >= size())
            {
                return std::unexpected(make_error(
                    dataset_error_kind::record_out_of_range,
                    std::format(
                        "{}: stream {} has {} records; there's no record {}",
                        file_->source(),
                        stream_,
                        size(),
                        index)));
            }
            return (*this)[index];
        }

        // index < size()
        std::int64_t timestamp(const std::size_t index) const noexcept
        {
            return file_->timestamp(stream_, index);
        }

        // The index of the last record at or before timestamp_ns; empty before the first (pack_file::find)
        std::optional<std::size_t> find(const std::int64_t timestamp_ns) const noexcept
        {
            return file_->find(stream_, timestamp_ns);
        }

        iterator begin() const noexcept
        {
            return { this, 0 };
        }

        iterator end() const noexcept
        {
            return { this, size() };
        }

        const pack_file& file() const noexcept
        {
            return *file_;
        }

        std::size_t stream() const noexcept
        {
            return stream_;
        }

    private:
        stream_reader(const pack_file& file, const std::size_t stream) noexcept : file_{ &file }, stream_{ stream } {}

        const pack_file* file_;
        std::size_t stream_;
    };

    // --- The stream types of data_trace/types/ ---

    // frames.avs (04 §4.2a): one record per frame of the reference timeline; the index is the frame counted from the
    // manifest's frames.first
    struct frame_record
    {
        static constexpr std::array layout{ data_type::int64, data_type::uint8 };

        std::int64_t timestamp_ns = 0;
        bool has_pose = false; // the provided poses cover the frame

        static frame_record decode(std::span<const std::byte> bytes) noexcept;
    };

    // poses.avs: a provided pose, vehicle → source frame, with its quality and standard deviations (129 bytes)
    struct pose_record
    {
        static constexpr std::array layout{
            data_type::int64,   data_type::float64, data_type::float64, data_type::float64, data_type::float64,
            data_type::float64, data_type::float64, data_type::float64, data_type::float64, data_type::float64,
            data_type::float64, data_type::float64, data_type::float64, data_type::uint8,   data_type::float32,
            data_type::float32, data_type::float32, data_type::float32, data_type::float32, data_type::float32,
        };

        std::int64_t timestamp_ns = 0;
        Eigen::Matrix<double, 3, 4> transform = Eigen::Matrix<double, 3, 4>::Identity(); // stored row-major
        std::uint8_t quality = 0;
        std::array<float, 6> sigma{}; // x, y, z in metres, roll, pitch, yaw in radians

        // The transform as a rigid transform (its rotation through a quaternion, geo::rigid_transform::from_matrix)
        geo::rigid_transform pose() const noexcept;

        static pose_record decode(std::span<const std::byte> bytes) noexcept;
    };

    // ins.avs: the 30 OXTS fields in file order, 25 f64 then 5 i32 (228 bytes)
    struct ins_record
    {
        static constexpr std::array layout{
            data_type::int64,   data_type::float64, data_type::float64, data_type::float64, data_type::float64,
            data_type::float64, data_type::float64, data_type::float64, data_type::float64, data_type::float64,
            data_type::float64, data_type::float64, data_type::float64, data_type::float64, data_type::float64,
            data_type::float64, data_type::float64, data_type::float64, data_type::float64, data_type::float64,
            data_type::float64, data_type::float64, data_type::float64, data_type::float64, data_type::float64,
            data_type::float64, data_type::int32,   data_type::int32,   data_type::int32,   data_type::int32,
            data_type::int32,
        };

        std::int64_t timestamp_ns = 0;
        double latitude_deg = 0.0;
        double longitude_deg = 0.0;
        double altitude_m = 0.0;
        double roll = 0.0;
        double pitch = 0.0;
        double yaw = 0.0;
        double velocity_north = 0.0;
        double velocity_east = 0.0;
        double velocity_forward = 0.0;
        double velocity_left = 0.0;
        double velocity_up = 0.0;
        double acceleration_x = 0.0;
        double acceleration_y = 0.0;
        double acceleration_z = 0.0;
        double acceleration_forward = 0.0;
        double acceleration_left = 0.0;
        double acceleration_up = 0.0;
        double angular_rate_x = 0.0;
        double angular_rate_y = 0.0;
        double angular_rate_z = 0.0;
        double angular_rate_forward = 0.0;
        double angular_rate_left = 0.0;
        double angular_rate_up = 0.0;
        double accuracy_position = 0.0;
        double accuracy_velocity = 0.0;
        std::int32_t navigation_status = 0;
        std::int32_t number_of_satellites = 0;
        std::int32_t position_mode = 0;
        std::int32_t velocity_mode = 0;
        std::int32_t orientation_mode = 0;

        static ins_record decode(std::span<const std::byte> bytes) noexcept;
    };

    // The index record of a variable-size record (camera_index, lidar_index): where its payload is in the blob file
    // (20 bytes)
    struct blob_index_record
    {
        static constexpr std::array layout{ data_type::int64, data_type::uint64, data_type::uint32 };

        std::int64_t timestamp_ns = 0;
        std::uint64_t offset = 0; // from the start of the blob file
        std::uint32_t size = 0;

        static blob_index_record decode(std::span<const std::byte> bytes) noexcept;
    };

    using camera_index_record = blob_index_record;
    using lidar_index_record = blob_index_record;

    // camera_index_exposure: a camera image's index record with its exposure and gain (28 bytes)
    struct camera_index_exposure_record
    {
        static constexpr std::array layout{
            data_type::int64, data_type::uint64, data_type::uint32, data_type::float32, data_type::float32
        };

        std::int64_t timestamp_ns = 0;
        std::uint64_t offset = 0;
        std::uint32_t size = 0;
        float exposure_us = 0.0F;
        float gain = 0.0F;

        static camera_index_exposure_record decode(std::span<const std::byte> bytes) noexcept;
    };

    static_assert(pack_record<frame_record>);
    static_assert(pack_record<pose_record>);
    static_assert(pack_record<ins_record>);
    static_assert(pack_record<blob_index_record>);
    static_assert(pack_record<camera_index_exposure_record>);
} // namespace avis::dataset

#endif
