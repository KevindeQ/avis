#ifndef AVIS_SIMULATION_RUN_FILES_H
#define AVIS_SIMULATION_RUN_FILES_H

// The three kinds of run file (docs/design/04-scenario-and-dataset.md §1, §2.2–§2.4) as plain aggregates: a scenario
// (avis_scenario: 2) that references one world setup (avis_world_setup: 1) and one host setup (avis_host_setup: 1) per
// host. Defaults are those of 04's examples where the schema implies one.
//
// Paths are kept as written, relative to the file that contains them (04 §2.1). Free-form parameter blocks (a model's,
// a sensor's) are YAML text, as they travel in the protocol (02 §5.8, 02a §4.5). Keys the loader doesn't know are kept
// in unknown_keys, so saving doesn't drop them. No yaml-cpp and no network types here.

#include "avis/simulation/literals.h"
#include "avis/simulation/time.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace avis::simulation
{
    // --- Common ---

    enum class run_file_kind : std::uint8_t
    {
        scenario,
        world_setup,
        host_setup
    };

    // The type key: "avis_scenario", "avis_world_setup", "avis_host_setup"
    std::string_view type_key(run_file_kind kind) noexcept;

    // The schema version this build reads and writes
    inline constexpr int scenario_schema_version = 2;
    inline constexpr int world_setup_schema_version = 1;
    inline constexpr int host_setup_schema_version = 1;

    int schema_version(run_file_kind kind) noexcept;

    // A file this one references, with the content hash that pins it (04 §2.6). The hash is absent in a file that was
    // never saved with it (a placeholder); validation reports it.
    struct file_reference
    {
        std::string path;
        std::optional<std::uint64_t> hash;

        bool operator==(const file_reference&) const = default;
    };

    // A key the loader didn't know, with its value as YAML text, kept for saving
    struct unknown_key
    {
        std::string path; // from the file's root, without the diagnostics' role prefix: "visualization.lidar.colour"
        std::string yaml;

        bool operator==(const unknown_key&) const = default;
    };

    // The value `auto` (run_anchor, active_radius)
    struct automatic
    {
        bool operator==(const automatic&) const = default;
    };

    // --- Scenario (04 §2.2) ---

    // `duration: recorded`: the world setup's window (05 §6.4)
    struct recorded_duration
    {
        bool operator==(const recorded_duration&) const = default;
    };

    struct simulation_settings
    {
        simulation_duration timestep = default_delta_time;
        std::uint64_t random_seed = 0;
        std::variant<recorded_duration, simulation_duration> duration = recorded_duration{};
        double time_scale = 1.0; // the initial speed; the UI can change it

        bool operator==(const simulation_settings&) const = default;
    };

    struct host_entry
    {
        std::string id; // the scenario's id for the host; the bound Driver Host takes it for the session (02 §5.4)
        file_reference setup;
        std::string spawn; // a spawn of the world setup
        std::optional<std::string> route; // a route of the world setup
        std::string visibility_group = "shared"; // 05 §6.3

        bool operator==(const host_entry&) const = default;
    };

    enum class lidar_color_mode : std::uint8_t
    {
        intensity,
        height,
        ring,
        label,
        uniform
    };

    struct lidar_visualization
    {
        lidar_color_mode color_mode = lidar_color_mode::intensity;
        double point_size = 0.05; // metres (at least 1 px on screen)

        bool operator==(const lidar_visualization&) const = default;
    };

    // `sun: world`: the main drive's sun (04a §8)
    struct world_sun
    {
        bool operator==(const world_sun&) const = default;
    };

    // A sun other than the world's, sent to the World as the run's sun override (02 §5.5)
    struct sun_override
    {
        angle azimuth;
        angle elevation;
        double illuminance = 0.0; // lux

        bool operator==(const sun_override&) const = default;
    };

    struct environment_visualization
    {
        std::variant<world_sun, sun_override> sun = world_sun{};
        std::string sky = "procedural";

        bool operator==(const environment_visualization&) const = default;
    };

    enum class camera_mode : std::uint8_t
    {
        follow,
        free_fly
    };

    struct follow_camera
    {
        std::string target; // a host id; empty: the first host
        std::array<double, 3> offset{ -8.0, 0.0, 3.0 }; // metres, in the target's vehicle frame
        simulation_duration lag = std::chrono::milliseconds{ 300 };

        bool operator==(const follow_camera&) const = default;
    };

    struct camera_visualization
    {
        camera_mode mode = camera_mode::follow;
        follow_camera follow;

        bool operator==(const camera_visualization&) const = default;
    };

    struct plot_settings
    {
        std::vector<std::string> signals; // "host-a/control.steering"

        bool operator==(const plot_settings&) const = default;
    };

    // Workbench only, never sent anywhere (apart from the sun override)
    struct visualization_settings
    {
        lidar_visualization lidar;
        environment_visualization environment;
        camera_visualization camera;
        std::map<std::string, std::vector<std::string>> layers; // host id -> debug layers on at start (12 §11.2)
        std::vector<plot_settings> plots; // signal plots open at start (12 §11.3)

        // Marker kinds, or model_event:<name>, that pause (03 §5.3); when set, replaces workbench.yaml's list, even
        // when empty. pause_set::from_strings parses it (validation, 15.5).
        std::optional<std::vector<std::string>> pause_on;

        bool operator==(const visualization_settings&) const = default;
    };

    struct scenario
    {
        std::string name;
        std::string description;
        simulation_settings simulation;
        file_reference world; // the world setup
        std::vector<host_entry> hosts;
        visualization_settings visualization;
        std::vector<unknown_key> unknown_keys;

        bool operator==(const scenario&) const = default;
    };

    // --- World setup (04 §2.3) ---

    struct pinned_world
    {
        std::string id; // resolved by the World through its own configuration (01 §7)
        std::optional<std::uint64_t> manifest_hash; // pins the world asset pack (04a §6.2)

        bool operator==(const pinned_world&) const = default;
    };

    // A window in frames of the main drive's reference timeline (04 §4.2a)
    struct frame_window
    {
        std::uint64_t start = 0;
        std::uint64_t end = 0;

        bool operator==(const frame_window&) const = default;
    };

    // A window in recorded time
    struct time_window
    {
        simulation_duration start{};
        simulation_duration end{};

        bool operator==(const time_window&) const = default;
    };

    // A pose in the run frame; without z, the height comes from the ground rule (02a §6.2)
    struct setup_pose
    {
        double x = 0.0;
        double y = 0.0;
        std::optional<double> z;
        angle yaw;

        bool operator==(const setup_pose&) const = default;
    };

    enum class stationary_actors : std::uint8_t
    {
        keep,
        remove
    };

    // A stationary actor of the setup
    struct added_actor
    {
        std::string class_name; // the class table's name (`class` in the file)
        setup_pose pose;
        std::array<double, 3> extent{}; // metres

        bool operator==(const added_actor&) const = default;
    };

    struct actor_settings
    {
        bool recorded = true; // recorded actors on their tracks (05 §6.1)
        stationary_actors stationary = stationary_actors::keep;
        std::vector<added_actor> added;

        bool operator==(const actor_settings&) const = default;
    };

    // A route of the world asset pack, by name
    struct pack_route
    {
        std::string name;

        bool operator==(const pack_route&) const = default;
    };

    // A route drawn in the run frame; heights from the ground
    struct drawn_route
    {
        std::string name;
        std::vector<std::array<double, 2>> points; // run-frame x, y
        std::vector<double> speed_hints; // m/s, one per point when given

        bool operator==(const drawn_route&) const = default;
    };

    using route_definition = std::variant<pack_route, drawn_route>;

    // The name of a route of either kind
    const std::string& route_name(const route_definition& route) noexcept;

    // A spawn at a distance along a route
    struct route_spawn
    {
        std::string route;
        double at = 0.0; // metres along the route

        bool operator==(const route_spawn&) const = default;
    };

    struct pose_spawn
    {
        setup_pose pose;

        bool operator==(const pose_spawn&) const = default;
    };

    struct spawn_point
    {
        std::string name;
        std::variant<route_spawn, pose_spawn> placement;

        bool operator==(const spawn_point&) const = default;
    };

    struct world_setup
    {
        std::string name;
        pinned_world world;
        std::variant<frame_window, time_window> window; // sets t = 0 to the window's start
        actor_settings actors;
        std::vector<route_definition> routes;
        std::vector<spawn_point> spawns;
        std::variant<automatic, cell_xyz> run_anchor = automatic{}; // auto: the first spawn's cell (04a §2.3)
        std::variant<automatic, double> active_radius = automatic{}; // auto (05 §5.2), or metres

        std::vector<unknown_key> unknown_keys;

        bool operator==(const world_setup&) const = default;
    };

    // --- Host setup (04 §2.4) ---

    struct vehicle_files
    {
        file_reference contact_mesh; // glTF in the vehicle frame (05 §7.1)
        std::optional<file_reference> display_model;

        bool operator==(const vehicle_files&) const = default;
    };

    // The fixed set of sensor kinds (02a §4.1)
    enum class sensor_kind : std::uint8_t
    {
        camera,
        lidar,
        gnss_imu
    };

    // What a mount is relative to (02a §4.4)
    enum class pose_binding : std::uint8_t
    {
        vehicle,
        world
    };

    // [x, y, z, roll, pitch, yaw]: metres and angles, relative to the binding target (the vehicle frame for vehicle)
    struct mount_pose
    {
        std::array<double, 3> position{};
        std::array<angle, 3> rotation{}; // roll, pitch, yaw

        bool operator==(const mount_pose&) const = default;
    };

    // The camera kind's parameters (02a §4.3), all optional. Enumerations are kept as their names; the protocol mapping
    // (15.9) and validation check them.
    struct camera_kind_settings
    {
        std::optional<std::uint32_t> width;
        std::optional<std::uint32_t> height;
        std::optional<std::string> format; // pixel format: rgb8, …
        std::optional<std::string> encoding; // raw, qoi, png, jpeg; absent: the World chooses (02a §5.4)
        std::optional<std::string> calibration; // a requested calibration, as YAML text
        std::optional<double> max_distance; // metres; the protocol's default is 500 m
        std::optional<bool> see_own_vehicle; // the protocol's default is false (D-243)

        bool operator==(const camera_kind_settings&) const = default;
    };

    // The lidar kind's parameters (02a §4.3), all optional
    struct lidar_kind_settings
    {
        std::optional<std::string> encoding; // float32, quantized16
        std::optional<std::vector<std::string>> channels; // intensity, ring, …
        std::optional<bool> see_own_vehicle;

        bool operator==(const lidar_kind_settings&) const = default;
    };

    // A sensor of the host (02a §4.5). Kind parameters of another kind than `kind` are refused by validation (15.5).
    struct sensor_entry
    {
        std::string name; // unique per host
        sensor_kind kind = sensor_kind::camera;
        std::string model; // from the World's catalogue
        pose_binding binding = pose_binding::vehicle; // `pose_binding` in the file
        mount_pose mount;
        std::optional<double> rate_hz; // absent: the model's default_rate_hz
        simulation_duration phase{}; // `phase_ns` on the wire
        std::optional<camera_kind_settings> camera;
        std::optional<lidar_kind_settings> lidar;
        std::string parameters; // YAML text, validated by the model's schema; empty: none

        bool operator==(const sensor_entry&) const = default;
    };

    struct model_settings
    {
        std::string name; // one built-in model per host (05a §3)
        std::string parameters; // YAML text, validated by the model's schema; empty: none

        bool operator==(const model_settings&) const = default;
    };

    // Switches for the privileged requests (02a §6.1); false refuses the request
    struct privileged_settings
    {
        bool ideal_objects = true;
        bool world_geometry = true;

        bool operator==(const privileged_settings&) const = default;
    };

    struct host_setup
    {
        std::string name;
        vehicle_files vehicle;
        std::vector<sensor_entry> sensors;
        model_settings model;
        privileged_settings privileged;
        std::uint32_t actuation_delay = 0; // whole steps (05a §5.3)
        std::vector<unknown_key> unknown_keys;

        bool operator==(const host_setup&) const = default;
    };

    // --- Enumerations as their file names ---

    std::string_view to_string(run_file_kind value) noexcept;
    std::string_view to_string(lidar_color_mode value) noexcept;
    std::string_view to_string(camera_mode value) noexcept;
    std::string_view to_string(stationary_actors value) noexcept;
    std::string_view to_string(sensor_kind value) noexcept;
    std::string_view to_string(pose_binding value) noexcept;

    // The value with that name, or nullopt. T is one of the enumerations above.
    template<typename T>
    std::optional<T> from_string(std::string_view name) noexcept;

    template<>
    std::optional<run_file_kind> from_string<run_file_kind>(std::string_view name) noexcept;
    template<>
    std::optional<lidar_color_mode> from_string<lidar_color_mode>(std::string_view name) noexcept;
    template<>
    std::optional<camera_mode> from_string<camera_mode>(std::string_view name) noexcept;
    template<>
    std::optional<stationary_actors> from_string<stationary_actors>(std::string_view name) noexcept;
    template<>
    std::optional<sensor_kind> from_string<sensor_kind>(std::string_view name) noexcept;
    template<>
    std::optional<pose_binding> from_string<pose_binding>(std::string_view name) noexcept;
} // namespace avis::simulation

#endif
