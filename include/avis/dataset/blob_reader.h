#ifndef AVIS_DATASET_BLOB_READER_H
#define AVIS_DATASET_BLOB_READER_H

// Variable-size records of a sequence pack (docs/design/04-scenario-and-dataset.md §4.2): a stream of index records
// {timestamp, offset, size} in a pack file points into the stream's blob file (.avd: "AVBL", version, payload count,
// then the payloads back to back). blob_reader checks the two against each other when it opens them and reads payloads
// asynchronously through io::async_file (04 §5); the lidar sweep's payload decoder is here too. A camera image's
// payload is the source's encoded image, unchanged (PNG for KITTI-360), which the WIC decoder reads; its exposure and
// gain, when the stream has them, are in its camera_index_exposure records.

#include "avis/dataset/error.h"
#include "avis/dataset/pack_file.h"
#include "avis/error.h"
#include "avis/io/async_file.h"
#include "avis/sender_of.h"

#include <Eigen/Core>
#include <stdexec/execution.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace avis::io
{
    class io_context;
} // namespace avis::io

namespace avis::dataset
{
    inline constexpr std::array<char, 4> blob_signature{ 'A', 'V', 'B', 'L' };
    inline constexpr std::uint32_t blob_format_version = 1;
    inline constexpr std::size_t blob_header_size = 16;

    // Where one payload is
    struct blob_entry
    {
        std::int64_t timestamp_ns = 0;
        std::uint64_t offset = 0; // from the start of the blob file
        std::uint32_t size = 0;
    };

    namespace detail
    {
        // Builds an immovable operation state in place, from a function returning it (std::optional::emplace)
        template<typename Function>
        struct emplace_from
        {
            Function function;

            operator std::invoke_result_t<Function>() &&
            {
                return std::move(function)();
            }
        };

        template<class Receiver>
        class blob_read_operation
        {
            struct read_receiver
            {
                using receiver_concept = stdexec::receiver_tag;

                void set_value(const std::size_t bytes) noexcept
                {
                    self->complete(bytes);
                }

                void set_error(avis::error error) noexcept
                {
                    stdexec::set_error(std::move(self->receiver_), std::move(error));
                }

                void set_stopped() noexcept
                {
                    stdexec::set_stopped(std::move(self->receiver_));
                }

                stdexec::env_of_t<Receiver> get_env() const noexcept
                {
                    return stdexec::get_env(self->receiver_);
                }

                blob_read_operation* self;
            };

        public:
            using operation_state_concept = stdexec::operation_state_tag;

            blob_read_operation(
                Receiver receiver,
                std::optional<avis::error> failure,
                std::vector<std::byte> buffer,
                std::optional<io::read_at_sender> read,
                std::string what) :
                receiver_{ std::move(receiver) },
                failure_{ std::move(failure) },
                buffer_{ std::move(buffer) },
                what_{ std::move(what) }
            {
                if (read)
                {
                    read_.emplace(
                        emplace_from{ [&] { return stdexec::connect(std::move(*read), read_receiver{ this }); } });
                }
            }

            blob_read_operation(const blob_read_operation&) = delete;
            blob_read_operation& operator=(const blob_read_operation&) = delete;

            void start() & noexcept
            {
                if (failure_)
                {
                    stdexec::set_error(std::move(receiver_), std::move(*failure_));
                    return;
                }
                stdexec::start(*read_);
            }

        private:
            void complete(const std::size_t bytes) noexcept
            {
                if (bytes != buffer_.size())
                {
                    stdexec::set_error(
                        std::move(receiver_),
                        make_error(
                            dataset_error_kind::blob_invalid,
                            std::format(
                                "{}: read {} of the payload's {} bytes; the file is shorter than its index says",
                                what_,
                                bytes,
                                buffer_.size())));
                    return;
                }
                stdexec::set_value(std::move(receiver_), std::move(buffer_));
            }

            Receiver receiver_;
            std::optional<avis::error> failure_;
            std::vector<std::byte> buffer_; // the read's target: its data stays put when the vector moves
            std::string what_;
            std::optional<stdexec::connect_result_t<io::read_at_sender, read_receiver>> read_;
        };
    } // namespace detail

    // Completes with set_value(std::vector<std::byte>) holding one payload, set_error(avis::error) or set_stopped(),
    // on an IO thread (or inline in start() for an index out of range). Single-shot. The blob reader must outlive
    // the operation: closing its file stops the reads that haven't finished.
    class blob_read_sender
    {
    public:
        using sender_concept = stdexec::sender_tag;
        using completion_signatures = avis::completions<std::vector<std::byte>>;

        template<stdexec::receiver Receiver>
        auto connect(Receiver receiver) && -> detail::blob_read_operation<Receiver>
        {
            return { std::move(receiver), std::move(failure_), std::move(buffer_), std::move(read_), std::move(what_) };
        }

    private:
        friend class blob_reader;

        explicit blob_read_sender(avis::error failure) : failure_{ std::move(failure) } {}

        blob_read_sender(std::vector<std::byte> buffer, io::read_at_sender read, std::string what) :
            buffer_{ std::move(buffer) },
            read_{ std::move(read) },
            what_{ std::move(what) }
        {}

        std::optional<avis::error> failure_;
        std::vector<std::byte> buffer_;
        std::optional<io::read_at_sender> read_;
        std::string what_;
    };

    static_assert(avis::sender_of<blob_read_sender, std::vector<std::byte>>);

    class blob_reader
    {
    public:
        blob_reader() = default; // no records
        blob_reader(blob_reader&&) noexcept = default;
        blob_reader& operator=(blob_reader&&) noexcept = default;
        blob_reader(const blob_reader&) = delete;
        blob_reader& operator=(const blob_reader&) = delete;

        // Opens the blob file of index's stream-th stream and checks the two against each other; the pack file
        // needn't outlive the reader. Fails with:
        // - record_out_of_range when the pack file has no such stream, stream_layout_mismatch when it isn't a stream
        //   of index records (blob_index_record or camera_index_exposure_record);
        // - blob_invalid when the blob file's header isn't "AVBL" version 1 with one payload per index record, or the
        //   payloads aren't back to back from offset 16 to the end of the file in record order (a truncated file);
        // - io errors when the blob file can't be opened.
        static result<blob_reader> open(
            io::io_context& context, const pack_file& index, const std::filesystem::path& blob, std::size_t stream = 0);

        // The same on avis::runtime::io_context()
        static result<blob_reader>
            open(const pack_file& index, const std::filesystem::path& blob, std::size_t stream = 0);

        std::size_t size() const noexcept
        {
            return entries_.size();
        }

        std::span<const blob_entry> entries() const noexcept
        {
            return entries_;
        }

        // The last record at or before timestamp_ns; empty before the first
        std::optional<std::size_t> find(std::int64_t timestamp_ns) const noexcept;

        // Reads the index-th payload; record_out_of_range past the end, blob_invalid when the file has become shorter
        // than its index says
        blob_read_sender read(std::size_t index) const;

        const std::filesystem::path& path() const noexcept
        {
            return file_.path();
        }

    private:
        io::async_file file_;
        std::vector<blob_entry> entries_;
    };

    // --- Payloads ---

    // The optional per-point channels of a lidar sweep, as bits of its channel mask, in block order
    enum lidar_channel : std::uint8_t
    {
        lidar_intensity = 1 << 0,
        lidar_ring = 1 << 1,
        lidar_time_offset = 1 << 2
    };

    inline constexpr std::uint8_t lidar_channel_mask = lidar_intensity | lidar_ring | lidar_time_offset;

    // A lidar sweep: positions in the sensor frame and the channels the stream has, one value per point each (empty
    // when the sweep doesn't have the channel)
    struct lidar_sweep
    {
        std::uint8_t channels = 0; // lidar_channel bits
        std::vector<Eigen::Vector3f> positions;
        std::vector<float> intensity;
        std::vector<std::uint8_t> ring;
        std::vector<std::int32_t> time_offset_ns; // from the record's timestamp

        std::size_t point_count() const noexcept
        {
            return positions.size();
        }

        bool has(const lidar_channel channel) const noexcept
        {
            return (channels & channel) != 0;
        }
    };

    // Decodes a lidar sweep's payload: u32 point count, u8 channel mask, the positions as f32x3, then one block per
    // channel in bit order (f32 intensity, u8 ring, i32 time offset). blob_invalid when it's shorter than its header,
    // has unknown channel bits, or isn't exactly as long as its points and channels take.
    result<lidar_sweep> decode_lidar_sweep(std::span<const std::byte> payload);
} // namespace avis::dataset

#endif
