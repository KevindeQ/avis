#ifndef AVIS_DATASET_SEQUENCE_MANIFEST_H
#define AVIS_DATASET_SEQUENCE_MANIFEST_H

// The manifest of a sequence pack, manifest.yaml (docs/design/04-scenario-and-dataset.md §4.7; the Python side is
// tools/data-trace/src/data_trace/canonical/manifest.py): what the recording is, its time base and frame, its provided
// products, and every file with its xxh3 hash. sequence_pack is an opened pack: its directory, manifest and rig;
// verify_hashes checks its files against the manifest, for avis-pack-inspect and the World's load of recorded frames.

#include "avis/dataset/error.h"
#include "avis/dataset/rig.h"
#include "avis/error.h"
#include "avis/geo/geodetic.h"
#include "avis/sender_of.h"

#include <stdexec/execution.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace avis::dataset
{
    inline constexpr std::int64_t sequence_manifest_version = 2; // avis_pack
    inline constexpr std::string_view sequence_manifest_file_name = "manifest.yaml";

    enum class split : std::uint8_t
    {
        train,
        test,
        none
    };

    std::string_view to_string(split split) noexcept;

    // A provided product (04b §2.2): where it came from and what to be careful about
    struct product
    {
        std::string source;
        std::vector<std::string> caveats;
    };

    struct stream_entry
    {
        std::string file; // the .avs
        std::optional<std::string> blob; // the .avd, for variable-size records
        std::uint64_t records = 0;
        std::optional<double> rate_hz;
        std::vector<std::string> channels; // a lidar stream's: intensity, ring, time_offset
        std::uint64_t xxh3 = 0;
        std::optional<std::uint64_t> blob_xxh3; // with blob
    };

    struct file_entry
    {
        std::string file;
        std::uint64_t xxh3 = 0;
    };

    struct sequence_manifest
    {
        std::string dataset;
        std::string sequence;
        std::string source_version;
        std::string packer_version;
        std::string adapter_name;
        std::string adapter_version;
        std::int64_t time_base_ns = 0; // the first frame's reference timestamp (04 §4.2a)
        double epoch = 0.0; // the recording's epoch, a decimal year (04a §2.1)

        // The pack's frame: local_enu at origin (ellipsoidal height); converted_from as its kind, when the adapter
        // says what it converted from
        std::string geo_frame_kind;
        geo::geodetic geo_frame_origin;
        std::optional<std::string> converted_from_kind;

        struct frame_range
        {
            std::int64_t first = 0;
            std::int64_t last = 0;
            std::optional<std::string> source; // oxts_sync when the timeline isn't image_00's
        };
        std::optional<frame_range> frames; // with frames.avs

        dataset::split split = dataset::split::none;
        std::map<std::string, product, std::less<>> products; // poses, fused_points, labels, boxes, label_taxonomy

        std::optional<file_entry> rig;
        std::optional<std::uint32_t> rig_sensors;
        std::map<std::string, stream_entry, std::less<>> streams;

        struct boxes_entry
        {
            file_entry file;
            std::uint64_t objects = 0;
            std::uint64_t frames = 0;
        };
        std::optional<boxes_entry> boxes;

        struct pointcloud_entry
        {
            file_entry file;
            std::uint64_t tiles = 0;
            std::uint64_t points = 0;
        };
        std::optional<pointcloud_entry> pointcloud;

        std::uint64_t content_hash = 0;

        // nullptr when the manifest has no stream with the name
        const stream_entry* find_stream(std::string_view name) const noexcept;

        // Every file the manifest names with its hash (streams' files and blobs, the rig, boxes, point cloud index),
        // sorted by file name
        std::vector<file_entry> files() const;

        // The xxh3 of the file hashes as 16 lowercase hexadecimal digits each, sorted and concatenated as ASCII
        std::uint64_t computed_content_hash() const;
    };

    // Parses manifest.yaml; source names it in messages. Fails with dataset_error_kind::pack_invalid, with the line,
    // column and key path, for YAML that doesn't parse, avis_pack other than 2, a missing or mistyped key, a geo frame
    // that isn't local_enu, a split or product that isn't one of 04 §4.7's, a stream with a blob but no blob_xxh3 (or
    // the reverse), a lidar channel that isn't intensity, ring or time_offset, a file named twice. Unknown keys are
    // ignored. The content hash is read, not checked: verify_hashes checks it.
    result<sequence_manifest> parse_sequence_manifest(std::string_view text, std::string_view source = "manifest.yaml");

    // The 16 lowercase hexadecimal digits of a hash
    std::string hash_text(std::uint64_t hash);

    // An opened sequence pack
    struct sequence_pack
    {
        std::filesystem::path directory;
        sequence_manifest manifest;
        std::optional<dataset::rig> rig; // when the manifest names one

        // A file of the pack by the name the manifest gives it
        std::filesystem::path path(std::string_view file) const
        {
            return directory / std::filesystem::path{ file };
        }
    };

    // Reads directory/manifest.yaml and the rig it names; io errors when a file can't be read, pack_invalid when one
    // doesn't parse. The other files are only opened by their readers.
    result<sequence_pack> open_sequence_pack(const std::filesystem::path& directory);

    // Checks every file the manifest names against its xxh3, then the content hash against the files' hashes, on the
    // calling thread. hash_mismatch names every file that differs and the content hash when it does; io errors when
    // a file can't be read.
    result<void> check_hashes(const sequence_pack& pack);

    namespace detail
    {
        template<class Receiver>
        class verify_hashes_operation
        {
            struct schedule_receiver
            {
                using receiver_concept = stdexec::receiver_tag;

                void set_value() noexcept
                {
                    self->run();
                }

                template<typename Error>
                void set_error(Error&&) noexcept
                {
                    stdexec::set_error(
                        std::move(self->receiver_),
                        avis::make_error(
                            generic_error_kind::unhandled_exception,
                            "verify_hashes couldn't be scheduled on the parallel pool"));
                }

                void set_stopped() noexcept
                {
                    stdexec::set_stopped(std::move(self->receiver_));
                }

                stdexec::env_of_t<Receiver> get_env() const noexcept
                {
                    return stdexec::get_env(self->receiver_);
                }

                verify_hashes_operation* self;
            };

            using schedule_sender = decltype(stdexec::schedule(std::declval<stdexec::parallel_scheduler>()));

        public:
            using operation_state_concept = stdexec::operation_state_tag;

            verify_hashes_operation(Receiver receiver, const sequence_pack& pack) :
                receiver_{ std::move(receiver) },
                pack_{ &pack },
                schedule_{ stdexec::connect(
                    stdexec::schedule(stdexec::get_parallel_scheduler()), schedule_receiver{ this }) }
            {}

            verify_hashes_operation(const verify_hashes_operation&) = delete;
            verify_hashes_operation& operator=(const verify_hashes_operation&) = delete;

            void start() & noexcept
            {
                stdexec::start(schedule_);
            }

        private:
            void run() noexcept
            {
                if (stdexec::get_stop_token(stdexec::get_env(receiver_)).stop_requested())
                {
                    stdexec::set_stopped(std::move(receiver_));
                    return;
                }
                result<void> outcome = [this]() noexcept -> result<void>
                {
                    try
                    {
                        return check_hashes(*pack_);
                    }
                    catch (...)
                    {
                        return std::unexpected(avis::make_error(std::current_exception()));
                    }
                }();
                if (outcome)
                {
                    stdexec::set_value(std::move(receiver_));
                }
                else
                {
                    stdexec::set_error(std::move(receiver_), std::move(outcome.error()));
                }
            }

            Receiver receiver_;
            const sequence_pack* pack_;
            stdexec::connect_result_t<schedule_sender, schedule_receiver> schedule_;
        };
    } // namespace detail

    // Completes with set_value(), set_error(avis::error) (check_hashes' errors) or set_stopped(), on a parallel worker:
    // the files are hashed there one after another. Single-shot. The pack must outlive the operation.
    class verify_hashes_sender
    {
    public:
        using sender_concept = stdexec::sender_tag;
        using completion_signatures = avis::completions<>;

        template<stdexec::receiver Receiver>
        auto connect(Receiver receiver) && -> detail::verify_hashes_operation<Receiver>
        {
            return { std::move(receiver), *pack_ };
        }

    private:
        friend verify_hashes_sender verify_hashes(const sequence_pack& pack) noexcept;

        explicit verify_hashes_sender(const sequence_pack& pack) noexcept : pack_{ &pack } {}

        const sequence_pack* pack_;
    };

    static_assert(avis::sender_of<verify_hashes_sender>);

    // check_hashes on the parallel pool
    verify_hashes_sender verify_hashes(const sequence_pack& pack) noexcept;
} // namespace avis::dataset

#endif
