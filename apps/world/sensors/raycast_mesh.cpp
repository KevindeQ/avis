#include "world/sensors/raycast_mesh.h"

#include "world/sensors/acceleration_scene.h"
#include "world/subscriptions.h"
#include "yaml_reading/yaml_reading.h"

#include "avis/rhi/barriers.h"
#include "avis/rhi/command_list.h"
#include "avis/simulation/random.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <exception>
#include <format>
#include <limits>
#include <memory>
#include <numbers>
#include <utility>

namespace avis::world::sensors
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;
        using namespace graphics::literals;

        // 0 and [] stand for the preset's value
        constexpr std::string_view parameters_schema = R"(avis_parameters: 1
fields:
  preset:
    type: enum
    values: [hdl64e, vlp16, os1_64, generic]
    default: hdl64e
    description: "The beam table; generic takes elevations_deg"
  elevations_deg:
    type: list
    items: number
    default: []
    maximum: 128
    unit: deg
    description: "generic only: each ring's elevation, up positive; empty for 32 rings from 10 to -25"
  azimuth_resolution_deg:
    type: number
    default: 0.0
    minimum: 0.0
    maximum: 360.0
    unit: deg
    description: "Between two beams of a ring; 0 for the preset's"
  min_range: { type: number, default: 0.0, minimum: 0.0, unit: m, description: "0 for the preset's" }
  max_range: { type: number, default: 0.0, minimum: 0.0, maximum: 500.0, unit: m, description: "0 for the preset's" }
  range_noise: { type: number, default: 0.0, minimum: 0.0, unit: m, description: "1 sigma; 0 for none" }
  dropout: { type: number, default: 0.0, minimum: 0.0, maximum: 1.0, description: "Probability that a return is lost" }
  intensity:
    type: map
    description: "255 * gain * ring gain * reflectivity * cos(incidence) / range^range_exponent"
    fields:
      gain: { type: number, default: 1.0, minimum: 0.0 }
      range_exponent:
        type: number
        default: 0.0
        minimum: 0.0
        maximum: 4.0
        description: "0 for a sensor that compensates range, 2 for a raw one"
      ring_gains: { type: list, items: number, default: [], maximum: 128, description: "Per ring; empty for 1" }
)";

        struct preset
        {
            std::string_view name;
            std::vector<double> elevations_deg;
            double azimuth_resolution_deg;
            double min_range;
            double max_range;
        };

        // `count` rings from `first` down to `last`
        std::vector<double> even_rings(const std::size_t count, const double first, const double last)
        {
            std::vector<double> rings;
            for (std::size_t i = 0; i < count; ++i)
            {
                rings.push_back(first + (last - first) * static_cast<double>(i) / static_cast<double>(count - 1));
            }
            return rings;
        }

        // Datasheet geometry at 10 Hz, rings from the top down
        preset preset_of(const std::string_view name)
        {
            if (name == "vlp16")
            {
                return { name, even_rings(16, 15.0, -15.0), 0.2, 0.5, 100.0 };
            }
            if (name == "os1_64")
            {
                return { name, even_rings(64, 22.5, -22.5), 360.0 / 1024.0, 0.5, 120.0 };
            }
            if (name == "generic")
            {
                return { name, even_rings(32, 10.0, -25.0), 0.2, 0.5, 100.0 };
            }
            // hdl64e: the upper block 1/3° apart, the lower one 1/2°
            std::vector<double> rings;
            for (std::size_t i = 0; i < 32; ++i)
            {
                rings.push_back(2.0 - static_cast<double>(i) / 3.0);
            }
            for (std::size_t i = 0; i < 32; ++i)
            {
                rings.push_back(-8.83 - 0.5 * static_cast<double>(i));
            }
            return { "hdl64e", std::move(rings), 0.1728, 0.9, 120.0 };
        }

        constexpr std::array<std::pair<std::string_view, int>, 4> preset_names{ {
            { "hdl64e", 0 },
            { "vlp16", 1 },
            { "os1_64", 2 },
            { "generic", 3 },
        } };

        constexpr wh::lidar_channels offered_channels = wh::lidar_channels::intensity | wh::lidar_channels::ring |
                                                        wh::lidar_channels::time_offset | wh::lidar_channels::label;

        constexpr wh::lidar_channels without(const wh::lidar_channels channels, const wh::lidar_channels removed)
        {
            return static_cast<wh::lidar_channels>(std::to_underlying(channels) & ~std::to_underlying(removed));
        }

        std::string_view channel_name(const wh::lidar_channels channel) noexcept
        {
            switch (channel)
            {
            case wh::lidar_channels::intensity:
                return "intensity";
            case wh::lidar_channels::ring:
                return "ring";
            case wh::lidar_channels::color:
                return "color";
            case wh::lidar_channels::time_offset:
                return "time_offset";
            case wh::lidar_channels::label:
                return "label";
            default:
                return "?";
            }
        }

        std::string list_text(const std::vector<double>& values)
        {
            std::string text = "[";
            for (const double value : values)
            {
                text += std::format("{}{}", text.size() > 1 ? ", " : "", value);
            }
            return text + "]";
        }

        double radians(const double degrees) noexcept
        {
            return degrees * std::numbers::pi / 180.0;
        }

        double azimuth_of(const raycast_mesh_parameters& parameters, const std::size_t index) noexcept
        {
            return 2.0 * std::numbers::pi * static_cast<double>(index) / static_cast<double>(parameters.azimuth_count);
        }

        // raycast_mesh.hlsl's
        struct trace_constants
        {
            std::uint32_t top_level;
            std::uint32_t instances;
            std::uint32_t rings;
            std::uint32_t azimuths;

            std::uint32_t returns;
            std::uint32_t ring_count;
            std::uint32_t azimuth_count;
            std::uint32_t ray_mask;

            std::array<float, 3> origin;
            float max_range;

            std::array<std::array<float, 4>, 3> rotation; // w: min_range, range noise, dropout

            std::uint32_t seed_low;
            std::uint32_t seed_high;
            float gain;
            float range_exponent;

            std::uint32_t own_host;
            std::uint32_t group;
            std::uint32_t reject_candidates;
            std::uint32_t padding;
        };
        static_assert(sizeof(trace_constants) == 128);

        constexpr std::uint32_t group_size = 64; // the shader's numthreads

        template<typename T>
        result<gpu_buffer>
            upload_buffer(const rhi::resources& memory, const std::vector<T>& values, const std::string_view name)
        {
            auto buffer = gpu_buffer::create(
                memory,
                { .size = values.size() * sizeof(T),
                  .usage = rhi::buffer_usage::shader_resource,
                  .memory = rhi::memory_type::upload,
                  .debug_name = name });
            if (buffer)
            {
                std::memcpy(buffer->bytes().data(), values.data(), values.size() * sizeof(T));
            }
            return buffer;
        }
    } // namespace

    result<raycast_mesh_parameters> resolve_raycast_mesh(
        const std::string_view parameters,
        const wh::lidar_kind_parameters& kind_parameters,
        const bool world_has_reflectivity,
        std::vector<std::string>& warnings)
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
        const yaml_reading::reader reader{ "raycast_mesh" };
        yaml_reading::section root{ reader, node, "parameters" };
        yaml_reading::section intensity = root.child("intensity");

        const auto read_number = [&](yaml_reading::section& section, const std::string_view key, double& target)
        {
            const YAML::Node given = section.given(key);
            if (section.failed() || !yaml_reading::is_given(given))
            {
                return;
            }
            auto value = reader.number(given, section.path_of(key));
            if (!value)
            {
                section.fail(std::move(value).error());
                return;
            }
            target = *value;
        };
        const auto read_list =
            [&](yaml_reading::section& section, const std::string_view key, std::vector<double>& target)
        {
            const YAML::Node given = section.given(key);
            if (section.failed() || !yaml_reading::is_given(given))
            {
                return;
            }
            for (std::size_t i = 0; i < given.size(); ++i)
            {
                auto value = reader.number(given[i], std::format("{}[{}]", section.path_of(key), i));
                if (!value)
                {
                    section.fail(std::move(value).error());
                    return;
                }
                target.push_back(*value);
            }
        };

        int preset_index = 0;
        std::vector<double> elevations;
        double resolution = 0.0;
        raycast_mesh_parameters effective;
        root.read_choice("preset", preset_index, preset_names);
        read_list(root, "elevations_deg", elevations);
        read_number(root, "azimuth_resolution_deg", resolution);
        read_number(root, "min_range", effective.min_range);
        read_number(root, "max_range", effective.max_range);
        read_number(root, "range_noise", effective.range_noise);
        read_number(root, "dropout", effective.dropout);
        read_number(intensity, "gain", effective.gain);
        read_number(intensity, "range_exponent", effective.range_exponent);
        read_list(intensity, "ring_gains", effective.ring_gains);
        for (yaml_reading::section* section : { &root, &intensity })
        {
            if (auto failure = section->take_failure())
            {
                return std::unexpected{ std::move(*failure) };
            }
        }

        effective.preset = preset_names[static_cast<std::size_t>(preset_index)].first;
        const preset chosen = preset_of(effective.preset);
        effective.elevations_deg = chosen.elevations_deg;
        if (!elevations.empty())
        {
            if (effective.preset != "generic")
            {
                if (elevations != chosen.elevations_deg)
                {
                    warnings.push_back(
                        std::format("elevations_deg is ignored: the preset {} has its own", effective.preset));
                }
            }
            else
            {
                for (double& elevation : elevations)
                {
                    if (!(std::abs(elevation) <= 90.0))
                    {
                        const double limited = elevation > 0.0 ? 90.0 : -90.0;
                        warnings.push_back(
                            std::format("the elevation {}° is outside ±90°: {}° instead", elevation, limited));
                        elevation = limited;
                    }
                }
                effective.elevations_deg = std::move(elevations);
            }
        }
        if (effective.elevations_deg.size() > maximum_rings)
        {
            warnings.push_back(std::format("only the first {} rings are delivered", maximum_rings));
            effective.elevations_deg.resize(maximum_rings);
        }

        if (resolution <= 0.0)
        {
            resolution = chosen.azimuth_resolution_deg;
        }
        if (resolution < minimum_azimuth_resolution_deg)
        {
            warnings.push_back(
                std::format(
                    "azimuth_resolution_deg {} is below the finest: {} instead",
                    resolution,
                    minimum_azimuth_resolution_deg));
            resolution = minimum_azimuth_resolution_deg;
        }
        effective.azimuth_count = static_cast<std::uint32_t>(std::max(1L, std::lround(360.0 / resolution)));

        if (effective.max_range <= 0.0)
        {
            effective.max_range = chosen.max_range;
        }
        if (effective.min_range <= 0.0)
        {
            effective.min_range = std::min(chosen.min_range, effective.max_range);
        }
        if (effective.min_range > effective.max_range)
        {
            warnings.push_back(
                std::format(
                    "min_range {} is above max_range {}: 1 mm instead", effective.min_range, effective.max_range));
            // Not 0, which is the preset's
            effective.min_range = 0.001;
        }

        if (!effective.ring_gains.empty() && effective.ring_gains.size() != effective.elevations_deg.size())
        {
            warnings.push_back(
                std::format(
                    "ring_gains has {} values for {} rings: missing ones are 1",
                    effective.ring_gains.size(),
                    effective.elevations_deg.size()));
        }
        effective.ring_gains.resize(effective.elevations_deg.size(), 1.0);

        effective.encoding = kind_parameters.encoding.value_or(wh::lidar_encoding::quantized16);
        effective.channels = kind_parameters.channels.value_or(offered_channels);
        if (wh::has_flag(effective.channels, wh::lidar_channels::color))
        {
            warnings.emplace_back("the color channel isn't delivered");
            effective.channels = without(effective.channels, wh::lidar_channels::color);
        }
        if (!world_has_reflectivity && wh::has_flag(effective.channels, wh::lidar_channels::intensity))
        {
            if (kind_parameters.channels)
            {
                warnings.emplace_back("the world has no reflectivity: the intensity channel isn't delivered");
            }
            effective.channels = without(effective.channels, wh::lidar_channels::intensity);
        }
        return effective;
    }

    std::string to_yaml(const raycast_mesh_parameters& parameters)
    {
        std::string channels;
        for (const wh::lidar_channels channel : wh::all_lidar_channels)
        {
            if (wh::has_flag(parameters.channels, channel))
            {
                channels += std::format("{}{}", channels.empty() ? "" : ", ", channel_name(channel));
            }
        }
        std::string text;
        text += std::format("preset: {}\n", parameters.preset);
        text += std::format("elevations_deg: {}\n", list_text(parameters.elevations_deg));
        text += std::format("azimuth_resolution_deg: {}\n", 360.0 / static_cast<double>(parameters.azimuth_count));
        text += std::format("min_range: {}\n", parameters.min_range);
        text += std::format("max_range: {}\n", parameters.max_range);
        text += std::format("range_noise: {}\n", parameters.range_noise);
        text += std::format("dropout: {}\n", parameters.dropout);
        text += std::format("intensity:\n  gain: {}\n", parameters.gain);
        text += std::format("  range_exponent: {}\n", parameters.range_exponent);
        text += std::format("  ring_gains: {}\n", list_text(parameters.ring_gains));
        text += std::format(
            "encoding: {}\n", parameters.encoding == wh::lidar_encoding::quantized16 ? "quantized16" : "float32");
        text += std::format("channels: [{}]\n", channels);
        return text;
    }

    Eigen::Vector3d beam_direction(const raycast_mesh_parameters& parameters, const std::size_t beam)
    {
        const std::size_t rings = parameters.elevations_deg.size();
        const double elevation = radians(parameters.elevations_deg[beam % rings]);
        const double azimuth = azimuth_of(parameters, beam / rings);
        return { std::cos(elevation) * std::cos(azimuth),
                 std::cos(elevation) * std::sin(azimuth),
                 std::sin(elevation) };
    }

    result<raycast_mesh_gpu> raycast_mesh_gpu::create(
        rhi::render_hardware_interface& hardware_interface, const graphics::shader_library& shaders)
    {
        const auto shader = shaders.find("raycast_mesh.main.cs"_shader_id);
        if (!shader)
        {
            return std::unexpected{ make_error(
                generic_error_kind::invalid_configuration, "the World's shaders have no raycast_mesh.main.cs") };
        }
        rhi::pipelines pipelines{ hardware_interface };
        const std::array root_parameters{ rhi::root_parameter{ .kind = rhi::root_parameter_kind::constant_buffer,
                                                               .shader_register = 0 } };
        auto signature =
            pipelines.create_root_signature({ .parameters = root_parameters, .debug_name = "raycast_mesh" });
        if (!signature)
        {
            return std::unexpected{ std::move(signature).error() };
        }
        auto pipeline = pipelines.create_pipeline(
            rhi::compute_pipeline_description{
                .root_signature = *signature, .compute_shader = shader->bytecode, .debug_name = "raycast_mesh" });
        if (!pipeline)
        {
            return std::unexpected{ std::move(pipeline).error() };
        }
        return raycast_mesh_gpu{ .memory = rhi::resources{ hardware_interface }, .pipeline = *pipeline };
    }

    raycast_mesh::raycast_mesh(
        const raycast_mesh_gpu& gpu,
        raycast_mesh_parameters parameters,
        const std::uint64_t seed,
        const bool skip_own_vehicle) noexcept :
        gpu_{ gpu },
        parameters_{ std::move(parameters) },
        seed_{ seed },
        skip_own_vehicle_{ skip_own_vehicle }
    {}

    result<std::unique_ptr<raycast_mesh>> raycast_mesh::create(
        const raycast_mesh_gpu& gpu,
        raycast_mesh_parameters parameters,
        const std::uint64_t seed,
        const bool skip_own_vehicle)
    {
        std::unique_ptr<raycast_mesh> model{ new raycast_mesh{ gpu, std::move(parameters), seed, skip_own_vehicle } };
        const raycast_mesh_parameters& p = model->parameters_;
        const std::size_t beams = p.beam_count();

        std::vector<std::array<float, 4>> rings;
        for (std::size_t ring = 0; ring < p.elevations_deg.size(); ++ring)
        {
            const double elevation = radians(p.elevations_deg[ring]);
            rings.push_back(
                { static_cast<float>(std::cos(elevation)),
                  static_cast<float>(std::sin(elevation)),
                  static_cast<float>(p.ring_gains[ring]),
                  0.0F });
        }
        std::vector<std::array<float, 2>> azimuths;
        for (std::size_t i = 0; i < p.azimuth_count; ++i)
        {
            const double azimuth = azimuth_of(p, i);
            azimuths.push_back({ static_cast<float>(std::cos(azimuth)), static_cast<float>(std::sin(azimuth)) });
        }
        model->directions_.reserve(beams);
        for (std::size_t beam = 0; beam < beams; ++beam)
        {
            model->directions_.push_back(beam_direction(p, beam).cast<float>());
        }

        auto ring_table = upload_buffer(gpu.memory, rings, "lidar rings");
        auto azimuth_table = upload_buffer(gpu.memory, azimuths, "lidar azimuths");
        auto constants = gpu_buffer::create(
            gpu.memory,
            { .size = sizeof(trace_constants),
              .usage = rhi::buffer_usage::constant,
              .memory = rhi::memory_type::upload,
              .debug_name = "lidar constants" });
        auto returns = gpu_buffer::create(
            gpu.memory,
            { .size = beams * sizeof(beam_return),
              .usage = rhi::buffer_usage::unordered_access | rhi::buffer_usage::copy_source,
              .debug_name = "lidar returns" });
        auto readback = gpu_buffer::create(
            gpu.memory,
            { .size = beams * sizeof(beam_return),
              .usage = rhi::buffer_usage::copy_destination,
              .memory = rhi::memory_type::readback,
              .debug_name = "lidar readback" });
        for (const result<gpu_buffer>* buffer : { &ring_table, &azimuth_table, &constants, &returns, &readback })
        {
            if (!*buffer)
            {
                return std::unexpected{ buffer->error() };
            }
        }
        model->rings_ = std::move(*ring_table);
        model->azimuths_ = std::move(*azimuth_table);
        model->constants_ = std::move(*constants);
        model->returns_ = std::move(*returns);
        model->readback_ = std::move(*readback);
        return model;
    }

    result<void> raycast_mesh::record_gpu_work(const sensor_capture& capture, const sensor_pass& pass)
    {
        const Eigen::Vector3f origin = capture.pose.translation.cast<float>();
        const Eigen::Matrix3f rotation = capture.pose.rotation.normalized().toRotationMatrix().cast<float>();
        const std::array<double, 3> fourth{ parameters_.min_range, parameters_.range_noise, parameters_.dropout };
        const ray_visibility visible = visible_from(capture.state, capture.host_index, skip_own_vehicle_);
        const std::uint64_t seed = simulation::mix_seed(seed_, capture.state.step_index);
        const auto beams = static_cast<std::uint32_t>(parameters_.beam_count());

        trace_constants constants{
            .top_level = pass.top_level.value,
            .instances = pass.instances.value,
            .rings = rings_.srv().value,
            .azimuths = azimuths_.srv().value,
            .returns = returns_.uav().value,
            .ring_count = static_cast<std::uint32_t>(parameters_.elevations_deg.size()),
            .azimuth_count = parameters_.azimuth_count,
            .ray_mask = visible.mask,
            .origin = { origin.x(), origin.y(), origin.z() },
            .max_range = static_cast<float>(parameters_.max_range),
            .rotation = {},
            .seed_low = static_cast<std::uint32_t>(seed),
            .seed_high = static_cast<std::uint32_t>(seed >> 32),
            .gain = static_cast<float>(parameters_.gain),
            .range_exponent = static_cast<float>(parameters_.range_exponent),
            .own_host = visible.own_host,
            .group = visible.group,
            .reject_candidates = visible.reject_candidates ? 1U : 0U,
            .padding = 0,
        };
        for (int row = 0; row < 3; ++row)
        {
            constants.rotation[static_cast<std::size_t>(row)] = {
                rotation(row, 0),
                rotation(row, 1),
                rotation(row, 2),
                static_cast<float>(fourth[static_cast<std::size_t>(row)]),
            };
        }
        std::memcpy(constants_.bytes().data(), &constants, sizeof(constants));

        pass.commands.set_pipeline(gpu_.pipeline);
        pass.commands.set_root_constant_buffer(0, constants_.address());
        pass.commands.dispatch((beams + group_size - 1) / group_size, 1, 1);
        const rhi::buffer_barrier to_copy{
            .buffer = returns_.handle(),
            .before = rhi::access_states::unordered_access,
            .after = rhi::access_states::copy_source,
        };
        pass.commands.barrier({}, std::span{ &to_copy, 1 }, {});
        pass.commands.copy_buffer(readback_.handle(), 0, returns_.handle(), 0, beams * sizeof(beam_return));
        return {};
    }

    std::span<const beam_return> raycast_mesh::returns() const
    {
        return { reinterpret_cast<const beam_return*>(readback_.bytes().data()), parameters_.beam_count() };
    }

    result<sensor_output> raycast_mesh::finish(const sensor_capture& /*capture*/)
    {
        const std::span<const beam_return> beams = returns();
        const bool quantized = parameters_.encoding == wh::lidar_encoding::quantized16;
        const auto wants = [&](const wh::lidar_channels channel)
        { return wh::has_flag(parameters_.channels, channel); };
        const bool intensity = wants(wh::lidar_channels::intensity);
        const bool ring = wants(wh::lidar_channels::ring);
        const bool label = wants(wh::lidar_channels::label);
        const std::size_t rings = parameters_.elevations_deg.size();

        wh::lidar_points points;
        points.encoding = parameters_.encoding;
        points.channels = parameters_.channels;
        constexpr float largest = std::numeric_limits<std::int16_t>::max();
        // 5 mm, or as fine as max_range allows
        points.scale = std::max(wh::default_lidar_scale, static_cast<float>(parameters_.max_range) / largest * 1.0001F);
        const auto count = static_cast<std::size_t>(std::ranges::count_if(beams, &beam_return::hit));
        points.point_count = static_cast<std::uint32_t>(count);
        points.quantized_positions.resize(quantized ? count : 0);
        points.positions.resize(quantized ? 0 : count);
        points.intensity.resize(intensity ? count : 0);
        points.ring.resize(ring ? count : 0);
        points.labels.resize(label ? count : 0);
        points.time_offsets.resize(wants(wh::lidar_channels::time_offset) ? count : 0);

        // Per point of the sweep: no temporaries, so a Debug World keeps up
        const auto to_units = [scale = points.scale](const float value)
        { return static_cast<std::int16_t>(std::lround(value / scale)); };
        std::size_t next = 0;
        for (std::size_t beam = 0; beam < beams.size(); ++beam)
        {
            const beam_return& hit = beams[beam];
            if (!hit.hit())
            {
                continue;
            }
            const float* const direction = directions_[beam].data();
            if (quantized)
            {
                std::int16_t* const position = points.quantized_positions[next].data();
                position[0] = to_units(direction[0] * hit.range);
                position[1] = to_units(direction[1] * hit.range);
                position[2] = to_units(direction[2] * hit.range);
            }
            else
            {
                float* const position = points.positions[next].data();
                position[0] = direction[0] * hit.range;
                position[1] = direction[1] * hit.range;
                position[2] = direction[2] * hit.range;
            }
            if (intensity)
            {
                points.intensity[next] = hit.intensity();
            }
            if (ring)
            {
                points.ring[next] = static_cast<std::uint8_t>(beam % rings);
            }
            if (label)
            {
                points.labels[next] = hit.label();
            }
            ++next;
        }
        sensor_output output;
        output.payload = std::move(points);
        return output;
    }

    sensor_model_descriptor raycast_mesh_descriptor(const std::optional<raycast_mesh_gpu>& gpu)
    {
        const auto resolved = [](const wh::kind_parameters& kind_parameters,
                                 const std::string_view parameters,
                                 const world_asset::manifest& world,
                                 std::vector<std::string>& warnings)
        {
            const auto* lidar = std::get_if<wh::lidar_kind_parameters>(&kind_parameters);
            return resolve_raycast_mesh(
                parameters,
                lidar != nullptr ? *lidar : wh::lidar_kind_parameters{},
                world.has(world_asset::pack_capability::reflectivity),
                warnings);
        };

        sensor_model_descriptor descriptor;
        descriptor.info.name = "raycast_mesh";
        descriptor.info.version = "1";
        descriptor.info.kind = wh::sensor_kind::lidar;
        descriptor.info.pose_bindings = { wh::pose_binding::vehicle, wh::pose_binding::world };
        descriptor.info.world_content = { wh::world_content::mesh };
        descriptor.info.parameters_schema = parameters_schema;
        descriptor.info.default_rate_hz = 10.0F;
        descriptor.resolve = [resolved](
                                 const wh::kind_parameters& kind_parameters,
                                 const std::string_view parameters,
                                 const world_asset::manifest& world)
        {
            effective_sensor effective{ .parameters = std::string{ parameters } };
            // The schema's check leaves nothing to fail here; if it does, create says so
            if (auto values = resolved(kind_parameters, parameters, world, effective.warnings))
            {
                effective.parameters = to_yaml(*values);
            }
            return effective;
        };
        descriptor.tile_radius = [](const std::string_view effective_parameters) -> std::optional<double>
        {
            std::vector<std::string> ignored;
            const auto parameters = resolve_raycast_mesh(effective_parameters, {}, true, ignored);
            return parameters ? std::optional{ parameters->max_range } : std::nullopt;
        };
        descriptor.create = [gpu, resolved](const sensor_creation& creation) -> result<sensor_model>
        {
            if (!gpu)
            {
                return std::unexpected{ make_error(
                    generic_error_kind::logic_error, "raycast_mesh needs a GPU with DXR 1.1") };
            }
            const run_sensor& sensor = creation.sensor;
            std::vector<std::string> ignored;
            auto parameters = resolved(sensor.kind_parameters, sensor.parameters, creation.world, ignored);
            if (!parameters)
            {
                return std::unexpected{ std::move(parameters).error() };
            }
            // A world-bound sensor isn't on its host's vehicle
            const auto* lidar = std::get_if<wh::lidar_kind_parameters>(&sensor.kind_parameters);
            const bool skip_own_vehicle =
                sensor.pose_binding == wh::pose_binding::vehicle && !(lidar != nullptr && lidar->see_own_vehicle);
            auto model = raycast_mesh::create(*gpu, std::move(*parameters), sensor.seed, skip_own_vehicle);
            if (!model)
            {
                return std::unexpected{ std::move(model).error() };
            }
            return sensor_model{ std::unique_ptr<gpu_sensor_model>{ std::move(*model) } };
        };
        return descriptor;
    }
} // namespace avis::world::sensors
