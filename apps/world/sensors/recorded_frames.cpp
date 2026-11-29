#include "world/sensors/recorded_frames.h"

#include "world/routes.h"
#include "world/run_loader.h"
#include "world/subscriptions.h"
#include "yaml_reading/yaml_reading.h"

#include "avis/dataset/pack_file.h"
#include "avis/dataset/sequence_manifest.h"
#include "avis/threading/parallel_helpers.h"
#include "avis/world_asset/routes.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <format>
#include <limits>
#include <memory>
#include <numbers>
#include <system_error>
#include <utility>
#include <vector>

namespace avis::world::sensors
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        constexpr std::string_view parameters_schema = R"(avis_parameters: 1
fields:
  sensor: { type: text, default: "", description: "The lidar's id in the recording's rig; empty for the only one" }
)";

        constexpr std::int64_t single_sweep_period_ns = 100'000'000;

        constexpr std::array<std::pair<wh::lidar_channels, std::string_view>, 5> channel_names{ {
            { wh::lidar_channels::intensity, "intensity" },
            { wh::lidar_channels::ring, "ring" },
            { wh::lidar_channels::color, "color" },
            { wh::lidar_channels::time_offset, "time_offset" },
            { wh::lidar_channels::label, "label" },
        } };

        std::string text_of(const std::filesystem::path& path)
        {
            const std::u8string text = path.generic_u8string();
            return { reinterpret_cast<const char*>(text.data()), text.size() };
        }

        std::unexpected<error> refused(std::string message)
        {
            return std::unexpected{ make_error(generic_error_kind::invalid_configuration, std::move(message)) };
        }

        geo::rigid_transform to_transform(const protocol::pose& pose)
        {
            return { .translation = pose.position, .rotation = pose.orientation.cast<double>().normalized() };
        }

        // How far `actual` is from `recorded`, when it's too far
        std::optional<std::string> deviation(const geo::rigid_transform& actual, const geo::rigid_transform& recorded)
        {
            const double distance = (actual.translation - recorded.translation).norm();
            const double angle = actual.rotation.angularDistance(recorded.rotation) * 180.0 / std::numbers::pi;
            if (distance <= recorded_position_tolerance_m && angle <= recorded_rotation_tolerance_deg)
            {
                return std::nullopt;
            }
            return std::format("{:.2f} m and {:.1f}° from the recorded one", distance, angle);
        }

        result<std::string> sensor_parameter(const std::string_view parameters)
        {
            YAML::Node node;
            try
            {
                node = YAML::Load(std::string{ parameters });
            }
            catch (const std::exception&)
            {
                return std::unexpected{ make_error(std::current_exception()) };
            }
            const yaml_reading::reader reader{ "recorded_frames" };
            yaml_reading::section root{ reader, node, "parameters" };
            std::string sensor;
            root.read("sensor", sensor);
            if (auto failure = root.take_failure())
            {
                return std::unexpected{ std::move(*failure) };
            }
            return sensor;
        }

        // What a subscription gets of a recording's channels. Time offsets are always there: the sweep's time is known.
        wh::lidar_channels delivered_channels(
            const wh::lidar_kind_parameters& requested,
            const wh::lidar_channels recorded,
            std::vector<std::string>& warnings)
        {
            const wh::lidar_channels offered = recorded | wh::lidar_channels::time_offset;
            const wh::lidar_channels wanted = requested.channels.value_or(offered);
            wh::lidar_channels delivered = wh::lidar_channels::none;
            for (const auto& [channel, name] : channel_names)
            {
                if (!wh::has_flag(wanted, channel))
                {
                    continue;
                }
                if (wh::has_flag(offered, channel))
                {
                    delivered = delivered | channel;
                }
                else
                {
                    warnings.push_back(std::format("the recording has no {} channel: it isn't delivered", name));
                }
            }
            return delivered;
        }

        wh::lidar_kind_parameters lidar_parameters(const wh::kind_parameters& parameters)
        {
            const auto* lidar = std::get_if<wh::lidar_kind_parameters>(&parameters);
            return lidar != nullptr ? *lidar : wh::lidar_kind_parameters{};
        }

        wh::lidar_encoding encoding_of(const wh::lidar_kind_parameters& parameters)
        {
            return parameters.encoding.value_or(wh::lidar_encoding::quantized16);
        }
    } // namespace

    std::optional<std::size_t> recorded_lidar::nearest(const std::int64_t time_ns) const noexcept
    {
        const std::span<const dataset::blob_entry> entries = sweeps.entries();
        if (entries.empty())
        {
            return std::nullopt;
        }
        std::size_t index = sweeps.find(time_ns).value_or(0);
        if (index + 1 < entries.size() &&
            entries[index + 1].timestamp_ns - time_ns < std::abs(time_ns - entries[index].timestamp_ns))
        {
            ++index;
        }
        return std::abs(entries[index].timestamp_ns - time_ns) <= period_ns ? std::optional{ index } : std::nullopt;
    }

    namespace
    {
        result<dataset::sequence_pack> open_recording(
            const std::span<const std::filesystem::path> dataset_roots, const std::string_view recording_id)
        {
            // A directory's name, nothing that leads elsewhere
            const std::filesystem::path name{ std::u8string{ recording_id.begin(), recording_id.end() } };
            if (name.empty() || name != name.filename() || name == "." || name == "..")
            {
                return refused(std::format("the recording id '{}' isn't a directory's name", recording_id));
            }
            const auto root = std::ranges::find_if(
                dataset_roots,
                [&](const std::filesystem::path& candidate)
                {
                    std::error_code ignored;
                    return std::filesystem::exists(candidate / name / dataset::sequence_manifest_file_name, ignored);
                });
            if (root == dataset_roots.end())
            {
                return refused(
                    std::format("the recording '{}' is under none of the World's dataset roots", recording_id));
            }
            return dataset::open_sequence_pack(*root / name);
        }

        // The rig's lidars with sweeps, in the rig's order
        std::vector<const dataset::sensor*> packed_lidars(const dataset::sequence_pack& pack)
        {
            std::vector<const dataset::sensor*> lidars;
            if (pack.rig)
            {
                for (const dataset::sensor& candidate : pack.rig->sensors)
                {
                    if (candidate.kind == dataset::sensor_kind::lidar && candidate.stream)
                    {
                        lidars.push_back(&candidate);
                    }
                }
            }
            return lidars;
        }

        result<recorded_lidar> open_lidar(const dataset::sequence_pack& pack, const dataset::sensor& sensor)
        {
            const dataset::stream_entry* stream = pack.manifest.find_stream(*sensor.stream);
            if (stream == nullptr || !stream->blob)
            {
                return refused(std::format("{} has no sweeps '{}'", text_of(pack.directory), *sensor.stream));
            }
            auto index = dataset::pack_file::open(pack.path(stream->file));
            if (!index)
            {
                return std::unexpected{ std::move(index).error() };
            }
            auto sweeps = dataset::blob_reader::open(*index, pack.path(*stream->blob));
            if (!sweeps)
            {
                return std::unexpected{ std::move(sweeps).error() };
            }

            recorded_lidar lidar{ .sensor = sensor.id,
                                  .extrinsics = sensor.extrinsics,
                                  .sweeps = std::move(*sweeps),
                                  .period_ns = single_sweep_period_ns };
            for (const auto& [channel, channel_name] : channel_names)
            {
                if (std::ranges::find(stream->channels, channel_name) != stream->channels.end())
                {
                    lidar.channels = lidar.channels | channel;
                }
            }
            const std::span<const dataset::blob_entry> entries = lidar.sweeps.entries();
            if (entries.size() > 1)
            {
                lidar.period_ns = (entries.back().timestamp_ns - entries.front().timestamp_ns) /
                                  static_cast<std::int64_t>(entries.size() - 1);
            }
            return lidar;
        }
    } // namespace

    result<recorded_lidar> open_recorded_lidar(
        const std::span<const std::filesystem::path> dataset_roots,
        const std::string_view recording_id,
        const std::string_view sensor)
    {
        auto pack = open_recording(dataset_roots, recording_id);
        if (!pack)
        {
            return std::unexpected{ std::move(pack).error() };
        }

        // The rig's lidar
        const std::vector<const dataset::sensor*> candidates = packed_lidars(*pack);
        if (candidates.empty())
        {
            return refused(std::format("the recording '{}' has no lidar", recording_id));
        }
        const dataset::sensor* found = nullptr;
        std::string lidars;
        for (const dataset::sensor* candidate : candidates)
        {
            lidars += std::format("{}{}", lidars.empty() ? "" : ", ", candidate->id);
            if (sensor.empty() ? candidates.size() == 1 : candidate->id == sensor)
            {
                found = candidate;
            }
        }
        if (found == nullptr && sensor.empty())
        {
            return refused(std::format("the recording '{}' has several lidars: name one of {}", recording_id, lidars));
        }
        if (found == nullptr)
        {
            return refused(
                std::format("the recording '{}' has no lidar '{}'; it has {}", recording_id, sensor, lidars));
        }
        return open_lidar(*pack, *found);
    }

    recorded_frames::recorded_frames(
        recorded_lidar lidar,
        recorded_run run,
        geo::rigid_transform mount,
        const wh::lidar_encoding encoding,
        const wh::lidar_channels channels) :
        lidar_{ std::move(lidar) },
        run_{ std::move(run) },
        mount_{ std::move(mount) },
        encoding_{ encoding },
        channels_{ channels }
    {}

    namespace
    {
        // The sweep nearest to a time of the run, in the sensor frame; its output has the pose it was measured at when
        // the run has one, and a payload unless the recording has no sweep there
        result<sensor_output> serve(
            const recorded_lidar& lidar,
            const recorded_run& run,
            const std::int64_t simulation_time_ns,
            const wh::lidar_encoding encoding,
            const wh::lidar_channels channels)
        {
            sensor_output output;
            const std::int64_t time_ns = run.window_start_ns + simulation_time_ns;
            const auto index = lidar.nearest(time_ns);
            if (!index)
            {
                output.status = wh::sample_status::no_data;
                output.status_message =
                    std::format("the recording has no sweep within {} ms of this step", lidar.period_ns / 1'000'000);
                return output;
            }
            auto payload = threading::sync_wait_result(lidar.sweeps.read(*index));
            if (!payload)
            {
                return std::unexpected{ std::move(payload).error() };
            }
            auto sweep = dataset::decode_lidar_sweep(*payload);
            if (!sweep)
            {
                return std::unexpected{ std::move(sweep).error() };
            }
            const std::int64_t sweep_ns = lidar.sweeps.entries()[*index].timestamp_ns;

            if (const auto measured = world_asset::pose_at(run.vehicle, sweep_ns))
            {
                output.pose = *measured * lidar.extrinsics;
            }

            const std::size_t count = sweep->point_count();
            wh::lidar_points points;
            points.point_count = static_cast<std::uint32_t>(count);
            points.encoding = encoding;
            points.channels = channels;
            if (encoding == wh::lidar_encoding::float32)
            {
                points.positions = std::move(sweep->positions);
            }
            else
            {
                // 5 mm, or as fine as the farthest point allows
                constexpr float largest = std::numeric_limits<std::int16_t>::max();
                float extent = 0.0F;
                for (const Eigen::Vector3f& position : sweep->positions)
                {
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        const float magnitude = std::abs(position[axis]);
                        if (!std::isfinite(magnitude))
                        {
                            return std::unexpected{ make_error(
                                dataset::dataset_error_kind::blob_invalid,
                                std::format("the recorded sweep {} has a position that isn't finite", *index)) };
                        }
                        extent = std::max(extent, magnitude);
                    }
                }
                points.scale = std::max(wh::default_lidar_scale, extent / largest);
                points.quantized_positions.resize(count);
                for (std::size_t i = 0; i < count; ++i)
                {
                    const float* const position = sweep->positions[i].data();
                    std::int16_t* const units = points.quantized_positions[i].data();
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        units[axis] = static_cast<std::int16_t>(
                            std::clamp(std::round(position[axis] / points.scale), -largest, largest));
                    }
                }
            }
            // A sweep without a channel that the manifest lists gives zeros
            if (wh::has_flag(channels, wh::lidar_channels::intensity))
            {
                points.intensity.resize(count);
                for (std::size_t i = 0; i < sweep->intensity.size(); ++i)
                {
                    points.intensity[i] =
                        static_cast<std::uint8_t>(std::lround(std::clamp(sweep->intensity[i], 0.0F, 1.0F) * 255.0F));
                }
            }
            if (wh::has_flag(channels, wh::lidar_channels::ring))
            {
                points.ring = std::move(sweep->ring);
                points.ring.resize(count);
            }
            if (wh::has_flag(channels, wh::lidar_channels::time_offset))
            {
                points.time_offsets.resize(count);
                for (std::size_t i = 0; i < count; ++i)
                {
                    const std::int64_t within = sweep->time_offset_ns.empty() ? 0 : sweep->time_offset_ns[i];
                    points.time_offsets[i] = static_cast<std::int32_t>(std::clamp<std::int64_t>(
                        sweep_ns - time_ns + within,
                        std::numeric_limits<std::int32_t>::min(),
                        std::numeric_limits<std::int32_t>::max()));
                }
            }
            output.payload = std::move(points);
            return output;
        }
    } // namespace

    result<sensor_output> recorded_frames::produce(const sensor_capture& capture)
    {
        auto served = serve(lidar_, run_, capture.state.simulation_time_ns, encoding_, channels_);
        if (!served || !served->payload)
        {
            return served;
        }
        // Whether the run is where it was measured
        sensor_output& output = *served;
        const auto expected =
            world_asset::pose_at(run_.vehicle, run_.window_start_ns + capture.state.simulation_time_ns);
        if (!output.pose || !expected)
        {
            output.status_message = "there's no recorded pose at this step";
        }
        else if (
            const auto vehicle_off =
                deviation(to_transform(capture.state.vehicles[capture.host_index].state.pose), *expected))
        {
            output.status_message = "the vehicle's pose is " + *vehicle_off;
        }
        else if (const auto mount_off = deviation(mount_, lidar_.extrinsics))
        {
            output.status_message = "the mount is " + *mount_off;
        }
        output.status = output.status_message.empty() ? wh::sample_status::ok : wh::sample_status::degraded;
        return served;
    }

    namespace
    {
        recorded_run recorded_run_of(const loaded_run& loaded)
        {
            recorded_run run{ .window_start_ns = loaded.window_start_ns };
            if (const run_route* drive = find_route(loaded.routes, world_asset::recorded_drive_route))
            {
                run.vehicle = drive->route.timed;
            }
            return run;
        }
    } // namespace

    sensor_model_descriptor recorded_frames_descriptor(std::vector<std::filesystem::path> dataset_roots)
    {
        const auto open = [roots = dataset_roots](
                              const std::string_view parameters,
                              const world_asset::manifest& world) -> result<recorded_lidar>
        {
            return sensor_parameter(parameters)
                .and_then([&](const std::string& sensor)
                          { return open_recorded_lidar(roots, world.main_drive().recording_id, sensor); });
        };

        sensor_model_descriptor descriptor;
        descriptor.info.name = "recorded_frames";
        descriptor.info.version = "1";
        descriptor.info.kind = wh::sensor_kind::lidar;
        descriptor.info.pose_bindings = { wh::pose_binding::vehicle };
        descriptor.info.parameters_schema = parameters_schema;
        descriptor.info.default_rate_hz = 10.0F;
        descriptor.resolve = [open](
                                 const wh::kind_parameters& kind_parameters,
                                 const std::string_view parameters,
                                 const world_asset::manifest& world)
        {
            effective_sensor effective{ .parameters = std::string{ parameters } };
            auto lidar = open(parameters, world);
            if (!lidar)
            {
                effective.errors.push_back(std::move(lidar).error().message);
                return effective;
            }
            const wh::lidar_kind_parameters requested = lidar_parameters(kind_parameters);
            const wh::lidar_channels channels = delivered_channels(requested, lidar->channels, effective.warnings);
            std::string names;
            for (const auto& [channel, name] : channel_names)
            {
                if (wh::has_flag(channels, channel))
                {
                    names += std::format("{}{}", names.empty() ? "" : ", ", name);
                }
            }
            YAML::Node sensor;
            sensor["sensor"] = lidar->sensor;
            effective.parameters = std::format(
                "{}\nencoding: {}\nchannels: [{}]\n",
                YAML::Dump(sensor),
                encoding_of(requested) == wh::lidar_encoding::quantized16 ? "quantized16" : "float32",
                names);
            return effective;
        };
        descriptor.create = [open](const sensor_creation& creation) -> result<sensor_model>
        {
            auto lidar = open(creation.sensor.parameters, creation.world);
            if (!lidar)
            {
                return std::unexpected{ std::move(lidar).error() };
            }
            recorded_run run = recorded_run_of(creation.run);
            const wh::lidar_kind_parameters requested = lidar_parameters(creation.sensor.kind_parameters);
            std::vector<std::string> ignored;
            const wh::lidar_channels channels = delivered_channels(requested, lidar->channels, ignored);
            std::unique_ptr<cpu_sensor_model> model = std::make_unique<recorded_frames>(
                std::move(*lidar),
                std::move(run),
                to_transform(creation.sensor.mount),
                encoding_of(requested),
                channels);
            return sensor_model{ std::move(model) };
        };
        descriptor.recorded = [roots =
                                   std::move(dataset_roots)](const recorded_request& request) -> result<sensor_output>
        {
            const std::string& recording_id = request.run.manifest.main_drive().recording_id;
            auto pack = open_recording(roots, recording_id);
            if (!pack)
            {
                return std::unexpected{ std::move(pack).error() };
            }
            const std::vector<const dataset::sensor*> lidars = packed_lidars(*pack);
            if (lidars.empty())
            {
                return refused(std::format("the recording '{}' has no lidar", recording_id));
            }
            const recorded_run run = recorded_run_of(request.run);
            // The lidar that measures nearest to the capture
            const dataset::sensor* nearest = lidars.front();
            if (const auto vehicle =
                    world_asset::pose_at(run.vehicle, run.window_start_ns + request.simulation_time_ns))
            {
                const auto distance = [&](const dataset::sensor* lidar)
                { return ((*vehicle * lidar->extrinsics).translation - request.pose.translation).norm(); };
                nearest = *std::ranges::min_element(lidars, {}, distance);
            }
            auto lidar = open_lidar(*pack, *nearest);
            if (!lidar)
            {
                return std::unexpected{ std::move(lidar).error() };
            }
            const wh::lidar_kind_parameters requested = lidar_parameters(request.kind_parameters);
            sensor_output ignored;
            auto served = serve(
                *lidar,
                run,
                request.simulation_time_ns,
                encoding_of(requested),
                delivered_channels(requested, lidar->channels, ignored.warnings));
            if (served && served->payload)
            {
                if (!served->pose)
                {
                    served->status_message = "there's no recorded pose at this step";
                }
                else if (const auto off = deviation(request.pose, *served->pose))
                {
                    served->status_message = "the capture is " + *off;
                }
                served->status = served->status_message.empty() ? wh::sample_status::ok : wh::sample_status::degraded;
            }
            return served;
        };
        return descriptor;
    }
} // namespace avis::world::sensors
