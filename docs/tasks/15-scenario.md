# Task 15 — Run files: scenario, world setup, host setup, parameter schemas

| | |
|---|---|
| Milestone | **1** (the first end-to-end run) |
| Design | [04 — Run Files & Recordings](../design/04-scenario-and-dataset.md) §1–§2 (run files, validation, hashes, editing rules). Related: [05a §4](../design/05a-driver-host.md#4-parameter-schemas) for the parameter schema (shared by driving models and sensor models, [02a §4.2](../design/02a-world-host-protocol.md#42-sensor-models)), [02 §5.2–§5.8](../design/02-communication.md#52-world_describe) for the catalogues and the `load` messages, [03 §2, §3](../design/03-simulation-core.md) for the timestep and editing rules. Decisions D-07, D-09, D-209, D-232, D-240 ([99](../design/99-decisions-and-open-questions.md)). |
| Namespace | `avis::simulation` |
| New public headers | `include/avis/simulation/`: `literals.h`, `diagnostic.h`, `run_files.h` (the three file structs), `load_result.h`, `run_files_yaml.h` (with `detail/run_load_sender.h`), `run_files_validation.h`, `run_file_hash.h`, `run_files_save.h` (with `run_write_plan.h` and `detail/run_write_sender.h`), `parameter_schema.h`, `catalogue.h`, `run_document.h`, `run_files_protocol.h` |
| New sources | `lib/avis/simulation/`: `literals.cpp`, `diagnostic.cpp`, `run_files.cpp`, `run_files_yaml.cpp` (yaml-cpp, private), `run_files_format.cpp` (yaml-cpp, private), `run_load.cpp`, `run_save.cpp`, `run_files_validation.cpp`, `run_file_hash.cpp`, `parameter_schema.cpp`, `catalogue.cpp`, `run_document.cpp`, `run_files_protocol.cpp`, `yaml_location.h` and `yaml_block.h` (private) |
| Data | `data/runs/` with `kitti360_0000_lane_follower.avis.yaml`, `worlds/kitti360_0000.yaml`, `hosts/lane_follower.yaml` (04 §2.2–§2.4, with placeholders for the hashes until task 18's first world exists); `data/vehicles/compact_car_contact.glb`; fixtures under `tests/data/runs/` |
| Tests | `tests/simulation/`: `test_simulation_literals.cpp`, `test_run_files_yaml.cpp`, `test_run_files_validation.cpp`, `test_run_file_hash.cpp`, `test_parameter_schema.cpp`, `test_run_files_catalogue.cpp`, `test_run_document.cpp`, `test_run_files_protocol.cpp`, `test_example_run.cpp` |
| Prerequisites | [Task 0](00-external-dependencies.md) (yaml-cpp), [Task 1](01-foundations.md), [Task 5](05-io-layer.md) (`read_file`, `write_file` with atomic replace), [Task 8.1](08-graphics-shaders-and-pipelines.md) (xxHash), [Task 14.1](14-simulation-core.md) (timestep limits), [Task 14.5](14-simulation-core.md) (`pause_set` for `visualization.pause_on`). Only 15.9 needs [Task 13](13-network.md), for the protocol types. |

A run is three kinds of file (04 §1): a **scenario** (`avis_scenario: 2`) that references one **world setup** (`avis_world_setup: 1`) and one **host setup** (`avis_host_setup: 1`) per host, each pinned by its xxh3 content hash. This task delivers the library side that the Workbench, the World and the Driver Host share:
- typed structs for the three files
- a YAML loader per file that reports every problem with `file:line:column` and a key path
- canonical saving
- hashing, and the *changed file* check of 04 §2.6
- local, catalogue and parameter-schema validation
- a `run_document` the Workbench's undo commands edit across the three files
- the mapping onto the World's and hosts' `load` messages

The **parameter schema** (05a §4) lives here too: the Workbench validates against it as you type, and the Driver Host (driving models) and the World (sensor models) validate against it at `load` with the same rules.

**Not in this task.**
- The sequence-pack readers (`avis::dataset`, task 16) and the packer (task 18).
- The Workbench's run editor tabs, undo commands, parameter forms and problems list (task 12 Part B).
- World-side and host-side re-validation (tasks 19, 20), which call this task's functions.

```mermaid
flowchart LR
    s1[15.1 Literals,<br/>diagnostics] --> s2[15.2 Run-file structs]
    s2 --> s3[15.3 YAML loading]
    s3 --> s4[15.4 Hashes and<br/>changed files]
    s3 --> s5[15.5 Local validation]
    s3 --> s6[15.6 Canonical saving]
    s1 --> s7[15.7 Parameter schema]
    s5 --> s8[15.8 Catalogue validation]
    s7 --> s8
    s8 --> s9[15.9 Protocol mapping]
    s4 --> s10[15.10 Run document]
    s6 --> s10
    s9 --> s11[15.11 Example run, docs]
    s10 --> s11
```

**Order.** The parameter schema (15.7) is independent of the run-file structs and can be done in parallel with 15.2–15.6; the World and Driver Host tasks need it early. Only 15.9 needs task 13.

## Conventions for this task
- **No yaml-cpp in public headers.** yaml-cpp is a private dependency of `AVIS_LIB` (13 §2). Public functions take and return text and Avis types. Free-form parameter blocks (a model's, a sensor's) are kept as **YAML text**, as they travel in the protocol (02 §5.8, 02a §4.5); a world setup and a host setup travel as their whole text.
- **Diagnostics, not first errors** (04 §2.5). `diagnostic { severity (error, warning); std::string path; std::string message; std::optional<source_location> location; }`, where `source_location` is `{ file, line, column }` from yaml-cpp's `Mark`. Paths use dots and indices and start with the file's role: `world.spawns[1].on_route`, `host-a.sensors[0].mount`, `host.model.parameters.pid.kp`.
- **Results.** Loading returns `load_result<T> { std::optional<T> value; std::vector<diagnostic> diagnostics; path_locations locations; }`; `value` is set when there are no errors. File-level failures (IO, a YAML syntax error that stops parsing) are `avis::error`.
- **Paths are relative to the file that contains them** (04 §2.1). The structs keep them as written; resolving is a function of the file's own path.
- **Tags.** `[simulation][unit]` for everything, apart from file round trips through the IO layer, which are `[simulation]` on the runtime fixture.

## 15.1 Literals and diagnostics
04 §2.2–§2.4.

- [x] `simulation/literals.h`:
  - `parse_duration` / `format_duration` (`20ms`, `0.3s`, `120s`; whole nanoseconds; no space, no negative values)
  - `parse_distance` / `format_distance` (`20m`, `250m`, `0.5m`) for spawns and `active_radius`
  - `parse_angle` / `format_angle` (`90deg`, `0.61rad`; a bare number is radians, see Open points)
  - `parse_hash` / `format_hash`: 16 hex characters (04 §2.6)
  - `parse_cell_id` for `run_anchor` (`16/34311/22477`) through `avis::geo::cell_id` once task 16.1 exists; until then a local `z/x/y` parser with the same rules
  - errors are `error_domain::parse` with the offending text

  *As implemented:*
  - **Durations** take a non-negative decimal and `ns`, `us`, `ms` or `s`, computed in exact integer arithmetic, so `0.3s` is 300 ms and `1.5ns` is refused. Trailing zeros in the fraction don't count. `format_duration` uses the largest unit in which the value is whole (`1500ms` stays `1500ms`), and `0` is `0s`.
  - **Distances** are metres only (`m`), non-negative and finite. `format_distance` writes the shortest fixed-notation text that parses back to the same double, never an exponent.
  - **Angles** are an `angle { value, unit }` that keeps the unit as written, so a canonical save writes `90deg` back, not radians. `parse_angle` returns `parsed_angle { angle, bare }`, where `bare` says the number had no unit and is radians, for the loader's warning. Angles can be negative.
  - **Hashes** accept either case and format as lowercase.
  - **Cells:** `parse_cell_id` returns a `cell_xyz { level, x, y }` stand-in, with `format_cell_id`. The level is at most `maximum_cell_level` = 29, the deepest the 64-bit id layout of 04a §3.3 holds, and x and y are below 2^level. Requiring level 16 for `run_anchor` is local validation's job (15.5). Task 16.1 swaps this for `geo::cell_id`.
  - **Text rules:** none of the literals accept spaces, a leading `+`, exponents, or `inf` and `nan`. The error message is `'<text>' isn't <what>: <why>`, with code 0, as the configuration parsers use.
- [x] `simulation/diagnostic.h`: `diagnostic`, `diagnostic_severity`, `source_location`, `has_errors(span)`, `format_diagnostic` as `file:line:column: path: message`.

  *As implemented:* the functions are in a new `lib/avis/simulation/diagnostic.cpp`. `source_location` lines and columns count from 1; the loader converts yaml-cpp's `Mark`. `format_diagnostic` leaves out the position when there's no location, and the path when it's empty. The severity isn't in the text, as specified; `to_string(diagnostic_severity)` gives it for the problems list. There's also `count(span, severity)`.

**Tests** (`test_simulation_literals.cpp`): every unit parses and round-trips; `20 ms`, `20min`, `-5ms`, `1.5ns`, `3km`, an empty string, a 15-digit hash are rejected.

  *As implemented:* the file is `tests/simulation/test_simulation_literals.cpp`, with 8 test cases. Every rejection checks that the error is `error_domain::parse` and names the text. Durations also round-trip at `int64` nanoseconds' maximum. The diagnostics' formatting and counting are covered too.

## 15.2 Run-file structs
04 §2.2–§2.4.

- [x] `simulation/run_files.h`, plain aggregates for the three schema versions:
  - `scenario { name; description; simulation { timestep = 20ms; random_seed; duration (variant `recorded` | duration); time_scale = 1.0 }; file_reference world { path; hash }; std::vector<host_entry> hosts; visualization_settings visualization; unknown_keys }`
    - `host_entry { id; file_reference setup; spawn; std::optional<std::string> route; visibility_group = "shared" }`
    - `visualization_settings { lidar { color_mode (intensity, height, ring, label, uniform); point_size }; environment { sun (variant `world` | { azimuth, elevation, illuminance }); sky }; camera { mode; follow { target; offset; lag } }; layers (host id → layer names); plots (lists of `host/signal`); std::optional<std::vector<std::string>> pause_on }`
  - `world_setup { name; world { id; manifest_hash }; window (variant frames { start, end } | times { start, end }); actors { recorded = true; stationary (keep, remove); added[] }; routes[] (variant pack route by name | drawn { name; points (x, y); speed_hints }); spawns[] (variant on_route { route; at } | pose { position (x, y, optional z); yaw }); run_anchor (variant auto | cell id); active_radius (variant auto | distance); unknown_keys }`
  - `host_setup { name; vehicle { file_reference contact_mesh; std::optional<file_reference> display_model }; sensors[] (02a §4.5: name, kind, model, pose_binding, mount `[x, y, z, roll, pitch, yaw]`, rate_hz, phase_ns, kind parameters, parameters YAML); model { name; parameters YAML }; privileged { ideal_objects = true; world_geometry = true }; actuation_delay = 0; unknown_keys }`

  *As implemented:* the structs compare with a defaulted `==`, for the run document's undo (15.10).
  - **Variants:** the tag types are `recorded_duration`, `automatic` (for `run_anchor` and `active_radius`) and `world_sun`. The other alternatives are `sun_override { azimuth, elevation, illuminance }`, `frame_window` and `time_window`, `pack_route` and `drawn_route` (with `route_name`), and `route_spawn { route, at }` and `pose_spawn { pose }` in `spawn_point { name, placement }`.
  - **Literal types:** angles are 15.1's `angle`, so the unit as written survives a save. `run_anchor` holds 15.1's `cell_xyz`, and distances are `double` metres.
  - **Hashes** are `optional<uint64_t>` in `file_reference` and `pinned_world`, since the example files have placeholders until task 18's first world exists. Validation reports a missing one.
  - **Poses:** a world-setup pose is `setup_pose { x, y, optional z, yaw }`. A sensor mount is `mount_pose { position[3], rotation[3] }`, with the rotation as `angle`s (roll, pitch, yaw).
  - **Sensors:** no network types are allowed here, so the sensor entry has its own `sensor_kind` and `pose_binding` enums, and the kind parameters are `optional<camera_kind_settings>` and `optional<lidar_kind_settings>`. In those, the protocol's enumerations (format, encoding, channels) are kept as names, and a requested calibration as YAML text. The protocol mapping (15.9) converts them, and validation (15.5) refuses a kind's parameters on a sensor of another kind. The member for `pose_binding` is `binding`. `phase_ns` is `phase`, a `simulation_duration`.
  - **Visualization:** `layers` is a `std::map`, so saving is in key order. `pause_on` stays a list of strings, which validation parses with `pause_set::from_strings`. `follow.target` empty means the first host.
  - **Also in the header:** `run_file_kind` with `type_key` and `schema_version`, for 15.3's `detect_run_file_kind`.
- [x] Enums with `to_string` and `from_string`.

  *As implemented:* `from_string<T>(name)` returns `optional<T>`, and `to_string` of an out-of-range value is `"unknown"`. Names are the files' spelling and case-sensitive. They're in a new `lib/avis/simulation/run_files.cpp`.
- [x] `unknown_key { path; yaml; }` keeps unknown keys, so saving doesn't drop them (see Open points).
- [x] Defaults equal 04 §2.2–§2.4's examples where the schema implies one.

**Tests:** covered with 15.3.

  *As implemented:* `tests/simulation/test_run_files.cpp` also checks the defaults, the enumerations' names both ways, the type keys and versions, and `route_name`.

## 15.3 YAML loading
04 §1, §2.5.

- [x] `simulation/run_files_yaml.h`: `parse_scenario`, `parse_world_setup`, `parse_host_setup` (text + source name → `load_result<T>`), and `detect_run_file_kind(text)` from the type key on the first line (04 §1).

  *As implemented:*
  - **Roles:** each parser also takes a `role` that starts the diagnostics' paths. A scenario has none, so the paths read `hosts[0].setup`. A world setup's is `world`, and a host setup's is the host's id (or `host` when parsed on its own).
  - **Syntax errors:** a YAML syntax error is a diagnostic, as this step says, not the `avis::error` of the Conventions. Only `load_run` fails with an `avis::error`, when it can't read the scenario.
  - **Headers:** `load_result`, `path_locations` (with `locate(locations, path)`, which falls back to the nearest parent path) and the `run_files` types are in a new `simulation/load_result.h`, since the sender's header needs them complete. `load_result` also has `had_comments` and `ok()`.
  - **`detect_run_file_kind`** returns `optional<run_file_header { kind, version }>`. It skips empty lines, comments and `---`.
- [x] A named sender `load_run(scenario_path)` reads the scenario, resolves and reads the world setup and every host setup, and the meshes each host setup names (their bytes, for hashing and for the host's `load`, 02 §5.8), through the IO layer; parses on the parallel scheduler; completes with a `run_files` value (the three kinds of file, their paths, texts, mesh bytes and every diagnostic). A missing referenced file is a diagnostic at the reference's path, not a failure of the whole load.

  *As implemented:* `simulation/detail/run_load_sender.h` and `lib/avis/simulation/run_load.cpp` follow `load_shader_library`'s pattern, with a hand-written operation and no type erasure (D-66).
  - **Three rounds:** the load reads in three rounds: the scenario; then the world setup and every host setup; then the meshes. It hops to the parallel scheduler to parse between rounds.
  - **Paths:** each path is resolved against the directory of the file that names it, then lexically normalised.
  - **Unreadable files:** any read failure of a referenced file, not only a missing file, is an error diagnostic. It says `'<path>' can't be read: <IO message>` at the reference's path and location: `world.setup`, `hosts[i].setup`, or `<host>.vehicle.contact_mesh.file`.
  - **The result:** `run_files` holds `scenario_file`, `world_file` (absent when the scenario didn't parse) and `hosts` (one per scenario entry, with the setup and the meshes' bytes), each as path, `read`, text and `load_result`, plus every diagnostic. A host setup that doesn't parse has no meshes read.
  - **Stopping:** a stop request, or a read stopped by its IO context, completes with `set_stopped`.
- [x] Parsing:
  - the type key is required and must match the file's role and a known version; an `avis_scenario: 1` file is refused with 04 §2.5's message that iteration-1 scenarios aren't converted
  - every field with type checks; literals through 15.1; flow and block forms
  - `parameters` blocks are re-emitted as YAML text with `YAML::Emitter`
  - missing required sections are errors; a missing `visualization` gives the defaults

  *As implemented:*
  - **Required:** a scenario needs `simulation`, `world` (`setup`) and `hosts` (each `id`, `setup`, `spawn`). A world setup needs `world` (`id`) and `window`. A host setup needs `vehicle` (`contact_mesh.file`) and `model` (`name`), and each sensor `name`, `kind` and `model`. Everything else, hashes included, is optional with 15.2's defaults.
  - **Types:** values are type-checked as written. Integers are decimal, and unsigned ones refuse a sign. Numbers are finite. Booleans are what yaml-cpp accepts. A null string is empty.
  - **Lengths:** positions, offsets, route points and mount positions take a bare number of metres or a literal such as `-0.5m`.
  - **Angles:** a bare `yaw`, `azimuth` or `elevation` other than 0 is radians with a warning (task 15's open point). A bare mount angle isn't warned about, since 04 §2.4 says mounts are in radians.
  - **Sensors:** a sensor's kind parameters are a `kind_parameters` map, read by the sensor's `kind`; a `gnss_imu` sensor with any is an error. `phase_ns` is an integer number of nanoseconds, as on the wire.
  - **One of two:** a window is `frames` or `start`/`end`, not both. A spawn is `on_route` (with an optional `at`, default 0 m) or `pose`, exactly one. `speed_hints` need `points`.
  - **Parameter blocks** (`parameters`, a camera's `calibration`) must be maps, or null for none.
- [x] Unknown keys are **warnings**, kept in `unknown_keys`. A YAML syntax error is one error diagnostic with yaml-cpp's location; parsing of that file stops there.

  *As implemented:* a kept key's path is from the file's root, without the role prefix, and its value is emitted YAML text. Diagnostics and kept keys are sorted into file order. A wrong type key or version stops the file after one diagnostic. The type-key errors are: another kind's key (`this is a world setup (avis_world_setup), not a scenario`), a missing key, iteration 1, and an unknown version.
- [x] Whether the text contained comments is recorded (`had_comments`), for the save notice (D-07).

  *As implemented:* a `#` at the start of a line or after a space, outside quotes. Block scalars aren't tracked, so a `#` after a space in a folded description counts too; it only shows a notice.

**Tests** (`test_run_files_yaml.cpp`):
- [x] 04 §2.2–§2.4's three examples parse field by field, including the variant forms (`duration: recorded` and `120s`, `window.frames` and times, both spawn kinds, both route kinds, `sun: world` and an override).
- [x] A wrong type key, a scenario of version 1, a missing section, a wrong type each give an error with path, line and column.
- [x] An unknown key is a warning and is kept. Several problems in one file are all reported.
- [x] `[simulation]`: `load_run` reads a fixture run with relative paths, and reports a missing host setup at `hosts[0].setup`.

  *As implemented:* the fixtures are under `tests/data/runs/` (`scenarios/`, `worlds/`, `hosts/`, `vehicles/`), reached through a new `AVIS_TEST_RUNS_DIRECTORY` define. The examples in the tests have real hashes in place of 04's elided ones. There are 15 test cases. Besides the listed ones, they cover kind parameters, the bare-angle warning, `detect_run_file_kind`, `locate`, and a scenario that can't be read (an `error_domain::io` error).

## 15.4 Hashes and changed files
04 §2.6.

- [x] `simulation/run_file_hash.h`: `content_hash(bytes) → std::uint64_t` (xxh3-64 over the file's bytes) and its 16-character form.

  *As implemented:* `content_hash` takes bytes or text, and `content_hash_text` gives the 16 lowercase hex digits (15.1's `format_hash`). xxHash stays private to the library.
- [x] `check_pins(const run_files&) → std::vector<pin_status>`: for the world setup and every host setup the scenario references, and for every mesh a host setup names, whether the pinned hash matches the file read. A mismatch is `changed` with both hashes; an absent hash (a new file) is `unpinned`.

  *As implemented:* `pin_status { path, file, state, pinned, actual }`.
  - **States:** `pin_state` also has `matches`, and `unread` for a file that couldn't be read, which load_run has already reported.
  - **Paths and order:** the path is the pin's key path, as in diagnostics: `world.hash`, `hosts[i].hash`, `<host>.vehicle.contact_mesh.hash` and `display_model.hash`. The pins come in that order.
  - **What's compared:** a setup is hashed as its text was read. A file whose referencing file didn't parse has no pin to check.
  - **`has_changed_pins(pins)`** says whether the run waits for the user.
- [x] `accept_changes(run_files&)` updates the pins in memory so the next save writes them (04 §2.6: "the run proceeds only after the user accepts").

  *As implemented:* `accept_changes` sets every `changed` and `unpinned` pin to the hash of the file as read, and returns how many it set; `unread` files stay as they are. A host setup whose mesh pins change is rewritten by the next save, which changes its own hash again. So the save (15.6, 15.10) must pin the scenario to the host setup as written, after writing the setups.

**Tests** (`test_run_file_hash.cpp`): the hash of a fixed byte string matches xxHash's reference; changing one byte of a host setup marks it `changed`; accepting and saving pins the new hash; an unchanged run has no `changed` entry.

  *As implemented:* 6 test cases on runs built from texts. The empty input's hash is XXH3-64's published value, and other bytes match `XXH3_64bits`. Accepting is checked in memory: the pins hold the new hashes and `check_pins` finds no change. Saving them waits for canonical saving (15.6). Also covered: a changed mesh, an unpinned world setup, an unread mesh, and a scenario that didn't parse.

## 15.5 Local validation
04 §2.5, 03 §2.

- [x] `simulation/run_files_validation.h`: `validate_local(const run_files&) → std::vector<diagnostic>`. It runs always, without a World or a host, and checks:
  - `timestep` within 1–100 ms (14.1); `time_scale` one of the offered scales (14.3); a finite `duration` > 0
  - host ids are unique, valid key-expression ids (`[A-Za-z0-9_-]`, 13.9), and at most one host in iteration 2 is a warning, not an error (01 §3: the protocol allows more)
  - the referenced files exist; the scenario's spawn, route and visibility-group names exist in the world setup (`shared` always does)
  - the window is ordered; `active_radius` > 0; `added` actors have positive extents
  - sensor names are unique per host; mounts are six numbers; `rate_hz > 0`
  - the contact mesh and display model together fit 32 MiB (02 §4)
  - `actuation_delay ≥ 0`; `visualization` values in range; `pause_on` kinds are known (14.5); `layers` and `plots` name hosts of the scenario

  *As implemented:* `validate_local` checks the structs, so it also covers a run edited in memory (15.10). It returns only its own diagnostics; the loader's stay in `run_files::diagnostics`.
  - **Simulation:** `validate_delta_time` (14.1). `time_scale` must be one of `finite_time_scales` (14.3), compared as doubles. A fixed `duration` must be > 0.
  - **Host ids:** `is_valid_run_id` is 13.9's rule without depending on the network component, and a test checks it agrees with `network::keys::is_valid_id`. A repeated id is an error at the later entry. More than `supported_host_count` (1) hosts is a warning at `hosts[1]`.
  - **Visibility groups:** a world setup declares no groups (04 §2.3), so a group is the hosts that name it. Any valid id is accepted, and `shared` always is.
  - **Referenced files:** a file that wasn't read is an error at its reference (`world.setup`, `hosts[i].setup`, `<host>.vehicle.contact_mesh.file`), unless `run.diagnostics` already has an error at that path, as `load_run`'s are.
  - **World setup:** spawn and route names must be unique, since they resolve by name. A spawn's `on_route` must name a route of the setup, with `at` ≥ 0. A time window's start must be ≥ 0.
  - **Host setup:** mounts must be six finite numbers. The parser already requires six; validation catches edits. Sensor names must be non-empty, `phase_ns` ≥ 0, and kind parameters must match the sensor's kind. The mesh limit is `vehicle_mesh_limit` (32 MiB, 02 §4) over the bytes as read, at `<host>.vehicle`. `actuation_delay` is unsigned, so it needs no check.
  - **Visualization:** `point_size` > 0. A sun override needs an elevation within ±90°, a finite azimuth and an illuminance ≥ 0. A follow target, a `layers` key and the host part of a plot signal (`<host>/<signal>`) must name a host of the scenario. `pause_on` is checked entry by entry with `pause_set::from_strings`, so each error has its index.
  - **Skipped files:** a file that didn't parse isn't checked, and the cross-checks that need it are skipped. A scenario that didn't parse gives nothing.
- [x] Each problem carries the path and the location from loading.

  *As implemented:* each diagnostic is located with `locate` in the locations of the file it concerns, so it falls back to the nearest recorded parent. A block map is located at its first key, since the loader records value nodes.

**Tests** (`test_run_files_validation.cpp`): one test per rule, with the expected path; a valid run gives no diagnostics; locations point at the right lines in a fixture.

*As implemented:* 10 test cases. The unit cases parse a valid run from texts, then break one value in the structs and expect exactly that path, plus its line where it matters. The `[simulation]` case loads the fixture `tests/data/runs/scenarios/local_problems.avis.yaml` with `load_run` and checks the file and lines of its three problems.

## 15.6 Canonical saving
04 §2.7, D-07.

- [x] `format_scenario`, `format_world_setup`, `format_host_setup` write YAML in **canonical key order** (04 §2.2–§2.4's examples), with unknown keys appended at the end of their section, canonical literals, and parameter blocks in block style.

  *As implemented:* in `run_files_yaml.h` and `run_files_format.cpp`, streamed through yaml-cpp's emitter.
  - **What's written:** required keys and the `simulation` settings always. Other keys only when they differ from what leaving them out means: an absent optional, an empty text or list, or a default (`visibility_group: shared`, `pose_binding: vehicle`, `phase_ns: 0`, `run_anchor: auto`, the `visualization`, `actors` and `privileged` defaults).
  - **Style:** maps and lists of maps are in block style, lists of scalars in flow style. Strings are double-quoted only when they wouldn't read back as themselves: empty, null-like or boolean-like, with control characters, or with surrounding spaces.
  - **Numbers:** in their shortest exact form. Bare mount angles use `format_angle`'s fixed notation without `rad`, since angle literals take no exponent.
  - **Unknown keys:** each map knows its key path. When it ends, it writes the unknown keys under it that no inner map took, so they stay where they were. A section left at its defaults is still written when an unknown key lies under it.
  - **Parameter blocks:** the loader now keeps parameter blocks (and a camera's `calibration`) as block-style text (`yaml_block.h`), so the kept text is the text saving writes.
  - **Comment check:** `had_comments`' check now opens a quoted scalar only where a token starts and skips `\"`. The random round trip found `quote"s` taken for a quote.
- [x] A named sender `save_run(run_document&)` writes every changed file with the IO layer's atomic replace, the world setup and host setups first and the scenario last, with their new hashes pinned (04 §2.6).

  *As implemented:* the run document is 15.10's, so saving works on `run_files` and has value semantics. `save_run(const run_files&)` completes with the run as saved, and 15.10's document replaces its run with it.
  - **Plans:** saving is split into a pure `plan_save(run) → run_write_plan` and `write_run(context, plan)`. A plan lists the writes in order and holds `result`, the run once they're done: new text, parse, pins and diagnostics.
  - **Changed files:** a file counts as changed when it wasn't read, or when its value isn't what its text as read parses to. Unedited files keep their comments, and pins changed by `accept_changes` (15.4) count as edits.
  - **Pins:** each written setup is pinned by the hash of the text written, so the scenario changes whenever a pin does. This closes 15.4's caveat.
  - **Shared host setups:** one used by several hosts is written once. Two different values for it are refused.
  - **Writing:** `run_write_sender` (`detail/run_write_sender.h`) follows `load_run`'s pattern and writes one file after another with `write_policy::atomic_replace`. If a write fails, the earlier files stay written, the failing one is left untouched and no temporary file remains. After a stop request, no further write starts.
- [x] `autosave_path(path)` returns `<file>.autosave`; the 2-minute timer is the Workbench's.

  *As implemented:* in `run_files_save.h`, appended to the whole file name (`drive.avis.yaml.autosave`).
- [x] `export_run(run_files, directory)` writes the scenario and every file it references (meshes included) into one folder with paths rewritten (04 §2.7).

  *As implemented:* `plan_export(run, directory)` and `export_run`, on the same sender, which creates the directory first.
  - **Names:** files keep their own names, made unique with `-2`, `-3`, … before the extension, compared without case. A file referenced twice is written once.
  - **Copied or rewritten:** a file whose value is unchanged once its references are rewritten is copied byte for byte and keeps its pin. One that changes is written in canonical form and pinned by its new hash.
  - **Order:** the meshes are copied first, then the world setup, the host setups and the scenario.
  - **Refused:** a run with a file that wasn't read or didn't parse.

**Tests** (in `test_run_files_yaml.cpp`): `parse(format(x)) == x` for the examples and 100 random valid files of each kind; `format(parse(format(x))) == format(x)` byte for byte; unknown keys survive; a file with comments saves without them; `[simulation]`: an atomic save that fails leaves no partial file, and `export_run` produces a folder that loads with no diagnostics and the same hashes.

*As implemented:* 10 new test cases.
- **Round trip:** the generator makes random valid files with tricky strings, both angle units, large and tiny numbers, optional parts and unknown keys. Before committing, 3,000 files of each kind passed with two seeds. The test keeps 100. 04's host setup example is also checked against its exact canonical text.
- **Plans:** unit cases cover the order and pins of `plan_save`, a saved run saving to nothing more, accepted pins, a host setup shared by two hosts, and export naming.
- **IO:** the `[simulation]` cases save and export a temporary copy of `tests/data/runs`. A save with an injected atomic-replace failure leaves the files as they were, with no `.tmp`. A successful save reloads with no diagnostics and every pin matching. The export reloads with no diagnostics and the same world and mesh hashes.

## 15.7 Parameter schema
05a §4, 02a §4.2.

- [x] `simulation/parameter_schema.h`:
  - `parameter_schema` and `parameter_field { name; type (number, integer, boolean, text, enum, vector3, map, list); default; minimum; maximum; values; items; unit; description; fields (map); }`
  - `parse_parameter_schema(yaml_text) → result<parameter_schema>`: `avis_parameters: 1`, known types, a `default` for every non-map field of the right type and in range, `values` for enums, `items` for lists. A malformed schema is an `error_domain::parse` error with the field path.

  *As implemented:* `parameter_type` is `number`, `integer`, `boolean`, `text`, `enumeration` (`enum` in a schema), `vector3`, `map` and `list`.
  - **Values:** a default is a typed `parameter_value`, a variant of double, int64, bool, string (text and enum), `std::array<double, 3>` and `std::vector<parameter_scalar>`. Each field also keeps `default_yaml`, the default as the schema writes it.
  - **Fields:** a vector in the schema's order, not a map, so forms keep that order. `field(name)` and `parameter_schema::find("pid.kp")` look fields up.
  - **Ranges:** `minimum`/`maximum` bound each component of a vector3, and a list's length. A list's `items` is a scalar type: number, integer, boolean or text.
  - **Strictness:** unknown attributes and root keys are errors, and so are attributes on the wrong type (`values` on a number, a `default` on a map). The first problem fails the parse; its message starts with the path (`pid.kp.default: …`).
- [x] `validate_parameters(schema, parameters_yaml, base_path) → parameter_validation { diagnostics; effective_yaml; }`: wrong type, out of range or unknown enum value is an error with the full path; an unknown key is a warning and passes through untouched; defaults fill missing fields (05a §4).

  *As implemented:* every problem is reported. Diagnostics have no location, since the block is text; 15.8 can locate them through the run file's key paths.
  - **Effective YAML:** the schema's fields in its order, then unknown keys. Maps are in block style and lists in flow style. Given values keep their text, and defaults use `default_yaml`.
  - **Empty input:** an empty or null block is an empty map. A missing map is filled with its defaults, and so is a null one.
- [x] `validate_value(field, yaml_scalar)` for checks as you type; the field metadata is exposed for generated forms.

  *As implemented:* `validate_value(field, yaml) → result<parameter_value>`. It takes a scalar, or a flow list for a vector3 or a list, and returns the typed value or an `error_domain::parse` error with the reason. A map field always fails. `to_yaml(parameter_value)` writes a value back, for forms.

**Tests** (`test_parameter_schema.cpp`): 05a §4's example schema parses; each malformed variant fails with its path; validation of an empty block gives the defaults; type, range, enum and `vector3` errors carry the right path; unknown keys warn and pass through; nested maps and list lengths; the effective YAML validates again with no diagnostics.

*As implemented:* 8 test cases. They cover 05a's example and a schema with every type, 32 malformed variants each checked by path, plus a YAML syntax error, the exact effective YAML for an empty block and for partly given nested maps, and `validate_value` for every type.

## 15.8 Catalogue validation
04 §2.5, 02 §5.2, §5.3, 02a §4.2.

- [x] `simulation/catalogue.h`, protocol-independent views of what the bound processes offer (the protocol maps onto them in 15.9):
  - `world_catalogue { worlds[] { id; name; manifest_hash; capabilities; routes[]; spawns[]; recorded_time; main_drive }; sensor_models[] { name; version; kind; pose_bindings; world_content; schema; schema_error; default_rate_hz; privileged } }`
  - `host_catalogue { host_id; models[] { name; version; description; schema; schema_error } }`

  *As implemented:* the entries are `catalogue_world`, `catalogue_sensor_model` and `catalogue_model`, with `find_world`, `find_sensor_model` and `find_model`.
  - **Enumerations:** `world_capability` (02 §5.2) and `world_content` (02a §4.2) are this component's own. `catalogue_world::provides(content)` maps one onto the other: every world has a `mesh`, and `actors` means recorded or stationary actors.
  - **Hashes and times:** `manifest_hash` is a number, compared with the setup's pin; it's absent when the World reports none this build can read. `recorded_time` is a `recorded_time_range` of durations on the recording's clock.
  - **Frame count:** `catalogue_world::frame_count` is optional, because 02 §5.2's `world_entry` doesn't carry one. 15.9 leaves it absent until the protocol adds it, and a frame window isn't checked against the recorded time without it.
  - **Schemas:** `schema` is a parsed `parameter_schema`. When `schema_error` isn't empty the schema didn't parse and `schema` is empty. A model without a schema has an empty one, so any parameter given to it is an unknown-key warning.
- [x] `validate_against_catalogues(const run_files&, const world_catalogue&, std::span<const host_catalogue>)` checks:
  - the world id and manifest hash exist; the window lies within the recorded time; the pack routes and spawns the setup names exist
  - each sensor's model exists, serves its kind and pose binding, and the world has the content it needs (`textures` for cameras, `reflectivity` for lidar intensity; 02a §4.2); the sensor's parameters against the model's schema
  - each host's model exists in its host's registry; its parameters against the schema

  *As implemented:* `validate_against_catalogues` returns only its own diagnostics, with `validate_local`'s paths and locations. A file that didn't parse isn't checked.
  - **Hosts:** `hosts[i]` is the catalogue of the host bound to the scenario's `hosts[i]`, matched by position since a host's own id can differ from the scenario's (02 §5.4). Hosts past the end of the span aren't bound, and their driving models aren't checked.
  - **World:** an unknown id is an error at `world.world.id`, listing the World's worlds; the other world checks are then skipped. A different manifest hash is an error and an unpinned one a warning, both at `world.world.manifest_hash`. A time window must end within the recorded time's length (`world.window.end`), and a frame window before `frame_count` (`world.window.frames.end`). Only pack routes are checked against the world's routes. The setup names no pack spawns, since its spawns are route positions or poses.
  - **Sensors:** an unknown model is an error at `<host>.sensors[i].model`, listing the World's models of that kind. So are a model of another kind and content the world doesn't provide; a binding the model doesn't serve is one at `.pose_binding`. Content isn't checked when the world is unknown. A lidar asking for `intensity` on a world without `reflectivity` is a warning at `.kind_parameters.channels`, since the model delivers what it can and says so (02a §4.3).
  - **Parameters:** checked with `validate_parameters` at `<host>.sensors[i].parameters` and `<host>.model.parameters`. Each diagnostic is located at its own path or nearest parent, which is the parameter block, since the loader keeps it as text. A model whose schema didn't parse gives a warning at the block, and its parameters aren't checked.
- [x] Frame-time helpers for the editor (12 §6.1): `approximate_time_of_frame` and `nearest_frame_for_time` from the recorded time and the frame count, display only.

  *As implemented:* in `catalogue.h`, taking the frames as evenly spaced over the recorded time. Times are from its start, as a time window's are. `nearest_frame_for_time` rounds and clamps to the timeline; with fewer than two frames both give 0.

**Tests** (`test_run_files_catalogue.cpp`): each check produces its diagnostic with the path (an unknown world, a different manifest hash, a window past the recorded time, an unknown route, a camera on a world without `textures`, an unknown sensor model, an unknown driving model, a parameter out of range); the helpers invert each other within one frame.

*As implemented:* 6 test cases. A valid run gives no diagnostics, locally or against the catalogues. Each check is covered by breaking one value and expecting exactly its path and message, with file and line where it matters. Further cases cover a frame window without a frame count, lidar intensity without reflectivity, sensor parameters with errors and an unknown-key warning, unparsed schemas, a model without a schema, unbound hosts and unparsed files. The helpers round-trip every 37th frame of an 11,518-frame timeline, and times every 7.919 s to within half a frame.

## 15.9 Protocol mapping
02 §5.2–§5.8. Needs task 13.

*Note from 15.8:* `to_world_catalogue` parses `world_entry.manifest_hash` as 16 hex digits and leaves it absent when it doesn't parse. It leaves `frame_count` absent, since `world_entry` has none. An empty `parameters_schema` becomes an empty schema, not a `schema_error`.

- [x] `simulation/run_files_protocol.h`:
  - `to_world_load_request(const run_files&, host_debug_modes) → protocol::world::world_load_request`: scenario name, the world setup's **text**, timestep, seed, duration (absent for `recorded`), the sun override when `visualization.environment.sun` isn't `world` (04 §2.2), `hosts[]` in scenario order with their index, spawn, route, visibility group and debug mode
  - `to_host_load_request(const run_files&, host_index, const world_load_reply&) → protocol::host::host_load_request`: the host setup's text, the mesh bytes, world id, host index, `host_seed` (14.7), timestep, step count, run frame, vehicle entity, initial state, route, enabled layers from `visualization.layers`
  - `to_world_catalogue(world_describe_reply)`, `to_host_catalogue(host_describe_reply)`, parsing each schema with 15.7; a schema that fails becomes `schema_error`
  - `from_protocol(protocol diagnostic)` and back, so World and host diagnostics join the problems list with their paths

  *As implemented:* the requests return `result<…>`. They fail with `invalid_configuration` when a file they need didn't parse, a mesh wasn't read, there are more than 256 hosts, or the World's reply has no entry for the host. Validation stays the caller's.
  - **World load:** `to_world_load_request(run, debug_modes)`. `debug_modes[i]` is the describe's debug mode of the host bound to `hosts[i]`, and 0 past the end. The sun override is sent in radians and lux, as floats.
  - **Host load:** `to_host_load_request(run, host_index, reply, world_id)`. It takes the bound World's own id, because 02 §5.8's `world_id` is the World process to work with, not the setup's world. Its entry in the reply is found by the scenario's host id. The meshes are copied as read.
  - **Catalogues:** schemas parse with 15.7. A schema of only whitespace is an empty schema, one that fails gives `schema_error`, and a manifest hash that isn't 16 hex digits (`parse_hash`) is left absent.
  - **Diagnostics:** the protocol's `info` becomes a warning, since the problems list has none. Errors and warnings round-trip. `from_world_diagnostics(…, run)` locates each one in the file its path's first part names: `world`, a host id, or else the scenario. `from_host_diagnostics(…, run, i)` first replaces a host's own `host` prefix with the scenario's id for it.
- [x] Only this header includes `avis/network/protocol/`.

  *As implemented:* checked at configure time by `tests/CMakeLists.txt`, over every simulation header and source except `run_files_protocol.*`. Adding the include to `catalogue.h` fails the configure.

**Tests** (`test_run_files_protocol.cpp`): the example run maps field by field and nothing from `visualization` reaches a request except the sun override and the layers; `to_world_catalogue` of a fake World's reply (task 13.13) validates the example with no diagnostics; a broken schema becomes `schema_error`; diagnostics round-trip.

*As implemented:* 5 test cases on 04's example run.
- **Requests:** each request is checked field by field. Requests from runs that differ only in `visualization` encode to the same bytes, apart from the sun override and the host's layers. Refusals are covered.
- **Catalogues:** built from replies that went through the encoder, including bad hashes and broken schemas.
- **Diagnostics:** round trips, and locations in the right file and line.
- **Loopback:** the `[simulation]` case describes a fake World and a fake host over loopback sessions (13.13). It validates the example against their catalogues with no diagnostics, locally and against the catalogues, then loads the fake World and the fake host with the mapped requests.

## 15.10 Run document
04 §2.7, 03 §3.

*Note from 15.6:* `save_run` takes `run_files` and completes with the run as saved. The document's save replaces its run with that result and calls `mark_saved` for each file written.

- [x] `simulation/run_document.h`: the in-memory run the Workbench edits, as **tabs**: the scenario, the world setup and each host setup, each with its path, dirty flag and revision; `new_run()`, `from_load(run_files)`, `mark_saved(file)`.

  *As implemented:* `run_document` holds a `run_files`, so `plan_save` and `save_run` take `files()` as they are.
  - **Tabs:** `tabs()` lists the scenario, the world setup, then one tab per distinct host setup, in the order of its first host. A tab is a `document_file { kind, host }` with its path, `file_state { dirty, revision }` and, for a host setup, the hosts using it. A host setup shared by several hosts is one tab, and an edit through any of them changes all of them.
  - **Revisions:** each file's revision counts its edits and is never reset. The document's `revision()` counts every edit.
  - **New and loaded:** `new_run()` has a default scenario and an empty world setup, both dirty since they were never saved. `from_load` starts with every file clean. A file without a value (it didn't parse) keeps its tab, but its setters fail.
  - **Saving:** `apply_save(saved, at)` replaces the run with what `save_run` completed with and marks every file saved. It's refused when the document was edited since revision `at` (taken when the save started), so edits made during a save aren't lost.
- [x] Typed setters for every editable value of the three files, each returning the previous value so an undo command can restore it: simulation settings, the world reference, host entries (add, remove, spawn, route, group), window, actors, routes, spawns (including `set_spawn_pose` for picking on the mesh, 12 §6.1), run anchor, active radius, vehicle files, sensors (add, remove, each field), model and parameters, privileged switches, actuation delay, and the `visualization` setters.

  *As implemented:* every setter returns `result<previous value>`, and calling it again with that value is the undo. Setting a value always counts as an edit, even an equal one.
  - **Lists:** actors, routes, spawns, sensors and hosts have `add_*(index, value)`, `remove_*(index)` (returning the entry) and `set_*(index, value)`. An index out of range is a `logic_error`.
  - **Whole-file swaps:** `set_world(document_world)` swaps the world reference together with its file and tab state. `set_vehicle(host, document_vehicle)` swaps the vehicle files with their meshes as read, which the Workbench reads.
  - **Hosts:** `remove_host` returns a `document_host` (the entry, its files, its tab state) that `add_host(index, document_host)` puts back exactly. `add_host(index, host_entry)` shares the files of a host whose setup has the same path, or else starts a new, unread host setup with the defaults (dirty).
  - **Spawns:** `set_spawn_pose(index, pose)` turns the spawn into a pose spawn and returns its previous placement.
  - **Visualization:** `set_layers(host_id, nullopt)` removes the host's entry.
- [x] `editing_allowed` is a predicate the owner sets (`clock.editing_allowed()`, 14.2). Every setter returns a `logic_error` when it's false (04 §2.7's second line of defence), except the `visualization` setters, which are presentation edits (12 §4.1; see Open points).

  *As implemented:* `set_editing_allowed(std::function<bool()>)`; with none set, every edit is allowed. A refused setter changes no value and no revision. Setters also fail with `logic_error` on a file without a value.
- [x] Renaming a host in the scenario reports that its binding changes (12 §6.2, A-98), so the Workbench can reconnect it.

  *As implemented:* `set_host_id(host, id)` returns `host_rename { previous, binding_changed }`; `binding_changed` is false when the id didn't change. Only the id changes: `visualization`'s layers, follow target and plots keep the previous id, so a Workbench command that renames those too composes it from the setters.

**Tests** (`test_run_document.cpp`): each setter changes its field, returns the old value, bumps the revision and dirties only its own file; with editing disallowed setters fail and change nothing, except `visualization`; renaming a host reports the slot change.

*As implemented:* 15 test cases on 04's example run, with three hosts, two of which share a host setup. One checker runs every setter: field changed, old value returned, revision bumped, only its own tab dirtied, the old value restored, and with editing disallowed a `logic_error` and nothing changed (the `visualization` setters succeed). Further cases cover list entries, adding and removing hosts, shared host setups, vehicles, swapping the world setup, picked spawns, renames, `apply_save`, and files that didn't parse.

## 15.11 Example run and docs
- [x] `data/runs/` holds 04 §2.2–§2.4's example run in canonical form (the hashes are filled in by task 18.6 once the first world exists, and by task 20.8 for the vehicle meshes); a test loads it and validates it locally.

  *As implemented:* the three files of 04's example, with paths for one folder (`worlds/kitti360_0000.yaml`, `hosts/lane_follower.yaml`, and the mesh at `../../vehicles/`) and no display model. They're in canonical form, so the defaults 04 spells out (`visibility_group: shared`, the `visualization` defaults, `run_anchor: auto`) are left out.
  - **Hashes:** the setups and the contact mesh are pinned to the files as checked in, since they exist now. Only the world's `manifest_hash` is left out, for task 18.6. Leaving it out, rather than writing a made-up value, means a catalogue check warns that it's unpinned instead of reporting a different pack.
  - **Regenerating:** the hidden test `avis_tests "[.generate_example_run]"` writes the mesh, then rewrites each file in canonical form with its pins updated: the setups first, then the scenario. Run it after editing a file or the mesh, as 18.6 will after filling in the manifest hash.
  - **Line endings:** a new `.gitattributes` keeps `data/runs/**/*.yaml` at LF on every checkout and marks `*.glb` binary. With `core.autocrlf`, a CRLF checkout would change the files' hashes and break their pins.
  - **Test:** `tests/simulation/test_example_run.cpp` (`[simulation]`) loads the run with `load_run`. It checks that there are no diagnostics, from loading or locally, that every pin matches, and that each file equals its canonical text.
- [x] A tiny vehicle for tests and the example: `data/vehicles/compact_car_contact.glb` (a closed box-like mesh under 2,000 triangles, made with `mesh_builder` by a small tool or test, in the vehicle frame) and no display model yet.

  *As implemented:* a car's side profile in the vehicle frame (rear-axle origin, x forward, z up), extruded across its width: 4.2 m long from −0.70 m to 3.50 m, 1.76 m wide, from 0.15 m to 1.48 m high. It has 18 vertices and 32 triangles.
  - **Writing:** the test builds it with `mesh_builder` and writes it as a glTF binary with positions and u16 indices only, converted to glTF axes. The library has no glTF writer.
  - **Tests:** a unit test checks it's closed and wound outward: every directed edge once with its reverse, and a positive volume equal to the profile's area times the width. A `[simulation]` test checks the checked-in file is byte for byte the one built, and that the glTF import reads it back in Avis axes with the same bounds and triangle count.
- [x] Update [04](../design/04-scenario-and-dataset.md) wherever the implementation differs: the result type, unknown keys kept on save, the bare-number angle rule, the catalogue views, the parameter schema's place, `visualization` setters in every state.

  *As implemented:*
  - **Code placement:** lists the run-file headers, with new rows for the catalogue views, the protocol mapping (the only header that includes the network layer) and the run document. The parameter-schema row says the World and the Driver Host share it, and the Workbench's row is now the editing UI over the run document.
  - **§2.1** points to the example run, and **§2.3** gives the angle and length rule.
  - **§2.5** describes `load_result`, unknown keys kept on save, the catalogue views and the shared parameter schema.
  - **§2.7** has the run document's editing gate and the `visualization` exception.
- [x] Add rows to the [README](README.md), and an **As implemented** section here.

  *As implemented:* the README's five open points for 15 are marked resolved, and four rows record what 15 found and settled.

## As implemented
Each step's differences from the plan are recorded in its own section, and 04 was updated to match in 15.11, so those notes are the history and 04 the reference. Across the steps:
- **Done:** 15.1–15.11.
- **The components** (`AVIS_LIB`, `avis::simulation`):
  - literals and diagnostics
  - the structs of the three files
  - `load_run`, with a `load_result` per file
  - hashes, pins and `accept_changes`
  - local validation
  - canonical saving, `save_run` and `export_run`, as plans written by one sender
  - parameter schemas
  - the catalogue views and their validation
  - the protocol mapping
  - `run_document`
- **The data:** the example run in `data/runs/` and the compact car's contact mesh in `data/vehicles/`, pinned to each other.
- **Found on the way:**
  - A host setup whose mesh pins change is rewritten, so the scenario is pinned to the host setup as written, and a save writes the setups first (15.4, 15.6).
  - Saving leaves out what's at its default, so 04's examples are shorter in canonical form (15.6, 15.11).
  - A host's catalogue is matched to the scenario's host by position, since a host's own id can differ (15.8).
  - 02 §5.2's `world_entry` has no frame count, so a frame window isn't checked against the recorded time yet (15.8).
  - The host `load`'s `world_id` is the bound World's own id, not the setup's world (15.9).
  - The run document refuses a save result when it was edited during the save (15.10).
  - With `core.autocrlf`, run files need fixed line endings to keep their pins (15.11).
- **Tests:** the `[simulation]` tests (168 test cases) passed 20 random-order runs in Debug in 15.11. The ASan and Release runs of 15.11 are left to you; 15.10's ASan runs passed.
- **Open for later tasks:**
  - the first world's manifest hash (18.6)
  - a display model for the example vehicle
  - the Workbench's editor, undo commands and problems list (12 Part B)
  - World- and host-side re-validation (19, 20)
  - a frame count in `world_entry`

## Acceptance criteria
- Scenarios (v2), world setups (v1) and host setups (v1) load into typed structs; every problem is reported with `file:line:column` and a key path; unknown keys are warnings; iteration-1 scenarios are refused with a message.
- Hashes pin every referenced file and mesh, and changed files are detected and accepted explicitly.
- Saving is canonical and idempotent, keeps unknown keys, writes atomically, and *Export run* produces a self-contained folder.
- Local, catalogue and parameter-schema validation produce the diagnostics of 04 §2.5 and 05a §4.
- The protocol mapping produces the World's and each host's `load` request from a run.
- No public run-file header includes yaml-cpp or (except `run_files_protocol.h`) the network layer.
- All tests pass in Debug, Release and ASan.

## Open points
- **Result type.** `avis::result<T>` carries one error, and 04 §2.5 wants all diagnostics. Proposed: `load_result<T>` with an optional value, the diagnostics and the path locations. *Settled in 15.3:* as proposed, with `had_comments`; recorded in 04 §2.5 (15.11).
- **Unknown keys on save.** Proposed: keep them, so a file from a newer version isn't stripped by an older Workbench. *Settled in 15.6:* kept where they were; recorded in 04 §2.5 and §2.7 (15.11).
- **Bare-number angles.** Proposed: radians with a warning suggesting a suffix. Alternative: require a suffix. *Settled in 15.3:* radians with a warning, except mount angles, which 04 §2.4 gives in radians; recorded in 04 §2.3 (15.11).
- **`visualization` edits outside `stopped`.** 04 §2.7 restricts editing to `stopped`; 12 §4.1 lists `visualization` edits as presentation commands. Proposed: allow the `visualization` setters in every state, since they change nothing in the World or a host — except the sun override, which reaches the World at `load` and so only takes effect at the next start. *Settled in 15.10:* as proposed; recorded in 04 §2.7 (15.11).
- **More than one host.** Iteration 2 runs one host (01 §3). Proposed: a warning for a second host, not an error, so the data model and validation are ready for it. *Settled in 15.5:* a warning at `hosts[1]` past `supported_host_count` (1).
