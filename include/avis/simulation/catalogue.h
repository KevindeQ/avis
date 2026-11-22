#ifndef AVIS_SIMULATION_CATALOGUE_H
#define AVIS_SIMULATION_CATALOGUE_H

// What the bound processes offer, as protocol-independent views (docs/design/02-communication.md §5.2, §5.3,
// 02a §4.2), and the catalogue checks of a run against them (04 §2.5). The protocol maps onto these views (15.9); the
// Workbench validates with them when a World and the hosts are bound, and its scenario editor picks worlds, routes,
// spawns and models from them. The World and the hosts re-validate on load and are the final authority.

#include "avis/simulation/diagnostic.h"
#include "avis/simulation/load_result.h"
#include "avis/simulation/parameter_schema.h"
#include "avis/simulation/run_files.h"
#include "avis/simulation/time.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::simulation
{
    // What a world asset pack offers (04a §6.2)
    enum class world_capability : std::uint8_t
    {
        recorded_actors,
        stationary_actors,
        semantics,
        textures,
        reflectivity
    };

    // What a sensor model needs from the world (02a §4.2)
    enum class world_content : std::uint8_t
    {
        mesh, // every world has one
        textures,
        semantics,
        reflectivity,
        actors // recorded or stationary actors
    };

    std::string_view to_string(world_capability value) noexcept;
    std::string_view to_string(world_content value) noexcept;

    // The main drive's recorded time, on the recording's own clock
    struct recorded_time_range
    {
        simulation_duration start{};
        simulation_duration end{};

        simulation_duration length() const noexcept
        {
            return end - start;
        }

        bool operator==(const recorded_time_range&) const = default;
    };

    // A world the World can serve (02 §5.2's world_entry)
    struct catalogue_world
    {
        std::string id;
        std::string name;
        std::optional<std::uint64_t> manifest_hash; // absent: the World reported none this build can read
        std::vector<world_capability> capabilities;
        std::vector<std::string> routes; // the pack's route names
        std::vector<std::string> spawns; // the pack's spawn names
        recorded_time_range recorded_time;
        std::string main_drive;

        // The frames of the main drive's reference timeline (04 §4.2a). world_entry doesn't carry it yet, so the
        // protocol mapping leaves it absent; a frame window is then not checked against the recorded time.
        std::optional<std::uint64_t> frame_count;

        bool has(world_capability capability) const noexcept;

        // Whether the world has what a sensor model needs
        bool provides(world_content content) const noexcept;

        bool operator==(const catalogue_world&) const = default;
    };

    // A sensor model built into the World (02a §4.2)
    struct catalogue_sensor_model
    {
        std::string name;
        std::string version;
        sensor_kind kind = sensor_kind::camera;
        std::vector<simulation::pose_binding> pose_bindings;
        std::vector<simulation::world_content> world_content;

        // The parsed parameters schema; when schema_error isn't empty it didn't parse, and schema is empty
        parameter_schema schema;
        std::string schema_error;

        double default_rate_hz = 0.0; // when a sensor gives no rate
        bool privileged = false; // a model a real vehicle couldn't have

        bool operator==(const catalogue_sensor_model&) const = default;
    };

    struct world_catalogue
    {
        std::vector<catalogue_world> worlds;
        std::vector<catalogue_sensor_model> sensor_models;

        // nullptr when there's none of that name
        const catalogue_world* find_world(std::string_view id) const noexcept;
        const catalogue_sensor_model* find_sensor_model(std::string_view name) const noexcept;

        bool operator==(const world_catalogue&) const = default;
    };

    // A driving model of a host's built-in registry (05a §3)
    struct catalogue_model
    {
        std::string name;
        std::string version;
        std::string description;

        // As for a sensor model: when schema_error isn't empty the schema didn't parse
        parameter_schema schema;
        std::string schema_error;

        bool operator==(const catalogue_model&) const = default;
    };

    struct host_catalogue
    {
        std::string host_id; // the host's own id, which can differ from the scenario's (02 §5.4)
        std::vector<catalogue_model> models;

        const catalogue_model* find_model(std::string_view name) const noexcept;

        bool operator==(const host_catalogue&) const = default;
    };

    // The catalogue problems of the run, with the key paths and locations of validate_local (15.5). hosts[i] is the
    // catalogue of the host bound to the scenario's hosts[i]; the hosts past the end of the span aren't bound and
    // aren't checked.
    //
    // - World: the setup's world id is in the catalogue; its manifest hash is the World's (an unpinned setup is a
    //   warning); the window ends within the recorded time (a frame window only when the frame count is known); each
    //   pack route the setup names is one of the world's.
    // - Sensors: the model exists, serves the sensor's kind and pose binding, and the world provides the content it
    //   needs; a lidar asking for intensity on a world without reflectivity is a warning, since the model delivers
    //   what it can and says so (02a §4.3). The parameters are validated against the model's schema (15.7).
    // - Driving model: it exists in the host's registry; its parameters against its schema.
    //
    // A model whose schema didn't parse gives a warning, and its parameters aren't checked. A file that didn't parse
    // isn't checked, as in validate_local.
    std::vector<diagnostic> validate_against_catalogues(
        const run_files& run, const world_catalogue& world, std::span<const host_catalogue> hosts);

    // Display helpers for the window editor (12 §6.1): the frames of the reference timeline taken as evenly spaced
    // over the recorded time. Times are from the recorded time's start, as a time window's are. Approximate: the
    // World resolves frames from the pack's own timeline.

    // The approximate time of a frame; 0 when there are fewer than two frames
    simulation_duration approximate_time_of_frame(
        const recorded_time_range& recorded, std::uint64_t frame_count, std::uint64_t frame) noexcept;

    // The frame nearest a time, clamped to the timeline; 0 when there are no frames
    std::uint64_t nearest_frame_for_time(
        const recorded_time_range& recorded, std::uint64_t frame_count, simulation_duration time) noexcept;
} // namespace avis::simulation

#endif
