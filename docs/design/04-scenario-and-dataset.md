# 04 — Run Files & Recordings

> A run is described by three kinds of **run file**: a **scenario** that references one **world setup** and one **host setup** per host, each pinned by content hash (D-209). This document fixes their schemas, validation and editing rules, how KITTI-360 is used, and the **sequence pack** format that recordings are packed into for the conversion ([04b](04b-world-conversion.md)) and for recorded frames. The world itself and its asset pack are in [04a](04a-mesh-world.md). Sources: [`idea-driver-elaborated.md`](../idea-driver-elaborated.md) §5, §7.2, §7.3; [`idea-world.md`](../idea-world.md) §2.2, §7.2.

## Code placement

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| Run-file model (scenario, world setup, host setup), YAML load/save, local validation, hashing, export | `avis::simulation` | `AVIS_LIB` | `include/avis/simulation/run_files*.h`, `run_file_hash.h`, `load_result.h`, `diagnostic.h`, `literals.h`, `lib/avis/simulation/` |
| Parameter schemas and their validation (05a §4; shared by the Workbench, the World for sensor models and the Driver Host for driving models) | `avis::simulation` | `AVIS_LIB` | `include/avis/simulation/parameter_schema.h` |
| Catalogue views (what a bound World and host offer, independent of the protocol) and catalogue validation | `avis::simulation` | `AVIS_LIB` | `include/avis/simulation/catalogue.h` |
| The mapping onto the World's and hosts' `describe` replies and `load` requests; the only run-file header that includes the network layer | `avis::simulation` | `AVIS_LIB` | `include/avis/simulation/run_files_protocol.h` |
| Run document: the files as editor tabs with dirty flags and revisions, a typed setter per editable value, the editing gate (§2.7) | `avis::simulation` | `AVIS_LIB` | `include/avis/simulation/run_document.h` |
| Sequence-pack readers (`stream_reader`, `blob_reader`, `box_reader`, `tile_reader`, manifest), used by the World and the tools' C++ tests | `avis::dataset` | `AVIS_LIB` | `include/avis/dataset/`, `lib/avis/dataset/` |
| Run-file editing UI (undo commands over the run document's setters, editor tabs, problems list) | `avis::workbench` | `AVIS_WORKBENCH` | `apps/workbench/ui/commands/`, `apps/workbench/simulation/run_file_model.*` |
| Packer and ingest | Python package `data_trace` | — (uv project) | `tools/data-trace/` |

## 1. Overview

A run is three kinds of file, each with a **type key** on its first line so no file is mistaken for another:

| File | Type key | Contents | Sent to |
|---|---|---|---|
| **Scenario** (`*.avis.yaml`) | `avis_scenario: 2` | The run itself: `simulation` (step, seed, duration), the world setup it uses, the hosts it uses, and what ties them together: each host's spawn, route and visibility group, by name. Plus `visualization`. | Read by the Workbench |
| **World setup** (`worlds/*.yaml`) | `avis_world_setup: 1` | The mesh world (by id and manifest hash), its recorded time window, actors, routes, spawns | Its content to the World |
| **Host setup** (`hosts/*.yaml`) | `avis_host_setup: 1` | The vehicle (contact mesh and optional display model), its sensors, the driving model and its parameters, the privileged switches, the actuation delay | Its content to its host |

A host setup names no world, spawn or route, so the same model with the same sensors can drive in any world; the scenario puts it somewhere. The **host declares its sensors**: they're a property of the vehicle and the model that needs them; the World only says which sensor models it can serve.

The scene isn't authored: it starts empty and is built by the World and the hosts during the run ([02 §6](02-communication.md#6-scene-stream)). Recordings are no longer replayed to models: a recording is converted offline into a mesh world, and the World reads sequence packs only for recorded frames (the `recorded_trajectory` model) and sensor checks ([05 §8.4](05-world.md#84-recorded_frames)).

## 2. Run files

### 2.1 Location and naming
- Scenarios use the extension `*.avis.yaml`; world and host setups `*.yaml`, conventionally in `worlds/` and `hosts/` next to the scenarios. The Workbench remembers recent scenarios.
- Run files contain **no absolute dataset or pack paths**. A world setup names a world by id; the World resolves it through its own configuration ([01 §7](01-system-architecture.md#7-configuration)).
- **Paths inside run files** (the setups a scenario references, the meshes a host setup names) are **relative to the file that contains them**.
- **An example run** is in `data/runs/` (§2.2–§2.4's files, in canonical form), with its vehicle in `data/vehicles/`.
- **Content travels, not paths.** The Workbench reads every file and sends the world setup's content to the World and each host setup's content, with its meshes, to its host. World and hosts never need access to the Workbench's disk.

### 2.2 Scenario

```yaml
avis_scenario: 2                         # schema version (required)
name: "Drive 0000 – lane follower"
description: >
  Lane follower on the recorded route, objects from ideal_objects.

simulation:
  timestep: 20ms                         # duration literal: ns|us|ms|s; 1ms..100ms
  random_seed: 42                        # u64
  duration: recorded                     # `recorded` (the world setup's window, 05 §6.4) or a duration, e.g. 120s
  time_scale: 1.0                        # initial speed; the UI can change it

world: { setup: ../worlds/kitti360_0000.yaml, hash: 3f9c…a1 }

hosts:
  - id: host-a                           # the scenario's id for this host; the bound Driver Host takes it for the session (02 §5.4)
    setup: ../hosts/lane_follower.yaml
    hash: 77d0…5e
    spawn: start                         # a spawn of the world setup
    route: recorded_drive                # optional: a route of the world setup
    visibility_group: shared             # optional, default `shared` (05 §6.3)

visualization:                           # Workbench only, never sent anywhere
  lidar:
    color_mode: intensity                # intensity | height | ring | label | uniform
    point_size: 0.05                     # metres (min 1 px on screen)
  environment:
    sun: world                           # `world` (the main drive's sun, 04a §8) or { azimuth, elevation, illuminance }
    sky: procedural
  camera:
    mode: follow                         # follow | free_fly
    follow: { target: host-a, offset: [-8.0, 0.0, 3.0], lag: 0.3s }
  layers: { host-a: [planner/candidates, perception/clusters] }   # debug layers on at start (12 §11.2)
  plots:  [ { signals: [host-a/control.steering, host-a/planner.cost] } ]   # signal plots open at start (12 §11.3)
  pause_on: [contact_start, left_drivable, host_fault]             # marker kinds, or model_event:<name>, that pause (03 §5.3); overrides workbench.yaml
```

A sun other than `world` is sent to the World as the run's sun override, since it lights the World's camera renders too ([02 §5.5](02-communication.md#55-load-world)); the run then shows a warning marker that baked shadows won't match ([04a §8](04a-mesh-world.md#8-appearance)).

### 2.3 World setup

```yaml
avis_world_setup: 1
name: "KITTI-360 drive 0000, frames 250–1450"
world: { id: kitti360_2013_05_28_drive_0000, manifest_hash: 5b1e…9d }   # pinned world (04a §6.2)
window: { frames: { start: 250, end: 1450 } }   # recorded time window of the main drive; or { start: 25s, end: 145s }
actors:
  recorded: true                         # recorded actors on their tracks (05 §6.1)
  stationary: keep                       # keep | remove
  added:                                 # optional stationary actors of this setup
    - { class: car, pose: { position: [12.0, -3.5, 0.0], yaw: 90deg }, extent: [4.4, 1.8, 1.5] }
routes:
  - { name: recorded_drive }             # from the world asset pack
  - { name: detour, points: [[0, 0], [40, 0], [40, 30]], speed_hints: [8, 5, 5] }   # drawn: run-frame x, y; heights from ground
spawns:
  - { name: start, on_route: recorded_drive, at: 0m }
  - { name: junction, pose: { position: [85.2, 14.0], yaw: 180deg } }   # height from ground
run_anchor: auto                         # auto (the first spawn's cell, 04a §2.3) or a level-16 cell "16/34311/22477"
active_radius: auto                      # auto (05 §5.2) or a distance, e.g. 250m
```

- `window` sets `t = 0` to the window's start: recorded actors, recorded frames and the default duration are measured from there. Frame indices refer to the main drive's reference timeline (§4.2a).
- Poses in a world setup are in the run frame; positions without a height take it from the `ground` rule ([02a §6.2](02a-world-host-protocol.md#62-world-services)).
- Angles (`yaw`, and a sun override's `azimuth` and `elevation`) take a unit literal (`90deg`, `1.5708rad`). A bare number other than 0 is radians with a warning suggesting a suffix. Lengths take a bare number of metres or a literal (`-0.5m`).

### 2.4 Host setup

```yaml
avis_host_setup: 1
name: "Lane follower, roof lidar"
vehicle:
  contact_mesh:  { file: ../vehicles/compact_car_contact.glb, hash: 9b21…c4 }   # vehicle frame (05 §7.1)
  display_model: { file: ../vehicles/compact_car.glb, hash: 51ae…07 }           # optional
# no dynamics section: how the vehicle moves is part of the driving model (05a §1)
sensors:                                 # fields as in 02a §4.5
  - { name: roof_lidar, kind: lidar,    model: raycast_mesh,   mount: [0.8, 0, 1.73, 0, 0, 0],
      parameters: { preset: hdl64e } }
  - { name: gnss,       kind: gnss_imu, model: ideal_gnss_imu, rate_hz: 50 }   # at most one capture per step (02a §4.5)
model:
  name: example_lane_follower            # one built-in model per host (05a §3)
  parameters: { target_speed: 8.0, objects: ideal_objects }
privileged: { ideal_objects: true, world_geometry: true }   # default true; false refuses the request (02a §6.1)
actuation_delay: 0                       # whole steps (05a §5.3)
```

- A `mount` is `[x, y, z, roll, pitch, yaw]` in metres and radians (or with unit literals) in the vehicle frame; its rotation is `Rz(yaw) · Ry(pitch) · Rx(roll)`.
- The contact mesh and display model are glTF files in the vehicle frame, z up after import ([00 §4.1](00-overview.md#41-coordinate-systems-and-units)).

### 2.5 Validation
- Parsing uses yaml-cpp into strongly typed structs. Every error reports `file:line:column` and a path such as `host-a.sensors[0].mount` or `world.spawns[1].on_route`.
- Loading a file gives a `load_result<T>`: the value (set only when there are no errors), every diagnostic, and the position of every key path, so checks that run later (validation, the World's and the host's diagnostics) are located in the file too. A YAML syntax error is one diagnostic and stops that file; loading a run fails as a whole only when the scenario can't be read, and a missing referenced file is a diagnostic at its reference.
- Unknown keys produce **warnings**, not errors, and are **kept**: saving writes them back where they were, so a file from a newer version isn't stripped by an older Workbench. A schema version the Workbench doesn't know is an error; an `avis_scenario: 1` file is refused with a message that iteration-1 scenarios aren't converted.
- **Local checks** (always): the type key matches the file's role; `timestep` is a whole number of ns within range; host ids are unique; the referenced files exist; the scenario's spawn, route and visibility-group names exist in the world setup; sensor names are unique per host; the window is ordered; a host setup's contact mesh and display model together fit the bulk-request limit of 32 MiB ([02 §4](02-communication.md#4-message-framing)).
- **Catalogue checks** (when a World and the hosts are bound): the world id and manifest hash exist in the World's catalogue, the window lies within the recorded time, the routes and spawns resolve, the sensor models exist and the world has the content they need (`textures` for cameras), the model exists in the host's registry ([02 §5.2](02-communication.md#52-world_describe), [§5.3](02-communication.md#53-host_describe)). They check against **catalogue views**, protocol-independent copies of the `describe` replies (`catalogue.h`) that `run_files_protocol.h` builds; a bound host's catalogue is matched to the scenario's host by position.
- **Parameter checks** against the model's and each sensor model's schema, with the rules of [05a §4](05a-driver-host.md#4-parameter-schemas): type and range errors are errors, unknown keys are warnings. The schema format and its validation are one library component (`parameter_schema.h`), so the Workbench, the World (sensor models) and the Driver Host (driving models) apply the same rules.
- The World and the host re-validate on `load` and are the final authority; their diagnostics join the same problems list. Validation collects and reports all problems, not just the first.

### 2.6 Hashes and changed files
- **Hashes pin the parts.** On save, the scenario records each referenced setup's content hash, and a host setup each mesh's. The hash is xxh3-64 over the file's bytes, written as 16 hex characters.
- **On open**, the Workbench compares them: a file that changed since it was pinned (for example a host setup that another scenario also uses) is shown as **changed**, and the run proceeds only after the user accepts the new version, which updates the hash on the next save.
- The world is pinned by `manifest_hash` in the world setup; a different pack on the World's machine is a catalogue error, not a silent change.
- *As implemented (task 18.10):* the example's world is built from frames 250–1450 (data-trace's `resources/kitti360_first_world_ingest.yaml`, then the world builder's `configurations/kitti360_provided.yaml`), and `data/runs/worlds/kitti360_0000.yaml` pins its hash, `0f044df325abcab0`.
- **Later, saved runs** (deferred) store the hashes and embed copies of every file the scenario references, so they stay self-contained.

### 2.7 Editing rules
- Editing is allowed **only in the `stopped` state** ([03 §3](03-simulation-core.md#3-clock-state-machine)). The UI disables editors in every other state, and the run document (`run_document.h`) rejects mutations as a second line of defence: each setter checks the clock's `editing_allowed()`.
- **`visualization` is the exception:** its edits are presentation commands ([12 §4.1](12-workbench.md#41-presentation-commands)) and change nothing in the World or a host, so they're allowed in every state. A sun override reaches the World at `load`, so changing it takes effect at the next start.
- The editor shows the **scenario, the world setup and each host setup as tabs** ([12 §6.1](12-workbench.md#61-editing-workflow)). Edits go through one `QUndoStack` of commands across the tabs and apply to the in-memory model.
- **Save** writes every changed file in canonical key order, unknown keys included. yaml-cpp doesn't keep comments or formatting, so files are rewritten in canonical form; losing comments is accepted (D-07). *Save As* applies to the active tab. *Revert*, a dirty indicator per tab and an autosave every 2 minutes (`<file>.autosave`) are provided.
- **Export run** writes the scenario and every file it references into one folder, with paths rewritten, so a run can be handed to a colleague as one unit.

## 3. KITTI-360

### 3.1 What is used

KITTI-360 is the first source of the conversion, through the `kitti360` adapter ([04b §2.3](04b-world-conversion.md#23-adapters)), not the template it's built around.

| KITTI-360 asset | Used by | Purpose |
|---|---|---|
| `data_poses/<sequence>/poses.txt` | Conversion | The provided trajectory (first world); routes and spawns |
| `data_poses_oxts/<sequence>_extract/oxts` | Conversion | `ins` stream at 100 Hz: geo-reference, compute path |
| `data_3d_raw/<sequence>/velodyne_points` | Conversion; World (recorded frames) | Lidar for the compute path; sensor checks |
| `data_3d_raw/<sequence>/sick_points` | Conversion (optional) | A second lidar |
| `data_3d_semantics/train/<sequence>` | Conversion | Fused static points with labels (first world); reference for the compute path |
| `data_3d_bboxes/train/<sequence>.xml` | Conversion | Removal of movable objects; recorded and stationary actors |
| `data_2d_raw/<sequence>/image_00…03` | Conversion (textures, milestone 2); World (recorded frames) | Textures; sensor checks |
| `calibration/*` | Conversion | Intrinsics and extrinsics → the rig |

**Train and test split.** 3D boxes and semantic point clouds exist only for the **training** sequences. A world built from a test sequence has no recorded actors and gets its classes from the conversion's fallbacks ([04b §2.5](04b-world-conversion.md#25-fallbacks)); its manifest says so in its capabilities.

**Licence**: KITTI-360 and every world built from it are CC BY-NC-SA 3.0 (D-09).

### 3.2 Class mapping
The `kitti360` adapter maps KITTI-360's labels onto Avis's class table ([04a §5](04a-mesh-world.md#5-classes-ground-and-drivable)): `road`, `sidewalk`, `parking`, `rail track`, `building`, `wall`, `fence`, `guard rail`, `bridge`, `tunnel`, `pole`, `traffic sign`, `traffic light`, `vegetation`, `terrain` and the vehicle and person classes map one to one; `ground` maps to `terrain`, KITTI-360's other static classes to `other static object`, `unknown vehicle` and `train` to `other static object` unless boxed. KITTI-360 has no kerb class; kerbs come from geometry (the slope rule) and the `sidewalk` border. The mapping table lives in the adapter's configuration (`data_trace/adapters/kitti360/kitti360.yaml`), which lists every label of KITTI-360's `labels.py`; the void labels (`unlabeled`, `ego vehicle`, `sky`, …) map to `unknown`, `polegroup`, `smallpole` and `lamp` to `pole`, `garage` to `building`, `gate` to `fence`. Point clouds carry KITTI-360's label `id`, box files its `kittiId`; the adapter knows both.

## 4. Sequence pack format

A sequence pack holds one recording as packed streams: the input of the conversion's canonical recording ([04b §2.2](04b-world-conversion.md#22-the-canonical-recording)) and the source of recorded frames for the World. It's written by `tools/data-trace`.

### 4.1 Layout

```
<pack-root>/
  2013_05_28_drive_0000_sync/
    manifest.yaml            # metadata, products, per-file xxh3 hashes, content hash (§4.7)
    rig.yaml                 # the rig in Avis's convention (§4.8)
    frames.avs               # reference timeline (§4.2a), for sources with frames
    poses.avs                # provided poses, with quality
    ins.avs                  # INS / OXTS records
    image_00.avs + image_00.avd   # camera records: index stream + blob file (§4.2)
    velodyne.avs + velodyne.avd   # lidar sweeps
    sick.avs + sick.avd
    boxes.avb                # provided boxes (§4.3)
    pointcloud/              # provided fused points (§4.6)
    ground/                  # derived ground grids (§4.6a)
```

### 4.2 Pack file (`.avs`)
A paged container of one or more **streams** of fixed-size, timestamped records, made to be read sequentially and streamed into memory. Each `.avs` file is a pack file; one file may hold several streams. It's written by the `pack` command of `tools/data-trace` (`data_trace/formats/format_pack.py`, which documents the same layout). The current format version is **3**. All values are little-endian, and nothing is aligned.

| Section | Contents |
|---|---|
| File header (14 B) | `signature` 4 ASCII bytes `"AVIS"`, `version u8` (3), `page_size u32` (bytes per page, page header included; default 8192), `page_count u32`, `stream_count u8` |
| Stream descriptors | `stream_count ×` { `first_page u32` (`0xFFFFFFFF` for an empty stream), `field_count u8`, `field_count ×` { `offset u8`, `size u8`, `data_type u8` } } |
| Pages | `page_count ×` pages of exactly `page_size` bytes, directly after the last descriptor. A stream's pages are contiguous, and streams follow one another in descriptor order. |

**Page:** `previous_page u32` and `next_page u32` (`0xFFFFFFFF` before the first and after the last page), `record_count u32`, then `record_count` records packed back to back, then zero padding. A page holds at most `⌊(page_size − 12) / record_size⌋` records; every page of a stream but its last is full.

**Record:** field 0 is always the **timestamp**, `i64` nanoseconds since the Unix epoch. The stream's own fields follow in declaration order. Timestamps are **strictly increasing** within a stream. Field offsets and sizes are single bytes.

**Data types** (`data_type`): 1 `BOOL`, 2–5 `INT8`/`INT16`/`INT32`/`INT64`, 6–9 `UINT8`/`UINT16`/`UINT32`/`UINT64`, 10 `FLOAT` (`f32`), 11 `DOUBLE` (`f64`).

The file stores neither stream names nor type names: a reader identifies a stream by its position and checks its field layout. The manifest names the file and carries its xxh3 hash.

**Variable-size records** (images, sweeps): a stream of fixed-size **index records** `{timestamp, offset u64, size u32}` points into a companion **blob file** (`<stream>.avd`), which holds the payloads back to back in record order. The blob file has a 16-byte header (`"AVBL"`, `version u32` (1), `payload_count u64`) and no other structure; the index stream is authoritative. An index record's `offset` counts from the start of the blob file, so the first payload is at 16. Payload layouts:
- **Camera image**: the source's encoded bytes unchanged (PNG for KITTI-360, A-14), decoded with WIC; optional `exposure_us f32` and `gain f32` in the index record (type `camera_index_exposure`, 28 bytes, against `camera_index`'s 20; either every image of a stream has them or none has).
- **Lidar sweep**: `u32 point_count`, `u8 channel_mask` (`intensity`, `ring`, `time_offset`), then `f32x3` positions in the sensor frame as one block, then one block per present channel in bit order (`f32` intensity, `u8` ring, `i32` time offset in ns from the record's timestamp). Every sweep of a stream has the same channels; the manifest lists them. Per-point time and ring are **optional channels** from the start, so recordings that have them never need re-packing.

**Timestamps.** Each stream's timestamps come from its sensor's own timestamps; KITTI-360 writes local time without a zone, which the packer converts as if it were UTC, parsing the fraction as an integer. Timestamps are stored **absolute**; a reader measures them from the manifest's `time_base_ns`.

**Stream types** (`data_trace/types/`): `gps`, `orientation` (existing); `frame` (`u8 has_pose`, 9 bytes); `pose` (`f64[12]` row-major 3×4 transform, vehicle → source frame, plus `quality u8` and `sigma f32[6]`, position and attitude standard deviations, for later stages to down-weight bad segments; 129 bytes); `ins` (the 30 OXTS fields in file order, 25 `f64` then 5 `i32`, 228 bytes with the timestamp); `camera_index`, `camera_index_exposure` and `lidar_index` (the index records above). An array is one field per element (`transform_00` … `transform_23`, `sigma_x`, `sigma_y`, `sigma_z`, `sigma_roll`, `sigma_pitch`, `sigma_yaw`), so every field descriptor is a scalar.

**Lookup by time.** A reader binary-searches a stream's pages by the timestamp of each page's first record, then the records within the page.

### 4.2a Reference timeline (`frames.avs`)
For sources with a frame index shared across sensors (KITTI-360), the **reference timestamp of a frame is its `image_00` timestamp**; `frames.avs` holds one record per frame index. A world setup's `window.frames` refers to this timeline of the main drive (§2.3). Sources without frames have no `frames.avs`, and their windows are given in time. Without `data_2d_raw` the `kitti360` adapter takes the frame-synchronised OXTS timestamps (`data_poses_oxts/<sequence>/oxts/timestamps.txt`, within a few milliseconds of `image_00`'s) and records `frames.source: oxts_sync` in the manifest.

### 4.3 Box file (`.avb`)
Little-endian, not aligned; coordinates in the source frame like the poses (`data_trace/formats/format_boxes.py` documents the same layout).

| Section | Contents |
|---|---|
| Header (24 B) | `"AVBX"`, `version u32` (1), `object_count u32`, `frame_count u32`, `instance_count u64` |
| Object table | `object_count ×` 256 B, in object id order: `object_id u32`, `class u8` (Avis class id), `dynamic u8`, `semantic_id u16` (the source's label), `instance_id u32` (the source's instance), `center f64x3`, `extent f32x3` (full size along the box's x, y, z), `rotation f32x4` (unit quaternion `w, x, y, z`, box → source frame, `w ≥ 0`), 8 corners `f64x3` (corner `i` takes `+extent/2` on x for bit 0 of `i`, on y for bit 1, on z for bit 2, else `−extent/2`) |
| Dynamic index | `frame_count ×` 16 B: `timestamp_ns i64` (strictly increasing), `first_instance u32`, `count u32` |
| Dynamic instances | `instance_count ×` 56 B, grouped by frame, in object id order within a frame: `object_id u32`, `center f64x3`, `extent f32x3`, `rotation f32x4` |

- The object table holds **every** object, static and dynamic, so each track has its class and source ids; a dynamic object's pose in the table is its first instance's. Instances refer only to dynamic objects.
- Object ids are stable per sequence; the conversion uses them as actors' track ids.

### 4.4 Coordinate frames
Packs store source coordinates in `f64`, in the source's frame as the manifest declares it. The adapter converts everything to Avis's frames at ingest ([04a §2](04a-mesh-world.md#2-reference-frames), [04b §2.3](04b-world-conversion.md#23-adapters)); nothing at run time sees a source frame. The iteration-1 run origin `O` is gone: the run frame's origin is the only origin.

### 4.5 Recorded poses
The recorded vehicle's poses become the world's `recorded_drive` route and default spawn, and, through the timed `route` reply ([02a §6.2](02a-world-host-protocol.md#62-world-services)), the `recorded_trajectory` model's input. `pose(t)` interpolates between the two pose records around `t`: position linearly in `f64`, rotation with slerp; gaps over 0.5 s produce a conversion warning.

### 4.6 Point cloud tiles (`.avt`, `.avp`)
Provided fused points, merged and deduplicated on a 2 cm voxel grid, split into 25.6 m × 25.6 m XY tiles; 12 bytes per point (`u16x3` position quantised in the tile's AABB, `u8x3` RGB, `u8` label, `u8x2` octahedral normal), in progressive order. `tiles.avt` holds per tile the AABB, point count, file name and xxh3 hash. They're a **conversion input** (TSDF input for the first world, the reference cloud of test step T2); the World doesn't read them. `data_trace/formats/format_point_tiles.py` documents the same layout:

| File | Contents |
|---|---|
| `tiles.avt` | Header (24 B): `"AVTI"`, `version u32` (1), `payload_kind u32` (1 points; 2 reserved for ground tiles), `tile_count u32`, `tile_size f64` (25.6). Per tile, in `(tile_y, tile_x)` order (100 B): `tile_x i32`, `tile_y i32` (the tile covers `[tile_x · size, (tile_x + 1) · size)`, likewise in y, in the pack's geo frame), AABB `f64x3` min and max, `point_count u32`, file name (32 B ASCII, zero-padded, relative to the index), `xxh3 u64` of the tile file |
| `tile_±xxxx_±yyyy.avp` | Header (60 B): `"AVPP"`, `version u32` (1), `point_count u32`, AABB `f64x3` min and max. Points (12 B): `u16x3` position `round((p − min) / (max − min) · 65535)` (0 on a flat axis), `u8x3` RGB, `u8` Avis class id, `u8x2` octahedral normal `round((o + 1) / 2 · 255)` |

- **Deduplication**: one point per voxel of the global 2 cm grid, the one with the highest confidence, then the lowest x, y, z.
- **Progressive order**: a point's level is the coarsest ℓ (cells of `25.6 · 2^−ℓ` m) at which it's the first point, in the order of its 2 cm voxel, of a cell no coarser point covers; points are stored by level. Any prefix covers the tile roughly evenly.
- **Normals** (KITTI-360 gives none): PCA over 16 neighbours within the source file, oriented up (z ≥ 0).
- The index carries the tiles' hashes, so the manifest names only the index (`pointcloud`) and its hash covers the tiles.

### 4.6a Ground tiles (`.avt`, `.avg`)
Height grids at 0.2 m per 25.6 m tile from the ground-labelled points (median per cell, holes diffused up to 2 m). In iteration 2 they're an optional aid of the conversion (for example the fitted surface of hole filling, [04b §6.3](04b-world-conversion.md#63-what-solid-means-per-use)); the ground at run time is the mesh's ground faces ([02a §6.2](02a-world-host-protocol.md#62-world-services)).

### 4.7 Manifest
```yaml
avis_pack: 2
dataset: kitti360
sequence: 2013_05_28_drive_0000_sync
source_version: "KITTI-360 v1.0"
packer_version: "0.2.0"
adapter: { name: kitti360, version: "0.1.0" }
time_base_ns: 1369730762783950352     # reference timestamp of frame 0 (§4.2a)
epoch: 2013.41                        # the recording's epoch (04a §2.1)
geo_frame:                            # the pack's frame (every coordinate is in it) and what the adapter converted from
  kind: local_enu
  origin: { latitude_deg: 48.9843445, longitude_deg: 8.4295857, height_m: 0.0 }
  converted_from: { kind: kitti360_mercator, scale_latitude_deg: 48.9843445, origin: { … }, heights: above mean sea level, geoid_undulation_m: 47.7 }
frames: { first: 0, last: 11517 }     # plus source: oxts_sync when the timeline isn't image_00's (§4.2a)
split: train
products:                             # provided products (04b §2.2), each with its source and caveats
  poses: { source: data_poses/2013_05_28_drive_0000_sync/poses.txt, caveats: [ … ] }
  boxes: { source: data_3d_bboxes/train/2013_05_28_drive_0000_sync.xml, caveats: [ … ] }
  fused_points: { … }
  labels: { … }
rig: { file: rig.yaml, sensors: 7, xxh3: "536e..." }
streams:
  frames:   { file: frames.avs,   records: 11518, xxh3: "c41e..." }
  image_00: { file: image_00.avs, blob: image_00.avd, records: 11518, rate_hz: 10.0, xxh3: "9f1c...", blob_xxh3: "a210..." }
  velodyne: { file: velodyne.avs, blob: velodyne.avd, records: 11518, rate_hz: 10.0, channels: [intensity], xxh3: "07ab...", blob_xxh3: "e4f1..." }
  ...
boxes: { file: boxes.avb, objects: 412, frames: 11518, xxh3: "5d02..." }   # when the pack has boxes (§4.3)
pointcloud: { file: pointcloud/tiles.avt, tiles: 1630, points: 98000000, xxh3: "5a96..." }   # when it has fused points (§4.6)
content_hash: "3b5e0a7c91d24f60"      # xxh3 over the sorted list of file hashes
```
- Hashes are xxh3 (64 bit) as 16 lowercase hexadecimal digits. **`content_hash`** is the xxh3 of the hashes of every file the manifest names (streams' `xxh3` and `blob_xxh3`, `rig`, `boxes`, `pointcloud`), sorted and concatenated as ASCII: it names the content whatever the files are called. The manifest itself isn't hashed.
- **`time_base_ns`** is the first frame's reference timestamp, or, for sources without frames, the earliest first timestamp of any stream. `frames` is present only with `frames.avs`. `split` is `train`, `test` or `none`; `products` is a mapping whose keys are drawn from `poses`, `fused_points`, `labels`, `boxes`, `label_taxonomy`, each with its `source` and `caveats` (empty with `products: none`).
- `geo_frame.kind` is `local_enu` with an `origin { latitude_deg, longitude_deg, height_m }` (ellipsoidal): adapters convert source frames (§4.4), so packs hold no projection, and `converted_from` says what the adapter converted from. Every KITTI-360 sequence shares the frame at KITTI-360's Mercator origin.
- **Idempotence**: the packer writes each file next to its destination and replaces it only when the hashes differ, so packing twice rewrites nothing.

### 4.8 Rig (`rig.yaml`)
The **rig** replaces iteration 1's `calibration.yaml` ([04b §2.2](04b-world-conversion.md#22-the-canonical-recording)): per sensor its kind, model and intrinsics (`pinhole` with distortion, `mei`, `kannala_brandt`), extrinsics to the vehicle frame in Avis's convention (x forward, y left, z up; camera optical axes only inside the camera model), time source and kind-specific properties. The `kitti360` adapter derives KITTI-360's extrinsics by chaining `calib_cam_to_pose.txt`, `calib_cam_to_velo.txt` and `calib_sick_to_velo.txt` with the fixed IMU-to-vehicle offset, and its intrinsics from `perspective.txt` and `image_0{2,3}.yaml` (MEI).

```yaml
avis_rig: 1
vehicle: { origin: rear-axle centre on the ground, imu_in_vehicle: [0.0, 0.30, 0.91], note: "…" }
sensors:
  velodyne:
    kind: lidar                  # camera | lidar | imu | gnss | ins | wheel_odometry
    stream: velodyne             # the pack's stream of this sensor, absent when it wasn't packed
    model: hdl64e
    extrinsics: { translation: [0.771, 0.001, 1.746], rotation: [w, x, y, z] }   # sensor → vehicle; optional uncertainty
    time_source: host            # sensor | host | gnss | unknown
    latency_s: 0.0
    properties: { beams: 64, rate_hz: 10.0, intensity_model: …, range_compensation: … }
  image_00:
    kind: camera
    model: pinhole
    intrinsics: { width: 1408, height: 376, fx: …, fy: …, cx: …, cy: …, k1: 0, k2: 0, p1: 0, p2: 0, k3: 0 }
    …
```
- Intrinsics by model, all required: `pinhole` (`width, height, fx, fy, cx, cy`, Brown–Conrady `k1, k2, p1, p2, k3`), `mei` (`width, height, xi, k1, k2, p1, p2, gamma1, gamma2, u0, v0`), `kannala_brandt` (`width, height, fx, fy, cx, cy, k1…k4`). KITTI-360's perspective images are the rectified ones, so `image_00` and `image_01` are pinholes from `P_rect_0N` without distortion, in the rectified frame (`R_rect_0N`); the fisheyes are `mei`.
- KITTI-360's pose frame (the IMU, and `poses.txt`) is x forward, y right, z down; it never leaves the adapter. The `ins` records keep OXTS's output axes (x forward, y left, z up), which are the `oxts` sensor's frame.
- **The IMU's position in the vehicle frame** isn't given by KITTI-360: its height (0.91 m) follows from the Velodyne's height above the ground in the sweeps (1.75 m) less its height above the IMU (0.84 m); along the car it's taken as above the rear axle. Both are in the adapter's configuration and the rig's `vehicle.note`.

  > **As implemented** (task 21.6): across the car, the IMU is 0.30 m left of the centre line (`imu_in_vehicle: [0.0, 0.30, 0.91]`). The calibration puts the Velodyne, the stereo pair's centre and the fisheyes' centre all 0.30 m to its right. Until then the adapter took it as on the centre line, so the vehicle origin, and with it the recorded route, `recorded_trajectory` and every sensor's extrinsics, was 0.3 m left of where the car was; the milestone-1 run's lane follower stopped behind a parked car that this made look 0.3 m closer.
- **Heights**: OXTS altitudes are above mean sea level; the adapter adds one geoid undulation for the area (47.7 m, about a metre either way) until a geoid model is wired in.
- **Mercator lengths**: KITTI-360's frame projects a sphere of radius 6 378 137 m, so its metre isn't the ground's (1.0019 m east-west, 0.999 m north-south at 49°N). Positions go through latitude and longitude exactly; box axes and pose rotations go through the projection's Jacobian, so a box's size is what KITTI-360's frame says on the ground.

## 5. Packer and ingest: `tools/data-trace`

A Python package managed with `uv`. `dt ingest <configuration>` runs an adapter (`resources/kitti360_ingest.yaml`: source, sequence, output, `products: provided | none`, an optional frame window, cameras); the `pack` command maps source files through an `input_format` adapter and a `type_declaration` into pack streams (`resources/kitti_360.yaml`); iteration 2 adds the rig, the provided products, the blob files and the manifest fields above, and the adapters of [04b §2.3](04b-world-conversion.md#23-adapters). It's idempotent (it skips files whose hashes already match), and tests use a tiny synthetic sequence fixture. The C++ readers in `avis::dataset` are built on the IO layer ([07](07-io-layer.md)), with memory mapping for indices and async reads for records; the World uses them for recorded frames.

*As implemented (task 16.8):*
- **Pack files:** `pack_file` maps a `.avs` file and checks all of it when it opens it: the layout above, page links, full pages and increasing timestamps. `stream_reader<Record>` reads one stream as a record type that declares its field types.
- **Blob files:** `blob_reader` checks the index against the `.avd` file when it opens them and reads payloads through `async_file`. `decode_lidar_sweep` decodes a sweep.
- **Boxes, manifest and rig:** `read_boxes` reads the box file. `parse_sequence_manifest` and `parse_rig` read the YAML files and ignore unknown keys.
- **Hashes:** `verify_hashes` checks every file the manifest names and the content hash on a parallel worker.
- **Errors** are in `error_domain::dataset`: `pack_invalid`, `stream_layout_mismatch`, `record_out_of_range`, `blob_invalid` and `hash_mismatch`.
- **Not yet:** the point-cloud and ground tile reader (`tile_reader`), which the World doesn't need.
