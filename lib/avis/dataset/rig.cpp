#include "avis/dataset/rig.h"

#include "yaml_text.h"

#include "avis/dataset/error.h"
#include "avis/detail/yaml_reader.h"
#include "avis/io/mapped_file.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <set>
#include <string>
#include <utility>

namespace avis::dataset
{
    namespace
    {
        constexpr std::array sensor_kinds{
            std::pair{ "camera", sensor_kind::camera }, std::pair{ "lidar", sensor_kind::lidar },
            std::pair{ "imu", sensor_kind::imu },       std::pair{ "gnss", sensor_kind::gnss },
            std::pair{ "ins", sensor_kind::ins },       std::pair{ "wheel_odometry", sensor_kind::wheel_odometry },
        };

        constexpr std::array time_sources{
            std::pair{ "sensor", time_source::sensor },
            std::pair{ "host", time_source::host },
            std::pair{ "gnss", time_source::gnss },
            std::pair{ "unknown", time_source::unknown },
        };

        // Within this of 1 a quaternion's norm is a unit's (the same tolerance as the world asset pack's rotations)
        constexpr double unit_tolerance = 1e-6;

        class rig_parser : public avis::detail::yaml_reader<dataset_error_kind>
        {
        public:
            explicit rig_parser(const std::string_view source) : yaml_reader{ source, dataset_error_kind::pack_invalid }
            {}

            rig parse(const std::string& document) const
            {
                const YAML::Node root = load(document);
                const std::int64_t version = integer(root, "avis_rig", "avis_rig");
                if (version != rig_format_version)
                {
                    fail(
                        root["avis_rig"],
                        "avis_rig",
                        std::format("is {}; this build reads {}", version, rig_format_version));
                }

                rig rig;
                if (const YAML::Node vehicle = root["vehicle"]; present(vehicle))
                {
                    rig.vehicle = detail::flow_texts(map(vehicle, "vehicle"));
                }

                const YAML::Node sensors = map(root, "sensors", "sensors");
                for (const auto& item : sensors)
                {
                    const std::string id = text(item.first, "sensors");
                    rig.sensors.push_back(parse_sensor(id, item.second, std::format("sensors.{}", id)));
                }
                std::ranges::sort(rig.sensors, {}, &sensor::id);
                for (std::size_t index = 1; index < rig.sensors.size(); ++index)
                {
                    if (rig.sensors[index].id == rig.sensors[index - 1].id)
                    {
                        fail(sensors, "sensors", std::format("lists '{}' twice", rig.sensors[index].id));
                    }
                }
                return rig;
            }

        private:
            template<typename Value, std::size_t Size>
            Value choice(
                const YAML::Node& node,
                const std::string_view path,
                const std::array<std::pair<const char*, Value>, Size>& choices) const
            {
                const std::string value = text(node, path);
                for (const auto& [name, choice] : choices)
                {
                    if (value == name)
                    {
                        return choice;
                    }
                }
                std::string names;
                for (const auto& [name, choice] : choices)
                {
                    names += names.empty() ? name : std::format(", {}", name);
                }
                fail(node, path, std::format("'{}' isn't one of {}", value, names));
            }

            sensor parse_sensor(const std::string& id, const YAML::Node& node, const std::string& path) const
            {
                map(node, path);
                sensor sensor;
                sensor.id = id;
                sensor.kind = choice(member(node, "kind", path + ".kind"), path + ".kind", sensor_kinds);
                if (const YAML::Node stream = node["stream"]; present(stream))
                {
                    sensor.stream = text(stream, path + ".stream");
                }
                if (const YAML::Node model = node["model"]; present(model))
                {
                    sensor.model = text(model, path + ".model");
                }
                if (sensor.kind == sensor_kind::camera)
                {
                    if (!sensor.model)
                    {
                        fail(node, path + ".model", "is missing; a camera has one");
                    }
                    sensor.intrinsics = parse_intrinsics(node, *sensor.model, path);
                }

                const std::string extrinsics_path = path + ".extrinsics";
                const YAML::Node extrinsics = map(node, "extrinsics", extrinsics_path);
                const YAML::Node translation = sequence(extrinsics, "translation", extrinsics_path + ".translation");
                const YAML::Node rotation = sequence(extrinsics, "rotation", extrinsics_path + ".rotation");
                if (translation.size() != 3)
                {
                    fail(translation, extrinsics_path + ".translation", "doesn't have three numbers");
                }
                if (rotation.size() != 4)
                {
                    fail(rotation, extrinsics_path + ".rotation", "doesn't have four numbers (w, x, y, z)");
                }
                for (std::size_t axis = 0; axis < 3; ++axis)
                {
                    sensor.extrinsics.translation[static_cast<Eigen::Index>(axis)] =
                        number(translation[axis], extrinsics_path + ".translation");
                }
                std::array<double, 4> wxyz{};
                for (std::size_t index = 0; index < 4; ++index)
                {
                    wxyz[index] = number(rotation[index], extrinsics_path + ".rotation");
                }
                sensor.extrinsics.rotation = Eigen::Quaterniond{ wxyz[0], wxyz[1], wxyz[2], wxyz[3] };
                if (std::abs(sensor.extrinsics.rotation.norm() - 1.0) > unit_tolerance || wxyz[0] < 0.0)
                {
                    fail(rotation, extrinsics_path + ".rotation", "isn't a unit quaternion (w, x, y, z) with w ≥ 0");
                }
                if (const YAML::Node uncertainty = extrinsics["uncertainty"]; present(uncertainty))
                {
                    const std::string uncertainty_path = extrinsics_path + ".uncertainty";
                    for (const auto& item : map(uncertainty, uncertainty_path))
                    {
                        const std::string name = text(item.first, uncertainty_path);
                        sensor.extrinsics_uncertainty[name] =
                            number(item.second, std::format("{}.{}", uncertainty_path, name), 0.0);
                    }
                }

                if (const YAML::Node source = node["time_source"]; present(source))
                {
                    sensor.time_source = choice(source, path + ".time_source", time_sources);
                }
                if (const YAML::Node latency = node["latency_s"]; present(latency))
                {
                    sensor.latency_s = number(latency, path + ".latency_s");
                }
                if (const YAML::Node properties = node["properties"]; present(properties))
                {
                    sensor.properties = detail::flow_texts(map(properties, path + ".properties"));
                }
                return sensor;
            }

            intrinsics
                parse_intrinsics(const YAML::Node& sensor, const std::string& model, const std::string& path) const
            {
                const std::string intrinsics_path = path + ".intrinsics";
                const YAML::Node node = map(sensor, "intrinsics", intrinsics_path);

                const auto check_keys = [&](const std::initializer_list<std::string_view> expected)
                {
                    std::set<std::string, std::less<>> keys;
                    for (const auto& item : node)
                    {
                        keys.insert(text(item.first, intrinsics_path));
                    }
                    std::string names;
                    for (const std::string_view name : expected)
                    {
                        names += names.empty() ? std::string{ name } : std::format(", {}", name);
                    }
                    if (keys.size() != expected.size() ||
                        !std::ranges::all_of(
                            expected, [&](const std::string_view name) { return keys.contains(name); }))
                    {
                        fail(node, intrinsics_path, std::format("a {} camera has exactly {}", model, names));
                    }
                };
                const auto size = [&](const std::string_view key)
                {
                    return static_cast<std::uint32_t>(integer(
                        node,
                        key,
                        std::format("{}.{}", intrinsics_path, key),
                        1,
                        std::numeric_limits<std::uint32_t>::max()));
                };
                const auto value = [&](const std::string_view key)
                { return number(node, key, std::format("{}.{}", intrinsics_path, key)); };

                if (model == "pinhole")
                {
                    check_keys({ "width", "height", "fx", "fy", "cx", "cy", "k1", "k2", "p1", "p2", "k3" });
                    return pinhole_intrinsics{
                        .width = size("width"),
                        .height = size("height"),
                        .fx = value("fx"),
                        .fy = value("fy"),
                        .cx = value("cx"),
                        .cy = value("cy"),
                        .k1 = value("k1"),
                        .k2 = value("k2"),
                        .p1 = value("p1"),
                        .p2 = value("p2"),
                        .k3 = value("k3"),
                    };
                }
                if (model == "mei")
                {
                    check_keys({ "width", "height", "xi", "k1", "k2", "p1", "p2", "gamma1", "gamma2", "u0", "v0" });
                    return mei_intrinsics{
                        .width = size("width"),
                        .height = size("height"),
                        .xi = value("xi"),
                        .k1 = value("k1"),
                        .k2 = value("k2"),
                        .p1 = value("p1"),
                        .p2 = value("p2"),
                        .gamma1 = value("gamma1"),
                        .gamma2 = value("gamma2"),
                        .u0 = value("u0"),
                        .v0 = value("v0"),
                    };
                }
                if (model == "kannala_brandt")
                {
                    check_keys({ "width", "height", "fx", "fy", "cx", "cy", "k1", "k2", "k3", "k4" });
                    return kannala_brandt_intrinsics{
                        .width = size("width"),
                        .height = size("height"),
                        .fx = value("fx"),
                        .fy = value("fy"),
                        .cx = value("cx"),
                        .cy = value("cy"),
                        .k1 = value("k1"),
                        .k2 = value("k2"),
                        .k3 = value("k3"),
                        .k4 = value("k4"),
                    };
                }
                fail(sensor["model"], path + ".model", std::format("'{}' isn't pinhole, mei or kannala_brandt", model));
            }
        };
    } // namespace

    std::string_view to_string(const sensor_kind kind) noexcept
    {
        for (const auto& [name, value] : sensor_kinds)
        {
            if (value == kind)
            {
                return name;
            }
        }
        return "unknown";
    }

    std::string_view to_string(const time_source source) noexcept
    {
        for (const auto& [name, value] : time_sources)
        {
            if (value == source)
            {
                return name;
            }
        }
        return "unknown";
    }

    std::optional<double> sensor::number_property(const std::string_view name) const
    {
        const auto found = properties.find(name);
        if (found == properties.end())
        {
            return std::nullopt;
        }
        const std::string& text = found->second;
        double value = 0.0;
        const auto [last, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (error != std::errc{} || last != text.data() + text.size() || !std::isfinite(value))
        {
            return std::nullopt;
        }
        return value;
    }

    const sensor* rig::find_sensor(const std::string_view id) const noexcept
    {
        const auto found = std::ranges::lower_bound(sensors, id, {}, &sensor::id);
        return found != sensors.end() && found->id == id ? &*found : nullptr;
    }

    result<rig> parse_rig(const std::string_view text, const std::string_view source)
    {
        try
        {
            return rig_parser{ source }.parse(std::string{ text });
        }
        catch (const avis::detail::yaml_failure& failure)
        {
            return std::unexpected(failure.error);
        }
        catch (const YAML::Exception& exception)
        {
            return std::unexpected(make_error(
                dataset_error_kind::pack_invalid, std::format("{}: isn't a rig: {}", source, exception.what())));
        }
    }

    result<rig> read_rig(const std::filesystem::path& path)
    {
        result<std::string> text = detail::read_text(path);
        if (!text)
        {
            return std::unexpected(std::move(text.error()));
        }
        return parse_rig(*text, path.filename().string());
    }
} // namespace avis::dataset
