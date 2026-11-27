#include "avis/world_asset/actors.h"

#include "avis/io/mapped_file.h"
#include "avis/world_asset/error.h"

#include <Eigen/Geometry>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <iterator>
#include <string>
#include <tuple>
#include <utility>

namespace avis::world_asset
{
    static_assert(std::endian::native == std::endian::little, "actors.bin is little-endian");

    namespace
    {
        // Byte offsets (04a appendix D)
        namespace header
        {
            constexpr std::size_t version_major = 4;
            constexpr std::size_t version_minor = 6;
            constexpr std::size_t header_size = 8;
            constexpr std::size_t recorded_size = 12;
            constexpr std::size_t stationary_size = 16;
            constexpr std::size_t sample_size = 20;
            constexpr std::size_t recorded_count = 24;
            constexpr std::size_t stationary_count = 28;
            constexpr std::size_t sample_count = 32;
            constexpr std::size_t samples_offset = 40;
        } // namespace header

        namespace recorded
        {
            constexpr std::size_t anchor = 0;
            constexpr std::size_t first_sample = 8;
            constexpr std::size_t extent = 16;
            constexpr std::size_t height_offset = 28;
            constexpr std::size_t track_id = 32;
            constexpr std::size_t sample_count = 36;
            constexpr std::size_t actor_class = 40;
            constexpr std::size_t flags = 41;
        } // namespace recorded

        namespace stationary
        {
            constexpr std::size_t anchor = 0;
            constexpr std::size_t position = 8;
            constexpr std::size_t orientation = 32;
            constexpr std::size_t extent = 64;
            constexpr std::size_t height_offset = 76;
            constexpr std::size_t track_id = 80;
            constexpr std::size_t source_drive = 84;
            constexpr std::size_t actor_class = 86;
            constexpr std::size_t flags = 87;
        } // namespace stationary

        namespace sample
        {
            constexpr std::size_t time = 0;
            constexpr std::size_t position = 8;
            constexpr std::size_t orientation = 32;
        } // namespace sample

        constexpr std::uint8_t flag_height_offset_large = 1U << 0U;
        constexpr double unit_tolerance = 1e-6;

        template<typename T>
        T load(const std::span<const std::byte> bytes, const std::size_t at) noexcept
        {
            T value{};
            std::memcpy(&value, bytes.data() + at, sizeof(T));
            return value;
        }

        template<typename T, int N>
        Eigen::Matrix<T, N, 1> load_vector(const std::span<const std::byte> bytes, const std::size_t at) noexcept
        {
            Eigen::Matrix<T, N, 1> value;
            for (int i = 0; i < N; ++i)
            {
                value[i] = load<T>(bytes, at + static_cast<std::size_t>(i) * sizeof(T));
            }
            return value;
        }

        class actors_reader
        {
        public:
            actors_reader(
                const std::span<const std::byte> bytes,
                const manifest& manifest,
                const std::string_view source,
                const class_table& classes) :
                bytes_{ bytes },
                manifest_{ manifest },
                source_{ source },
                classes_{ classes }
            {}

            result<actor_set> read()
            {
                actor_set actors;
                if (result<void> checked = read_header(actors); !checked)
                {
                    return std::unexpected(std::move(checked.error()));
                }

                // --- Recorded actors and their samples ---
                std::uint64_t next_sample = 0;
                actors.recorded.reserve(recorded_count_);
                for (std::size_t i = 0; i < recorded_count_; ++i)
                {
                    const std::size_t at = header_size_ + i * recorded_size_;
                    const std::string what = std::format("recorded actor {}", i);
                    recorded_actor actor;
                    if (result<void> box = read_box(
                            actor,
                            what,
                            at + recorded::anchor,
                            at + recorded::extent,
                            at + recorded::height_offset,
                            at + recorded::track_id,
                            at + recorded::actor_class,
                            at + recorded::flags);
                        !box)
                    {
                        return std::unexpected(std::move(box.error()));
                    }
                    if (!actors.recorded.empty() && actors.recorded.back().track_id >= actor.track_id)
                    {
                        return invalid(
                            std::format(
                                "{}: track {} doesn't follow track {} (sorted by track id, each once)",
                                what,
                                actor.track_id,
                                actors.recorded.back().track_id));
                    }
                    const auto first = load<std::uint64_t>(bytes_, at + recorded::first_sample);
                    const auto count = load<std::uint32_t>(bytes_, at + recorded::sample_count);
                    if (count == 0 || first != next_sample || count > sample_count_ - first)
                    {
                        return invalid(
                            std::format(
                                "{}: samples {} … {} aren't the next {} of the {} samples (they start at {})",
                                what,
                                first,
                                first + count,
                                count,
                                sample_count_,
                                next_sample));
                    }
                    next_sample = first + count;
                    actor.track.reserve(count);
                    for (std::uint64_t s = first; s < first + count; ++s)
                    {
                        result<track_sample> read = read_sample(s, what);
                        if (!read)
                        {
                            return std::unexpected(std::move(read.error()));
                        }
                        if (!actor.track.empty() && read->time_ns <= actor.track.back().time_ns)
                        {
                            return invalid(
                                std::format(
                                    "{}: sample {} at {} ns doesn't come after {} ns",
                                    what,
                                    s,
                                    read->time_ns,
                                    actor.track.back().time_ns));
                        }
                        actor.track.push_back(*read);
                    }
                    actors.recorded.push_back(std::move(actor));
                }
                if (next_sample != sample_count_)
                {
                    return invalid(
                        std::format("the recorded actors use {} of the {} samples", next_sample, sample_count_));
                }

                // --- Stationary actors ---
                actors.stationary.reserve(stationary_count_);
                for (std::size_t i = 0; i < stationary_count_; ++i)
                {
                    const std::size_t at = stationary_offset_ + i * stationary_size_;
                    const std::string what = std::format("stationary actor {}", i);
                    stationary_actor actor;
                    if (result<void> box = read_box(
                            actor,
                            what,
                            at + stationary::anchor,
                            at + stationary::extent,
                            at + stationary::height_offset,
                            at + stationary::track_id,
                            at + stationary::actor_class,
                            at + stationary::flags);
                        !box)
                    {
                        return std::unexpected(std::move(box.error()));
                    }
                    result<geo::rigid_transform> pose =
                        read_pose(at + stationary::position, at + stationary::orientation, what);
                    if (!pose)
                    {
                        return std::unexpected(std::move(pose.error()));
                    }
                    actor.pose = *pose;
                    actor.source_drive = load<std::uint16_t>(bytes_, at + stationary::source_drive);
                    if (actor.source_drive >= manifest_.drives.size())
                    {
                        return invalid(
                            std::format(
                                "{}: source drive {} isn't one of the manifest's {} drives",
                                what,
                                actor.source_drive,
                                manifest_.drives.size()));
                    }
                    if (!actors.stationary.empty())
                    {
                        const stationary_actor& previous = actors.stationary.back();
                        if (std::tie(previous.track_id, previous.source_drive) >=
                            std::tie(actor.track_id, actor.source_drive))
                        {
                            return invalid(
                                std::format(
                                    "{}: track {} of drive {} doesn't follow track {} of drive {} (sorted by track "
                                    "id and drive, each once)",
                                    what,
                                    actor.track_id,
                                    actor.source_drive,
                                    previous.track_id,
                                    previous.source_drive));
                        }
                    }
                    actors.stationary.push_back(actor);
                }
                return actors;
            }

        private:
            std::unexpected<avis::error> invalid(const std::string_view message) const
            {
                return std::unexpected(
                    make_error(world_asset_error_kind::actors_invalid, std::format("{}: {}", source_, message)));
            }

            result<void> read_header(actor_set& actors)
            {
                if (bytes_.size() < actors_header_size)
                {
                    return invalid(
                        std::format("{} bytes is shorter than the {}-byte header", bytes_.size(), actors_header_size));
                }
                if (std::memcmp(bytes_.data(), actors_magic.data(), actors_magic.size()) != 0)
                {
                    return invalid("doesn't start with \"AVWA\"");
                }
                actors.format_version = { load<std::uint16_t>(bytes_, header::version_major),
                                          load<std::uint16_t>(bytes_, header::version_minor) };
                if (actors.format_version.major != actors_format_version.major)
                {
                    return std::unexpected(make_error(
                        world_asset_error_kind::unsupported_format_version,
                        std::format(
                            "{}: format version {}.{}; this build reads major version {}",
                            source_,
                            actors.format_version.major,
                            actors.format_version.minor,
                            actors_format_version.major)));
                }
                header_size_ = load<std::uint32_t>(bytes_, header::header_size);
                recorded_size_ = load<std::uint32_t>(bytes_, header::recorded_size);
                stationary_size_ = load<std::uint32_t>(bytes_, header::stationary_size);
                sample_size_ = load<std::uint32_t>(bytes_, header::sample_size);
                recorded_count_ = load<std::uint32_t>(bytes_, header::recorded_count);
                stationary_count_ = load<std::uint32_t>(bytes_, header::stationary_count);
                sample_count_ = load<std::uint64_t>(bytes_, header::sample_count);
                const auto samples_offset = load<std::uint64_t>(bytes_, header::samples_offset);
                if (header_size_ < actors_header_size || recorded_size_ < recorded_actor_size ||
                    stationary_size_ < stationary_actor_size || sample_size_ < track_sample_size)
                {
                    return invalid(
                        std::format(
                            "the sizes {} (header), {} (recorded actor), {} (stationary actor) and {} (sample) are "
                            "smaller than this version's {}, {}, {} and {}",
                            header_size_,
                            recorded_size_,
                            stationary_size_,
                            sample_size_,
                            actors_header_size,
                            recorded_actor_size,
                            stationary_actor_size,
                            track_sample_size));
                }
                if (header_size_ % 8 != 0 || recorded_size_ % 8 != 0 || stationary_size_ % 8 != 0 ||
                    sample_size_ % 8 != 0)
                {
                    return invalid("the header, actor and sample sizes aren't multiples of 8");
                }
                const std::uint64_t stationary_offset =
                    std::uint64_t{ header_size_ } + std::uint64_t{ recorded_size_ } * recorded_count_;
                const std::uint64_t stationary_end =
                    stationary_offset + std::uint64_t{ stationary_size_ } * stationary_count_;
                if (stationary_end > bytes_.size())
                {
                    return invalid(
                        std::format(
                            "{} recorded and {} stationary actors run past the file's {} bytes",
                            recorded_count_,
                            stationary_count_,
                            bytes_.size()));
                }
                if (samples_offset < stationary_end || samples_offset % 8 != 0 || samples_offset > bytes_.size() ||
                    sample_count_ > (bytes_.size() - samples_offset) / sample_size_)
                {
                    return invalid(
                        std::format(
                            "the sample table ({} samples at byte {}) isn't 8-byte aligned after the actors, or runs "
                            "past the file's {} bytes",
                            sample_count_,
                            samples_offset,
                            bytes_.size()));
                }
                stationary_offset_ = static_cast<std::size_t>(stationary_offset);
                samples_offset_ = static_cast<std::size_t>(samples_offset);
                return {};
            }

            result<void> read_box(
                actor_box& box,
                const std::string_view what,
                const std::size_t anchor_at,
                const std::size_t extent_at,
                const std::size_t height_offset_at,
                const std::size_t track_id_at,
                const std::size_t class_at,
                const std::size_t flags_at) const
            {
                box.track_id = load<std::uint32_t>(bytes_, track_id_at);
                const auto anchor_value = load<std::uint64_t>(bytes_, anchor_at);
                const result<geo::cell_id> anchor = geo::cell_id::from_value(anchor_value);
                if (!anchor || anchor->level() != geo::anchor_level)
                {
                    return invalid(std::format("{}: anchor {:#x} isn't a level-16 cell", what, anchor_value));
                }
                box.anchor = *anchor;
                box.actor_class = load<std::uint8_t>(bytes_, class_at);
                if (classes_.find(box.actor_class) == nullptr)
                {
                    return invalid(std::format("{}: class {} isn't in the class table", what, box.actor_class));
                }
                box.extent = load_vector<float, 3>(bytes_, extent_at);
                if (!box.extent.allFinite() || (box.extent.array() <= 0.0F).any())
                {
                    return invalid(
                        std::format(
                            "{}: the extent ({}, {}, {}) isn't positive",
                            what,
                            box.extent.x(),
                            box.extent.y(),
                            box.extent.z()));
                }
                box.height_offset_m = load<float>(bytes_, height_offset_at);
                if (!std::isfinite(box.height_offset_m))
                {
                    return invalid(std::format("{}: the height offset isn't finite", what));
                }
                box.height_offset_large = (load<std::uint8_t>(bytes_, flags_at) & flag_height_offset_large) != 0;
                return {};
            }

            result<geo::rigid_transform> read_pose(
                const std::size_t position_at, const std::size_t orientation_at, const std::string_view what) const
            {
                const Eigen::Vector3d position = load_vector<double, 3>(bytes_, position_at);
                const Eigen::Vector4d wxyz = load_vector<double, 4>(bytes_, orientation_at);
                if (!position.allFinite() || !wxyz.allFinite())
                {
                    return invalid(std::format("{}: a pose isn't finite", what));
                }
                if (std::abs(wxyz.norm() - 1.0) > unit_tolerance)
                {
                    return invalid(
                        std::format(
                            "{}: the rotation's norm {} isn't 1 (within {})", what, wxyz.norm(), unit_tolerance));
                }
                return geo::rigid_transform{
                    .translation = position,
                    .rotation = Eigen::Quaterniond{ wxyz[0], wxyz[1], wxyz[2], wxyz[3] },
                };
            }

            result<track_sample> read_sample(const std::uint64_t index, const std::string_view what) const
            {
                const std::size_t at = samples_offset_ + static_cast<std::size_t>(index) * sample_size_;
                result<geo::rigid_transform> pose = read_pose(
                    at + sample::position, at + sample::orientation, std::format("{}, sample {}", what, index));
                if (!pose)
                {
                    return std::unexpected(std::move(pose.error()));
                }
                return track_sample{ .time_ns = load<std::int64_t>(bytes_, at + sample::time), .pose = *pose };
            }

            std::span<const std::byte> bytes_;
            const manifest& manifest_;
            std::string_view source_;
            const class_table& classes_;

            std::size_t header_size_ = 0;
            std::size_t recorded_size_ = 0;
            std::size_t stationary_size_ = 0;
            std::size_t sample_size_ = 0;
            std::size_t recorded_count_ = 0;
            std::size_t stationary_count_ = 0;
            std::uint64_t sample_count_ = 0;
            std::size_t stationary_offset_ = 0;
            std::size_t samples_offset_ = 0;
        };
    } // namespace

    const recorded_actor* actor_set::find_recorded(const std::uint32_t track_id) const noexcept
    {
        const auto actor = std::ranges::lower_bound(recorded, track_id, {}, &recorded_actor::track_id);
        return actor != recorded.end() && actor->track_id == track_id ? &*actor : nullptr;
    }

    result<actor_set> read_actors(
        const std::span<const std::byte> bytes,
        const manifest& manifest,
        const std::string_view source,
        const class_table& classes)
    {
        return actors_reader{ bytes, manifest, source, classes }.read();
    }

    result<actor_set>
        read_actors(const std::filesystem::path& path, const manifest& manifest, const class_table& classes)
    {
        result<io::mapped_file> file = io::mapped_file::open(path);
        if (!file)
        {
            return std::unexpected(std::move(file.error()));
        }
        return read_actors(file->bytes(), manifest, path.filename().string(), classes);
    }

    std::optional<geo::rigid_transform> pose_at(const std::span<const track_sample> track, const std::int64_t time_ns)
    {
        if (track.empty() || time_ns < track.front().time_ns || time_ns > track.back().time_ns)
        {
            return std::nullopt;
        }
        // The first sample after time_ns, and the one at or before it
        const auto after = std::ranges::upper_bound(track, time_ns, {}, &track_sample::time_ns);
        const auto before = std::prev(after);
        if (before->time_ns == time_ns || after == track.end())
        {
            return before->pose;
        }
        const double fraction =
            static_cast<double>(time_ns - before->time_ns) / static_cast<double>(after->time_ns - before->time_ns);
        return geo::rigid_transform{
            .translation = before->pose.translation + fraction * (after->pose.translation - before->pose.translation),
            .rotation = before->pose.rotation.slerp(fraction, after->pose.rotation).normalized(),
        };
    }

    std::optional<geo::rigid_transform> pose_at(const recorded_actor& actor, const std::int64_t time_ns)
    {
        return pose_at(actor.track, time_ns);
    }

    recorded_actor to_run_frame(const recorded_actor& actor, const geo::run_frame& frame)
    {
        recorded_actor moved = actor;
        if (actor.anchor == frame.anchor)
        {
            return moved;
        }
        const geo::rigid_transform transform = geo::anchor_to_run(actor.anchor, frame.anchor);
        for (track_sample& sample : moved.track)
        {
            sample.pose = transform * sample.pose;
        }
        moved.anchor = frame.anchor;
        return moved;
    }

    stationary_actor to_run_frame(const stationary_actor& actor, const geo::run_frame& frame)
    {
        stationary_actor moved = actor;
        if (actor.anchor == frame.anchor)
        {
            return moved;
        }
        moved.pose = geo::anchor_to_run(actor.anchor, frame.anchor) * actor.pose;
        moved.anchor = frame.anchor;
        return moved;
    }
} // namespace avis::world_asset
