#ifndef AVIS_SIMULATION_RUN_DOCUMENT_H
#define AVIS_SIMULATION_RUN_DOCUMENT_H

// The run the Workbench edits (docs/design/04-scenario-and-dataset.md §2.7, docs/design/12-workbench.md §6.1): the
// scenario, the world setup and each host setup as tabs, each with its path, dirty flag and revision, and a typed
// setter for every editable value. Each setter returns the previous value, so an undo command can restore it with the
// same setter.
//
// Editing is allowed only when the owner's predicate says so (clock.editing_allowed(), 03 §3): every setter fails with
// generic_error_kind::logic_error otherwise and changes nothing (04 §2.7's second line of defence). The visualization
// setters are presentation edits (12 §4.1) and work in every state; the sun override reaches the World at load, so it
// takes effect at the next start.
//
// A host setup used by several hosts is one tab: an edit through any of them changes all of them.

#include "avis/error.h"
#include "avis/simulation/load_result.h"
#include "avis/simulation/run_files.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace avis::simulation
{
    // A file of the document. host is the index in the scenario's hosts of the first host using the host setup.
    struct document_file
    {
        run_file_kind kind = run_file_kind::scenario;
        std::size_t host = 0;

        bool operator==(const document_file&) const = default;
    };

    // Whether a file was edited since it was loaded or saved, and how many edits it has had (never reset)
    struct file_state
    {
        bool dirty = false;
        std::uint64_t revision = 0;

        bool operator==(const file_state&) const = default;
    };

    struct document_tab
    {
        document_file file;
        std::filesystem::path path; // empty: never saved
        file_state state;
        std::vector<std::size_t> hosts; // a host setup's hosts, in scenario order; empty for the other files
    };

    // The world setup the scenario references, with its file and tab state (set_world)
    struct document_world
    {
        file_reference reference;
        std::optional<loaded_file<world_setup>> file;
        file_state state;
    };

    // A host with its files and tab state, as remove_host returns it and add_host takes it back
    struct document_host
    {
        host_entry entry;
        loaded_host files;
        file_state state;
    };

    // The vehicle of a host setup with its meshes as read (set_vehicle)
    struct document_vehicle
    {
        vehicle_files files;
        loaded_mesh contact_mesh;
        std::optional<loaded_mesh> display_model;
    };

    // A host's id changed: its binding changes (A-98, 12 §6.2), so the Workbench disconnects the host bound under
    // `previous` and connects it again under the new id
    struct host_rename
    {
        std::string previous;
        bool binding_changed = false; // false when the id is the same
    };

    class run_document
    {
    public:
        using editing_predicate = std::function<bool()>;

        // A new run: a scenario with the defaults, an empty world setup and no host, none of them saved
        static run_document new_run();

        // The run as loaded (load_run), every file clean. A file without a value (it didn't parse or couldn't be read)
        // has a tab, but its setters fail until it's loaded again.
        static run_document from_load(run_files run);

        // The predicate the setters check; the default allows every edit
        void set_editing_allowed(editing_predicate predicate);
        bool editing_allowed() const;

        const run_files& files() const noexcept
        {
            return run_;
        }

        // The tabs: the scenario, the world setup, then each distinct host setup in the order of its first host
        std::vector<document_tab> tabs() const;
        std::optional<file_state> state(document_file file) const;

        // How many edits the document has had, across its files; save_snapshot's token
        std::uint64_t revision() const noexcept
        {
            return revision_;
        }

        // A file is saved: its dirty flag is cleared (every host sharing a host setup's)
        void mark_saved(document_file file);

        // The run as save_run completed with it (15.6), saved from this document at revision at. Replaces the run and
        // marks every file saved. Fails with logic_error, changing nothing, when the document was edited since or the
        // saved run has another number of hosts.
        result<void> apply_save(run_files saved, std::uint64_t at);

        // The changed and unpinned files are accepted (04 §2.6): every such pin takes the hash of the file as read
        // (accept_changes, run_file_hash.h), and the files holding those pins are marked dirty, so the next save writes
        // them. Not an edit of the run's values: allowed in every state, and not undoable. Returns how many pins it
        // set.
        std::size_t accept_changes();

        // A file is to be saved at `path` (Save As, 04 §2.7): the scenario's references to the setups, or a host
        // setup's to its meshes, are rewritten relative to their new folders. The file and the files whose references
        // changed are dirty and are written by the next save even when their values are the same (their text as read
        // is dropped). Allowed in every state. Fails with logic_error, changing nothing, for a file that isn't there or
        // an empty path.
        result<void> set_path(document_file file, const std::filesystem::path& path);

        // --- Scenario ---

        result<std::string> set_scenario_name(std::string value);
        result<std::string> set_scenario_description(std::string value);
        result<simulation_duration> set_timestep(simulation_duration value);
        result<std::uint64_t> set_random_seed(std::uint64_t value);
        result<std::variant<recorded_duration, simulation_duration>>
            set_duration(std::variant<recorded_duration, simulation_duration> value);
        result<double> set_time_scale(double value);

        // The world setup the scenario references, with its file as the Workbench read it (or a new one). The world
        // tab's state goes with it.
        result<document_world> set_world(document_world value);

        // A new host at index (at most the host count). Its host setup is the files of a host whose setup has the
        // same path when there is one, else a new, never-read host setup with the defaults.
        result<void> add_host(std::size_t index, host_entry entry);
        // A host as remove_host returned it
        result<void> add_host(std::size_t index, document_host host);
        result<document_host> remove_host(std::size_t index);

        // Only the id changes: visualization's layers, camera target and plots keep naming the previous id
        result<host_rename> set_host_id(std::size_t host, std::string value);
        result<std::string> set_host_spawn(std::size_t host, std::string value);
        result<std::optional<std::string>> set_host_route(std::size_t host, std::optional<std::string> value);
        result<std::string> set_host_visibility_group(std::size_t host, std::string value);

        // --- World setup ---

        result<std::string> set_world_setup_name(std::string value);
        result<pinned_world> set_pinned_world(pinned_world value);
        result<std::variant<frame_window, time_window>> set_window(std::variant<frame_window, time_window> value);

        result<bool> set_recorded_actors(bool value);
        result<stationary_actors> set_stationary_actors(stationary_actors value);
        result<void> add_actor(std::size_t index, added_actor value);
        result<added_actor> remove_actor(std::size_t index);
        result<added_actor> set_actor(std::size_t index, added_actor value);

        result<void> add_route(std::size_t index, route_definition value);
        result<route_definition> remove_route(std::size_t index);
        result<route_definition> set_route(std::size_t index, route_definition value);

        result<void> add_spawn(std::size_t index, spawn_point value);
        result<spawn_point> remove_spawn(std::size_t index);
        result<std::string> set_spawn_name(std::size_t index, std::string value);
        result<std::variant<route_spawn, pose_spawn>>
            set_spawn_placement(std::size_t index, std::variant<route_spawn, pose_spawn> value);
        // A spawn picked on the world mesh (12 §6.1): it becomes a pose spawn. Returns the previous placement.
        result<std::variant<route_spawn, pose_spawn>> set_spawn_pose(std::size_t index, setup_pose value);

        result<std::variant<automatic, cell_xyz>> set_run_anchor(std::variant<automatic, cell_xyz> value);
        result<std::variant<automatic, double>> set_active_radius(std::variant<automatic, double> value);

        // --- Host setups (by the scenario's host index) ---

        result<std::string> set_host_setup_name(std::size_t host, std::string value);
        result<document_vehicle> set_vehicle(std::size_t host, document_vehicle value);

        result<void> add_sensor(std::size_t host, std::size_t index, sensor_entry value);
        result<sensor_entry> remove_sensor(std::size_t host, std::size_t index);
        result<sensor_entry> set_sensor(std::size_t host, std::size_t index, sensor_entry value);
        result<std::string> set_sensor_name(std::size_t host, std::size_t index, std::string value);
        result<sensor_kind> set_sensor_kind(std::size_t host, std::size_t index, sensor_kind value);
        result<std::string> set_sensor_model(std::size_t host, std::size_t index, std::string value);
        result<pose_binding> set_sensor_binding(std::size_t host, std::size_t index, pose_binding value);
        result<mount_pose> set_sensor_mount(std::size_t host, std::size_t index, mount_pose value);
        result<std::optional<double>> set_sensor_rate(std::size_t host, std::size_t index, std::optional<double> value);
        result<simulation_duration> set_sensor_phase(std::size_t host, std::size_t index, simulation_duration value);
        result<std::optional<camera_kind_settings>>
            set_sensor_camera(std::size_t host, std::size_t index, std::optional<camera_kind_settings> value);
        result<std::optional<lidar_kind_settings>>
            set_sensor_lidar(std::size_t host, std::size_t index, std::optional<lidar_kind_settings> value);
        result<std::string> set_sensor_parameters(std::size_t host, std::size_t index, std::string value);

        result<std::string> set_model_name(std::size_t host, std::string value);
        result<std::string> set_model_parameters(std::size_t host, std::string value);
        result<bool> set_ideal_objects_allowed(std::size_t host, bool value);
        result<bool> set_world_geometry_allowed(std::size_t host, bool value);
        result<std::uint32_t> set_actuation_delay(std::size_t host, std::uint32_t value);

        // --- Visualization (presentation edits: allowed in every state) ---

        result<lidar_color_mode> set_lidar_color_mode(lidar_color_mode value);
        result<double> set_lidar_point_size(double value);
        result<std::variant<world_sun, sun_override>> set_sun(std::variant<world_sun, sun_override> value);
        result<std::string> set_sky(std::string value);
        result<camera_mode> set_camera_mode(camera_mode value);
        result<follow_camera> set_follow_camera(follow_camera value);
        // A host's debug layers on at start; nullopt removes the host's entry
        result<std::optional<std::vector<std::string>>>
            set_layers(const std::string& host_id, std::optional<std::vector<std::string>> value);
        result<std::vector<plot_settings>> set_plots(std::vector<plot_settings> value);
        result<std::optional<std::vector<std::string>>> set_pause_on(std::optional<std::vector<std::string>> value);

    private:
        run_document() = default;

        result<void> check_editing(bool presentation) const;
        result<scenario*> scenario_value(bool presentation);
        result<world_setup*> world_value();
        // The host setup of host and the hosts sharing it (host first)
        result<std::vector<std::size_t>> host_files(std::size_t host);
        void touch(file_state& state) noexcept;

        template<typename V, typename Access>
        result<V> edit_scenario(V value, Access access, bool presentation = false);
        template<typename V, typename Access>
        result<V> edit_world(V value, Access access);
        template<typename V, typename Access>
        result<V> edit_host_setup(std::size_t host, V value, Access access);

        run_files run_;
        file_state scenario_state_;
        file_state world_state_;
        std::vector<file_state> host_states_; // one per run_.hosts, the same for hosts sharing a host setup
        std::uint64_t revision_ = 0;
        editing_predicate editing_allowed_;
    };
} // namespace avis::simulation

#endif
