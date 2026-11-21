# Avis Design Documents — Overview

| | |
|---|---|
| Status | Draft, design iteration 2 |
| Sources | [`docs/idea.md`](../idea.md); for iteration 2 [`idea-driver-elaborated.md`](../idea-driver-elaborated.md), [`idea-driver-world-api.md`](../idea-driver-world-api.md), [`idea-world.md`](../idea-world.md) |
| Nature | **Target design.** The code moves toward this design; where existing code differs, the design wins unless a document says otherwise. |

## 1. Purpose

Avis is a **visual development tool for driving models**. A developer judges a model by **watching it drive**: the vehicle, what its sensors delivered, what the model believed and planned, stepping through the moments that look wrong, changing something, and running again. Avis doesn't score models and doesn't compare them against a recorded reference; evaluation stays out of scope (D-201).

The world the models drive through is **built from a real dataset**: camera images, lidar, IMU and GNSS are converted offline into a **geo-referenced 3D world made of triangles**. Vehicles travel on its drivable surface, their sensors sense it, contacts are checked against it, and the Workbench shows it (D-202). There is no ego vehicle and no shadow vehicle: a vehicle is simply driven by a model, wherever the model drives it, and sensor data is produced at its pose.

Iteration 2 builds a system of three applications and an offline tool:

- **Workbench**: where the developer works on a driving model. It opens, edits and saves a run, binds a World and the Driver Hosts, owns the virtual simulation clock, and shows the run in real time with a DirectX 12 renderer embedded in a Qt Quick UI: the world mesh, the vehicles and actors, sensor views, the model's belief and debug drawing, signal plots and a timeline that can pause the run on the moments that matter ([12](12-workbench.md)).
- **World**: the owner of the simulation. A headless GPU process that loads the mesh world, moves its recorded actors, receives each hosted vehicle's pose, checks contacts, produces sensor samples against the mesh (ray-traced lidar, rasterised cameras, ideal GNSS/IMU), and answers world services and privileged requests ([05](05-world.md)).
- **Driver Host**: runs one driving model, built into the host, and **owns the pose of its vehicle**. It advances its vehicle with the model's own motion code, hands the model its samples, and publishes the model's belief, debug layers, signals and events ([05a](05a-driver-host.md)).
- **World builder** (offline, Python): converts a recording into a world asset pack ([04b](04b-world-conversion.md)).

They advance in **two-level lockstep**: Workbench → World → hosts ([02](02-communication.md), [02a](02a-world-host-protocol.md)). All three applications are built on the **Avis library**: library runtime, thread pool, parallel scheduler, async IO, network, geo, scene management, RHI and render graph.

## 2. Document map

| # | Document | Scope |
|---|---|---|
| 00 | [Overview](00-overview.md) | This document: purpose, scope, conventions, glossary, dependencies |
| 01 | [System architecture](01-system-architecture.md) | Processes, deployment, data flow, threading, error policy, configuration |
| 02 | [Communication & lockstep](02-communication.md) | Zenoh topology, discovery and binding, key expressions, framing, the Workbench's message catalogue, scene stream, two-level lockstep, failure handling |
| 02a | [World–host protocol](02a-world-host-protocol.md) | `advance`/`observe`, sensor kinds, models and subscriptions, samples, world services, privileged requests, tiles, `capture` |
| 03 | [Simulation core](03-simulation-core.md) | Virtual clock, fixed timestep, time scaling, slowdown, interpolation, pause on marker, determinism rules |
| 04 | [Run files & recordings](04-scenario-and-dataset.md) | Scenario, world setup and host setup files, validation, editing rules, KITTI-360 integration, the sequence pack format |
| 04a | [The mesh world](04a-mesh-world.md) | Reference frames, quadtree index, `avis::geo`, class table, world asset pack format |
| 04b | [World conversion](04b-world-conversion.md) | The offline pipeline from a recording to a world asset pack, and how it's tested |
| 05 | [World application](05-world.md) | Step pipeline, loading, active set, CPU BVH, actors, contacts, sensor models, publishing |
| 05a | [Driver Host application](05a-driver-host.md) | Model interface and registry, step execution, debug API, example models, fault isolation, debug mode |
| 06 | [Thread pool](06-thread-pool.md) | `avis::threading::thread_pool`: pool of long-running threads, stop/join lifecycle |
| 07 | [IO layer](07-io-layer.md) | Async file IO with stdexec + ASIO, error propagation |
| 08 | [Scene management](08-scene-management.md) | ECS with EnTT, components, scene graph, snapshots, glTF assets |
| 09 | [RHI](09-rhi.md) | DirectX 12 hardware interface: devices, queues, memory, bindless, barriers, shaders |
| 10 | [Render graph](10-render-graph.md) | Build / compile / execute, async compute, aliasing, multi-view, multi-threaded recording |
| 11 | [Scene renderer](11-renderer.md) | Clustered deferred + forward pipeline, CSM, GTAO, TAA, tonemapping, point clouds, debug blit, sensor views |
| 12 | [Workbench application](12-workbench.md) | Qt Quick UI, QQuickRhiItem interop, camera, panels, editing, inspection |
| 13 | [Build, tooling & quality](13-build-and-quality.md) | CMake layout, dependencies, shader build, Python tools, logging, testing |
| 14 | [Library runtime](14-library-runtime.md) | `avis::runtime`: configuration, default services, initialisation and shutdown order |
| 15 | [Parallel scheduler](15-parallel-scheduler.md) | `stdexec::get_parallel_scheduler()` backed by the runtime's `exec::static_thread_pool` |
| 17 | [Graphics layer: frames and transfers](17-graphics-frames-and-transfers.md) | Frame scheduler, GPU profiler, upload and readback queues (draft) |
| 18 | [Graphics layer: shaders and pipelines](18-graphics-shaders-and-pipelines.md) | Shader library and manifest, reflection, binding layout, pipeline cache (draft) |
| 19 | [RHI ray tracing](19-rhi-ray-tracing.md) | Acceleration structures and inline ray queries (DXR 1.1) for the World's lidar |
| 99 | [Decisions & open questions](99-decisions-and-open-questions.md) | Decision log, assumptions made on the user's behalf, items still to confirm |

Suggested reading order: 00 → 01 → 02 → 02a → 03 → 04 → 04a → 05 → 05a → 12 for the system; 04b for the conversion; 14 → 06 → 15 → 07 → 08 → 09 → 19 → 10 → 11 for the library and rendering.

## 3. Scope of iteration 2

Iteration 2 is built in **milestones**, each ending in something a developer can watch in the Workbench (D-228):

| Milestone | Delivers |
|---|---|
| **1. The first end-to-end run** | A lane follower driving the recorded route through a KITTI-360 mesh world: the first world ([04b §12](04b-world-conversion.md#12-stages-of-work) R0–R1), GPU lidar (R2), `ideal_objects`, `ideal_gnss_imu`, `ground` and contacts (R3), inspected in the Workbench with the world mesh, debug layers, signals, the timeline and pause on marker. Needs KITTI-360's `data_poses`, `data_poses_oxts`, `calibration`, `data_3d_raw` (Velodyne), `data_3d_semantics` and `data_3d_bboxes` ([04b §11](04b-world-conversion.md#11-configuration-and-testing-with-kitti-360-alone)). |
| **2. Cameras** | Textured mesh tiles and the rasterised camera sensor model with the deterministic render profile; camera panels in the Workbench (R4). Needs `data_2d_raw`. |
| **3. The compute path on raw data** | Every conversion stage in `compute` mode, tested on KITTI-360's raw data in steps T1–T5 (R5) |
| **4. Dynamic actors from removed objects** | Moving objects removed during reconstruction become actors with tracks, also without annotated boxes (R6) |
| **5. Fusing several drives** | Cross-drive registration, fusion per anchor cell, the change rule and cell versions (R7) |

The order after milestone 1 may change with what that run teaches.

### In scope
- Windows 11 only (x64). C++23, CMake, MSVC toolchain. Python (≥ 3.14, `uv`-managed) for tools.
- Three applications, Workbench, World and Driver Host, communicating over Zenoh with a custom binary message format; shared memory between World and host on one machine behind a switch. The Workbench discovers Worlds and hosts with Zenoh scouting and binds them; it can also start a local World and Driver Host itself. They may run on one machine or on several in a LAN.
- Deterministic, fixed-timestep, two-level lockstep driven by the Workbench, with two phases per step (`advance`, `observe`).
- **Closed loop in a mesh world**: vehicles drive wherever their models drive them; synthetic sensors are produced against the mesh at each vehicle's pose.
- The mesh world: geo-referenced triangle-mesh tiles on a custom quadtree, ENU frames, per-face classes and reflectivity, textures (milestone 2), recorded and stationary actors, routes and spawns; built offline from KITTI-360 by the Python world builder.
- Sensor models: ray-traced lidar (`raycast_mesh`, DXR 1.1), `ideal_gnss_imu`, the rasterised camera from milestone 2; recorded frames for the `recorded_trajectory` example model. The privileged `ideal_objects` request for perfect perception.
- Driving models built into the Driver Host behind an internal C++ model interface, with a debug-drawing API, signals and events; example models `example_lane_follower`, `example_constant_speed`, `recorded_trajectory`.
- Geometric contacts and the drivable area, reported and never resolved; no physics engine.
- Real-time rendering in the Workbench: clustered deferred plus forward transparency, CSM, GTAO, PBR, TAA, tonemapping, debug blit; the world mesh from a local tile cache.
- Inspection: entity tree and inspector, free-fly and follow cameras, sensor views, debug layers, signal plots, a timeline with markers and pause on marker.
- Editing the scenario, world setup and host setups in the Workbench, while the simulation isn't running.
- Screenshots of the 3D viewport and of the whole window ([11 §12.1](11-renderer.md#121-screenshot-capture)).
- One host per run. The protocol is designed for several (entity ids, visibility groups), so a second host with ghost runs needs no redesign.

### Out of scope (explicitly deferred)
- Evaluation, metrics and scoring; comparing against a recorded reference.
- Rewinding the simulation (D-213); pause on marker covers stopping at the moment of interest.
- Recording a run and replaying it, saved runs, and recording the World–host boundary (D-54).
- A second host and ghost runs (designed for, not built); worlds from own recordings, whose adapter waits for the rig (D-264).
- Radar (D-230), own-process models (D-217), photoreal appearance (D-257), a `map` world service.
- A physics engine or vehicle dynamics in Avis (D-211).
- HDR display output. Vulkan or any other graphics API, and the D3D12 Agility SDK.
- Shader hot reload and pipeline libraries. Python as an in-application scripting language.
- Re-synchronising a process that reconnects mid-run (A-16).
- Video capture of the viewport.

## 4. Global conventions

### 4.1 Coordinate systems and units

| Item | Convention |
|---|---|
| Units | SI: metres, seconds, radians, kilograms. Angles in the UI are shown in degrees. |
| Axis convention | **One convention for every frame**: right-handed, **z up**, metres; frames differ only by rigid transforms, never by axis swaps ([04a §2.2](04a-mesh-world.md#22-one-axis-convention-for-every-frame)). |
| World frames | ENU: x east, y north, z up. Stored tiles use their quadtree anchor cell's frame; everything at run time uses the **run frame**, an ENU frame at the run's start cell ([04a §2](04a-mesh-world.md#2-reference-frames)). Reference: WGS84 / ITRF2020 at epoch 2020.0, ellipsoidal heights. |
| Body frames | Vehicle, actor and sensor frames: x forward, y left, z up. A vehicle's origin is the rear-axle centre on the ground. Yaw is counter-clockwise from east, so yaw 0 faces east; compass headings are a separate field. |
| Camera optical axes | z forward, x right, y down, confined to camera models and the renderer's view matrix |
| Precision | `f64` for motion (poses, velocities, tracks, routes), `f32` for geometry, both in the run frame; one origin per run, no separate run origin ([04a §2.4](04a-mesh-world.md#24-precision)) |
| glTF assets | glTF is right-handed **Y up**. It is converted at import with the fixed rotation `R = RotX(+90°)`, which maps glTF +Y to Avis +Z. |
| View / clip space | Right-handed view space looking down −Z. **Reverse-Z** infinite-far projection, depth format `D32_FLOAT`, clear depth 0, depth test `GREATER_EQUAL`. |
| Time | `std::chrono::nanoseconds` on `int64_t` for all simulation time. Floating-point time is never accumulated. Simulation time `t = 0` is the start of the run; the world setup maps it to the recorded time window ([04 §2.3](04-scenario-and-dataset.md#23-world-setup)). |
| Recorded time | Dataset timestamps are converted to nanoseconds on one time base per recording ([04b §3](04b-world-conversion.md#3-time-synchronisation-calibration-and-deskew)). |

### 4.2 Code conventions
- `snake_case` for types, functions and variables. Member variables have a trailing underscore (`device_`). This matches the existing code.
- Namespaces: see §4.3.
- Headers live in `include/avis/<component>/`, sources in `lib/avis/<component>/`. Include guards follow the `AVIS_<COMPONENT>_<FILE>_H` pattern.
- Formatting follows the repository `.clang-format`.
- Errors: `std::expected<T, avis::error>` for recoverable errors, exceptions for unrecoverable ones (see [01 §6](01-system-architecture.md#6-error-handling-policy)).
- Math: Eigen (`external/eigen-5.0.1`) is used throughout. Single precision (`Eigen::Vector3f`, `Eigen::Quaternionf`, `Eigen::Matrix4f`) for geometry, rendering and scene data; double precision (`Eigen::Vector3d`, `Eigen::Quaterniond`) for poses, tracks and geodetic work, all in the run frame.

### 4.3 Code placement: namespaces and CMake targets
All Avis **library** features are built into **one CMake target, `AVIS_LIB`**. Features are separated by namespace and directory, not by CMake target. Every design document starts with a *Code placement* table naming the namespace, CMake target and location of each feature it describes. The full map is in [13 §2.1](13-build-and-quality.md#21-library-targets).

| Namespace | Contents | CMake target |
|---|---|---|
| `avis` | Error type, runtime, virtual clock, FSM, enum flags | `AVIS_LIB` |
| `avis::log` | Logging facade | `AVIS_LIB` |
| `avis::threading` | Thread pool, parallel scheduler backend (independent) | `AVIS_LIB` |
| `avis::io` | Async IO | `AVIS_LIB` |
| `avis::network`, `avis::network::protocol` (`::world`, `::host`, `::world_host`) | Zenoh wrapper, framing, protocol messages, sensor payload codecs | `AVIS_LIB` |
| `avis::geo` | Frames, datum, quadtree ids, anchors | `AVIS_LIB` |
| `avis::world_asset` | World asset pack reader | `AVIS_LIB` |
| `avis::simulation` | Simulation time, clock state, run-file model, parameter schemas | `AVIS_LIB` |
| `avis::dataset` | Sequence-pack readers | `AVIS_LIB` |
| `avis::scene`, `avis::scene::components` | Scene, scene graph, components, assets, snapshots | `AVIS_LIB` |
| `avis::rhi` | Render hardware interface (`avis::rhi::d3d12` internal), ray tracing | `AVIS_LIB` |
| `avis::graphics` | Render graph | `AVIS_LIB` |
| `avis::workbench::rendering` | Scene-agnostic scene renderer, linked by the Workbench and, for camera sensors, the World ([11 §16](11-renderer.md#16-sensor-views)) | `AVIS_WORKBENCH_RENDERING` (static library without Qt) |
| `avis::workbench`, `avis::workbench::representation` | Workbench application; scene representation: semantics → meshes and materials | `AVIS_WORKBENCH` |
| `avis::world` | World application | `AVIS_WORLD` |
| `avis::driver_host` | Driver Host application, model interface, model library, built-in models | `AVIS_DRIVER_HOST` |
| `avis::stepper` | Headless lockstep test CLI | `AVIS_STEPPER` |
| `avis::shader_loading` | Shader manifest parser and shader-directory loading, shared by the Workbench and the World ([12 §10](12-workbench.md#10-shader-loading)) | `AVIS_SHADER_LOADING` |

## 5. Glossary

| Term | Meaning |
|---|---|
| **Tick / step** | One fixed-timestep advance of the simulation, of length `delta_time`, in two phases (`advance`, `observe`). |
| **Frame** | One rendered image. Frames and ticks are decoupled. |
| **Lockstep** | The Workbench issues step *k* to the World only after it has committed step *k−1*; the World issues each phase of step *k* to every host and waits for all of them. |
| **World** (capitalised) | The world application, owner of the simulation. "The world" is the mesh world it holds. |
| **Host**, **Driver Host** | *Host* is the protocol role that runs a driving model; the Driver Host is Avis's host application. |
| **Mesh world** | The geo-referenced triangle-mesh tiles, actors, routes and spawns built from a recording; stored as a **world asset pack**. |
| **World state** | The simulation's state, owned by the World: the mesh world, actors, hosted vehicles' reported poses, contacts. |
| **Belief** | A host's model of what it knows: perceived objects, belief geometry, plans. Owned by the host. |
| **Vehicle** | A vehicle driven by a model in a host; each host has exactly one. |
| **Recorded actor**, **stationary actor** | A recorded moving object replayed along its track; a parked object kept at its recorded pose. Neither reacts to hosted vehicles. |
| **Route**, **spawn point** | A polyline a model may follow (for example the recorded drive); a named start pose. |
| **Run frame** | The one ENU frame a run computes in, anchored at the quadtree cell of the first spawn. |
| **Anchor cell**, **leaf tile** | A level-16 quadtree cell with its own ENU frame; a level-20 mesh tile (about 25 m). |
| **Sensor kind**, **sensor model** | The payload contract (`camera`, `lidar`, `gnss_imu`); how the World produces samples of a kind (`raycast_mesh`, …). |
| **Subscription** | A host's declared sensor, fixed for the run; its samples arrive on a sensor key. |
| **World service**, **privileged request** | Requests any model may use (`ground`, `route`, `world_info`); requests that give knowledge a real vehicle couldn't have (`world_geometry`, `tile`, `ideal_objects`), marked when used. |
| **Debug layer**, **signal**, **model event** | A named group of a model's debug drawing; a named scalar plotted over time; a model-emitted timeline marker. |
| **Pause on marker** | Pausing the run as soon as a chosen kind of timeline marker occurs. |
| **Sequence pack** | The preprocessed, random-access recording format; in iteration 2 an input of the conversion and the source of recorded frames for the World. |
| **Scene stream** | The pub/sub messages that carry world-state changes (from the World) and belief changes (from each host) to the Workbench, committed per step and source. |
| **Snapshot** | An immutable, render-relevant copy of the scene state produced by the simulation thread for the renderer's frame chain. |
| **Virtual resource** | A render-graph resource handle that is bound to a physical GPU resource only at execution time. |
| **View** | One camera rendering through the render graph, for example the main viewport, a picture-in-picture view or a sensor view. |

*Ego vehicle*, *shadow vehicle*, *Driver* and *oracle* are iteration-1 terms and no longer used.

## 6. Third-party dependencies

| Library | Use | Location / acquisition | Status |
|---|---|---|---|
| Qt 6.11.1 (Core, Gui, Qml, Quick, ShaderTools, GuiPrivate) | Workbench UI, QRhi | System install, `find_package` | Existing |
| DirectX 12 (Windows SDK) | RHI, including DXR 1.1 inline ray queries | Windows SDK ≥ 10.0.26100 | Existing |
| DXC | Offline shader compilation | `tools/dxc` | Existing |
| D3D12MemoryAllocator 3.2.0 | GPU memory allocation | `external/` | Existing |
| EnTT 4.0.0 | ECS | `external/` | Existing |
| Eigen 5.0.1 | Math | `external/` | Existing |
| stdexec | Sender/receiver | `external/` | Existing |
| ASIO 1.36.0 | Async file IO | `external/` | Existing |
| Catch2 3.4.0 | Unit tests | `FetchContent` in `tests/CMakeLists.txt` ([13 §4](13-build-and-quality.md#4-dependency-management)) | Existing |
| **zenoh-c + zenoh-cpp (1.x)** | Inter-process communication, shared memory behind a switch | `external/` (prebuilt zenoh-c release + header-only zenoh-cpp; shared-memory support verified by a spike, [02 §2.1](02-communication.md#21-shared-memory)) | **New** |
| yaml-cpp 0.9.0 | Run files, configuration, shader manifest | `external/yaml-cpp-0.9.0` | Existing |
| fastgltf 0.9.1 | glTF 2.0 loading (world tiles, vehicle models) | `external/fastgltf-0.9.1` | Existing |
| simdjson 4.6.11 | JSON parser used by fastgltf, and by the glTF importer for Avis's glTF extensions ([08 §5](08-scene-management.md#5-assets-gltf)) | `external/simdjson-4.6.11` | Existing |
| spdlog 1.17.0 | Logging | `external/spdlog-1.17.0` | Existing |
| **xxHash (0.8.x)** | xxh3 hashes: tiles, run files, shader manifest, pack verification, `--record-hashes` | `external/` (header-only, `XXH_INLINE_ALL`) | **New** |
| Windows Imaging Component | PNG/JPEG decoding (recorded images, glTF textures), JPEG encoding on request | OS | Built in |
| H3 4.4.1 | Not used: the custom quadtree covers indexing and tiling (D-203) | `external/` | **To be removed** |

- **KTX2** textures of world tiles (BC7 blocks with stored mips) are read by a small reader of Avis's own in `avis::scene`; BC7 encoding happens offline in the world builder (D-304, [08 §5.3](08-scene-management.md#53-texture-formats)). No new run-time dependency.
- **QOI** image coding is implemented in `avis::network` (the format fits on one page); no dependency ([02a §5.4](02a-world-host-protocol.md#54-image-encoding)).
- **Jolt Physics is no longer a dependency**: Avis ships no physics engine (D-211). A model that wants one links it itself.
- **No Embree, S2 or PROJ** in run-time code: Avis has its own BVH and quadtree. The **dependency policy** (D-254): offline tools may use heavy dependencies through Python packages (Open3D or VDBFusion, GTSAM, a KISS-ICP-like odometry, pyproj, segmenters, [04b](04b-world-conversion.md)); run-time applications and libraries stay lean, and a new dependency there needs an explicit decision.

New dependencies are vendored in `external/` with pinned versions, as the existing ones are. Versions, licences and build options of everything in `external/` are listed in [`external/README.md`](../../external/README.md). The choices are discussed in [99](99-decisions-and-open-questions.md).
