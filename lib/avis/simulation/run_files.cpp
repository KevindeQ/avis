// The three kinds of run file (docs/design/04-scenario-and-dataset.md §2.2–§2.4)

#include "avis/simulation/run_files.h"

#include <array>
#include <cstddef>

namespace avis::simulation
{
    namespace
    {
        constexpr std::array<std::string_view, 3> run_file_kind_names{ "scenario", "world_setup", "host_setup" };
        constexpr std::array<std::string_view, 3> type_keys{ "avis_scenario", "avis_world_setup", "avis_host_setup" };
        constexpr std::array<std::string_view, 5> lidar_color_mode_names{
            "intensity", "height", "ring", "label", "uniform"
        };
        constexpr std::array<std::string_view, 2> camera_mode_names{ "follow", "free_fly" };
        constexpr std::array<std::string_view, 2> stationary_actors_names{ "keep", "remove" };
        constexpr std::array<std::string_view, 3> sensor_kind_names{ "camera", "lidar", "gnss_imu" };
        constexpr std::array<std::string_view, 2> pose_binding_names{ "vehicle", "world" };

        template<typename T, std::size_t N>
        std::string_view name_of(const std::array<std::string_view, N>& names, const T value) noexcept
        {
            const auto index = static_cast<std::size_t>(value);
            return index < N ? names[index] : std::string_view{ "unknown" };
        }

        template<typename T, std::size_t N>
        std::optional<T> value_of(const std::array<std::string_view, N>& names, const std::string_view name) noexcept
        {
            for (std::size_t i = 0; i < N; ++i)
            {
                if (names[i] == name)
                {
                    return static_cast<T>(i);
                }
            }
            return std::nullopt;
        }
    } // namespace

    std::string_view type_key(const run_file_kind kind) noexcept
    {
        return name_of(type_keys, kind);
    }

    int schema_version(const run_file_kind kind) noexcept
    {
        switch (kind)
        {
        case run_file_kind::scenario:
            return scenario_schema_version;
        case run_file_kind::world_setup:
            return world_setup_schema_version;
        case run_file_kind::host_setup:
            return host_setup_schema_version;
        }
        return 0;
    }

    const std::string& route_name(const route_definition& route) noexcept
    {
        return std::visit([](const auto& r) -> const std::string& { return r.name; }, route);
    }

    std::string_view to_string(const run_file_kind value) noexcept
    {
        return name_of(run_file_kind_names, value);
    }

    std::string_view to_string(const lidar_color_mode value) noexcept
    {
        return name_of(lidar_color_mode_names, value);
    }

    std::string_view to_string(const camera_mode value) noexcept
    {
        return name_of(camera_mode_names, value);
    }

    std::string_view to_string(const stationary_actors value) noexcept
    {
        return name_of(stationary_actors_names, value);
    }

    std::string_view to_string(const sensor_kind value) noexcept
    {
        return name_of(sensor_kind_names, value);
    }

    std::string_view to_string(const pose_binding value) noexcept
    {
        return name_of(pose_binding_names, value);
    }

    template<>
    std::optional<run_file_kind> from_string<run_file_kind>(const std::string_view name) noexcept
    {
        return value_of<run_file_kind>(run_file_kind_names, name);
    }

    template<>
    std::optional<lidar_color_mode> from_string<lidar_color_mode>(const std::string_view name) noexcept
    {
        return value_of<lidar_color_mode>(lidar_color_mode_names, name);
    }

    template<>
    std::optional<camera_mode> from_string<camera_mode>(const std::string_view name) noexcept
    {
        return value_of<camera_mode>(camera_mode_names, name);
    }

    template<>
    std::optional<stationary_actors> from_string<stationary_actors>(const std::string_view name) noexcept
    {
        return value_of<stationary_actors>(stationary_actors_names, name);
    }

    template<>
    std::optional<sensor_kind> from_string<sensor_kind>(const std::string_view name) noexcept
    {
        return value_of<sensor_kind>(sensor_kind_names, name);
    }

    template<>
    std::optional<pose_binding> from_string<pose_binding>(const std::string_view name) noexcept
    {
        return value_of<pose_binding>(pose_binding_names, name);
    }
} // namespace avis::simulation
