# World Query API: sensor suite, subscriptions and transport options

| | |
|---|---|
| Status | **Proposal, decisions made** ([main doc §14](idea-driver-elaborated.md#14-decisions), rows 29 to 38 and 42 to 46). It changes nothing in `docs/design/` or `docs/tasks/`. |
| Part of | [`idea-driver-elaborated.md`](idea-driver-elaborated.md) (read that first for the World / Driver Host split) |
| Source | [`idea-driver.md`](idea-driver.md) |

The World holds a **geo-referenced triangle-mesh world** built from a dataset ([`idea-world.md`](idea-world.md)); every sensor sample is computed against that mesh. This document covers the World's query API from `idea-driver.md`: a standard **sensor-suite interface** (camera and lidar queries with given poses and parameters, radar once it's needed, a fixed set of sensor kinds, as few sensor-model assumptions as possible), an **observer / subscription** pattern, and the **transport** options with their trade-offs. *World* is the world application and *host* the protocol role that the Driver Host fills (main doc §6).

---

## 1. Requirements, restated

From the notes, plus what the main document adds:

1. A client gives a sensor **kind**, a **pose** and **parameters**, and the World answers with what that sensor sees: an image or a point cloud (a radar view once a radar kind exists, §2.1).
2. A **fixed set of kinds**. Within a kind, make as few assumptions as possible about the sensor **model** (how the data is produced from the mesh: ray-cast, rasterised, idealised).
3. **Observer pattern**: clients declare their sensors and get data pushed to them, rather than polling. The notes ask for a *dynamic* pattern; this proposal makes it dynamic **between runs** (any sensor set can be declared at each `load`) but fixed **during** a run, so a run is deterministic by construction (§4.2).
4. It must work in **lockstep**: a sample belongs to a step, and the step isn't complete until the samples are delivered ([02 §6.3](design/02-communication.md#63-scene-stream-sequencing-and-commit) does the same for the scene stream).
5. It must be **deterministic** ([03 §6](design/03-simulation-core.md#6-determinism-rules)): the same subscriptions at the same steps give the same bytes.
6. It must carry **large payloads** (images, point clouds) on one machine and across a LAN ([01 §3](design/01-system-architecture.md#3-deployment)).
7. It must work for **more than one observer**: hosts, the Workbench, a recorder.

---

## 2. Concepts

### 2.1 Sensor kinds (the fixed set)

The notes name camera, lidar and radar. Radar is left out for now (below); one kind the notes don't name is worth having from day one, because today's design already uses it:

| Kind | Payload (kind-level contract) | Why it's in the set |
|---|---|---|
| `camera` | Image: `width`, `height`, `format` (`rgb8`, `rgba8`, `gray8`, `depth_f32`, `label_u16`, …), `encoding` (`raw`, `qoi`, `png`, `jpeg`; the default rule is in §5), `row_stride`, bytes; plus the **calibration actually used** (the `avis_camera_calibration` of [05 §5.3](design/05-driver.md#53-c-interface-avis_pluginh-abridged): `pinhole` or `MEI`) | Requested |
| `lidar` | Point set in the sensor frame with optional channels, the layout of today's `lidar_sweep` scene message ([02 §5.8.6](design/02-communication.md#586-lidar_sweep)), which this kind replaces (`float32` or `quantized16` positions; `intensity`, `ring`, `color` channels; add `time_offset` and `label`) | Requested; already a message |
| `gnss_imu` | A generic navigation record: WGS84 and world position, velocity, attitude, angular rates, accelerations, each with an accuracy, plus a fix type; optional raw IMU and raw GNSS sub-records. Not tied to one receiver's layout: today's `avis_oxts_record` ([05 §5.3](design/05-driver.md#53-c-interface-avis_pluginh-abridged)) maps onto it | Proposed: it's how a model learns where its own vehicle is. Synthetic (`ideal_gnss_imu`: the vehicle's state, with optional noise), replacing today's recorded ego estimate ([05 §3.2](design/05-driver.md#32-ego-estimate)) |

**Radar is left out until it's needed.** The notes ask for it, but KITTI-360 has no radar and no model needs one yet, so the set has no `radar` kind and the World no radar model. Adding it later is an append-only change to the World–host API (a new kind and its payload, advertised as a capability, main doc §10.5): hosts that don't use it are unaffected. When it comes, the obvious starting point is a detection list (range, azimuth, elevation, radial velocity, optional RCS) from an object-level model on the actor boxes.

**Objects aren't a sensor kind.** Perfect perception, today's oracle, comes from a privileged **request**, `ideal_objects` (§4.3): a model asks for objects when it wants them. Learned perception is the model's own: it turns sensor samples into objects itself.

The kind fixes the **payload shape**. It's what lets a model be written against "a lidar" without knowing how the model turns the mesh into points (beam pattern, noise, dropouts). Everything that varies between models goes into model parameters (§2.3).

**Every sample has the same header**: `sensor_id`, `kind`, `model`, `step_index`, `capture_time_ns` (and optional `capture_end_time_ns` for sweeps and rolling shutters), `sensor_pose` (the sensor frame's pose in the run frame, `f64` position, like `pose` in [02 §5.7](design/02-communication.md#57-common-types)), and a `status` (`ok`, `no_data` this step, `degraded`, `unavailable`). There's no per-kind frame convention: every payload uses Avis's one convention ([world doc §3.5](idea-world.md#35-one-convention-one-origin-fewer-transformations)). Point payloads are in the **sensor frame** (`f32`).

### 2.2 Sensor models

A **sensor model** produces samples of one kind. The World advertises its models in `describe` (as the Driver advertises data sources today, [02 §5.2](design/02-communication.md#52-describe)):

| Field | Meaning |
|---|---|
| `name`, `version`, `kind` | e.g. `raycast_mesh` / `lidar` |
| `pose_binding[]` | Which poses it can serve (§3) |
| `world_content[]` | What it needs from the world: `mesh`, `textures`, `semantics`, `reflectivity`, `actors` (so the catalogue can say a model is unavailable for a world without it, for example a camera on an untextured mesh) |
| `parameters_schema` | YAML schema text, same subset and rules as driving-model schemas ([05 §5.8](design/05-driver.md#58-parameter-schema), D-49) |
| `privileged` | `1` for models a real vehicle couldn't have (none of the next iteration's models; perfect perception is a request, §4.3) |
| `capabilities_required` | Dataset capabilities it needs (`boxes`, `semantics`, D-51) |

With no recorded vehicle in the simulation (main doc §7.2), every model is **synthetic**, computed against the mesh at the vehicle's pose. Models in the next iteration ([main doc §13.1](idea-driver-elaborated.md#131-scope-of-the-next-iteration)): `raycast_mesh` for `lidar` (rays traced on the GPU against the mesh triangles and actor boxes, intensity from per-face reflectivity, [world doc §6.2](idea-world.md#62-where-sensor-simulation-runs)), `ideal_gnss_imu` for `gnss_imu` (the vehicle's world pose converted to WGS84 through the world's geo-reference with `avis::geo`, heights ellipsoidal; velocity, angular rates and acceleration as the host reports them, checked against the pose sequence, with a warning marker when they disagree; the IMU part as a real IMU measures it, specific force and angular rates in the body frame, so a vehicle at rest reads +9.81 m/s² up; main doc §14 row 24). From milestone 2: `rasterized_camera` on the textured mesh ([world doc §6.2](idea-world.md#62-where-sensor-simulation-runs)). The one exception is the recorded frames served to the `recorded_trajectory` example model (main doc §7.2 C), which only exist at the recorded poses.

Sensor models are **built into** the World, as driving models are built into the Driver Host (main doc §11); the parameter schema and catalogue describe them the same way.

### 2.3 "As few assumptions as possible"

The kind-level contract stays minimal; models declare the rest:

- **Mount**: always a pose relative to the thing the sensor is bound to (§3), in the vehicle frame (x forward, y left, z up, [world doc §3.5](idea-world.md#35-one-convention-one-origin-fewer-transformations)) for vehicles. A camera's mount points its x axis along the viewing direction; the optical-axis convention stays inside the camera model. No kind-specific mount fields.
- **Kind-level parameters** (understood by every model of the kind) are kept to the bare minimum: `camera` → optional `width`, `height`, `format`, `encoding`, an optional requested calibration, and `max_distance` (how far it sees, default 500 m; it sizes the far ring of tiles, main doc §10.9); `lidar` → optional `encoding` and channel mask; both → `see_own_vehicle` (default `false`: rays and renders skip the sensor's own vehicle, main doc §8.1). Nothing else.
- **Model parameters** (field of view, beam pattern, noise, range, …) are free-form YAML validated by the model's schema. The reply returns the **effective** parameters and calibration, as `load_scenario` returns `effective_parameters` today ([02 §5.4](design/02-communication.md#54-load_scenario)).
- **Mismatch is reported, not guessed.** A model that can't honour a request (a resolution, a channel, a range beyond the mesh's extent) returns what it will actually deliver and a warning diagnostic. The client decides whether that's acceptable.

---

## 3. Sensor models and pose binding

The notes say "if I provide a position, looking direction and camera parameters, the world responds with the resulting image". Because the world is a mesh and every model is synthetic (§2.2), that holds anywhere the mesh reaches: a sensor is a mount on something that has a pose, and the World computes the sample from there. The binding says what that something is:

| `pose_binding` | Mount relative to | Example |
|---|---|---|
| `vehicle` | The subscriber's own vehicle, whose pose the host reports each step (main doc §7.1) | A roof lidar on the model's vehicle: the normal case |
| `world` | A fixed world pose | An infrastructure camera, or a Workbench debug view |

There's no binding to **another** actor or vehicle: a sensor is either on the subscriber's own vehicle or at a fixed pose. A chase view is drawn by the Workbench's own renderer, and "what would a sensor see from over there" is a one-shot `capture` with `world` binding at that vehicle's current pose (§4.1). That keeps every host's sensors on its own vehicle. There's no binding for a recorded vehicle either: the recording vehicle isn't part of the simulation (main doc §7.2). A sensor check against a recorded frame (main doc §9.6) is a one-shot `capture` with `world` binding at the recorded sensor pose.

---

## 4. Interaction pattern: subscriptions and one-shot queries

### 4.1 Options

| Option | How | Pros | Cons |
|---|---|---|---|
| **A. Subscriptions (observer)** | A client **declares** a sensor once (`subscribe`), gets back a `sensor_id` and a key, and receives a sample on every step where a capture falls. Subscriptions are made at `load` and hold for the whole run (§4.2). | Matches the notes. One request for the whole run, not one per step. Fan-out for free: the Workbench or a recorder can observe the same key. The World can prepare for known subscriptions (load the mesh tiles near each subscribed vehicle). | The World keeps per-subscription state. |
| B. Pull per step | The host queries each sensor every step with its pose and parameters. | Stateless World. The pose is in every request, so "any pose" is natural. | One round trip per sensor per step, inside the lockstep critical path. No fan-out. No prefetch hint. |
| **C. A + one-shot queries** | Subscriptions for the run, plus a read-only `capture` query against the **committed** state for ad-hoc use. | Covers the Workbench's "what does the world look like from here" without a subscription. | One-shot results must be marked non-lockstep. |

**Decision: C.** Subscriptions carry the lockstep data; the one-shot `capture` is a debugging and visualisation aid that never affects the simulation. **Only the Workbench and offline tools may call it; hosts are refused**, so a host's inputs stay exactly its fixed subscriptions (§4.2) and its requests, and runs stay reproducible. Results are marked non-lockstep, aren't part of any step's commit, and come from the same sensor models as subscriptions. Uses: the sensor-model check against recorded frames ([world doc §6.5](idea-world.md#65-checking-sensor-models-against-the-recording)), "what would it see from here" (main doc §9.2), and views from another vehicle's pose (§3).

### 4.2 Subscription lifecycle

```mermaid
sequenceDiagram
    participant H as Host
    participant W as World
    participant O as Other observer (Workbench)
    Note over H,W: during load
    H->>W: register_vehicle {contact_mesh, display_model?}
    W-->>H: {entity_id, diagnostics}
    H->>W: subscribe {name, kind, model, pose_binding, mount, rate_hz, phase_ns, kind_parameters, parameters, delivery}
    W-->>H: {sensor_id, key, effective_parameters, calibration, diagnostics}
    loop every step k with a capture
        W-->>H: sample on key (sequence s), listed in phase-2 range
        W-->>O: same sample (if O listens on the key)
    end
    Note over H,W: subscriptions end with the run (stop or unload)
```

- **Fixed for the run.** The sensors in each host's host setup (main doc §5.2) are subscribed during `load`, so step 0 already has them, and they hold until the run ends; there's no `unsubscribe` and no subscribing after step 0. A run's sensor set is therefore part of its host setups, pinned by the scenario, and a re-run, or later a host re-run against a recorded World (main doc §10.2), reproduces it with nothing extra to record. A model that needs a sensor only sometimes keeps it subscribed and ignores the samples it doesn't want. Changing the sensor set means editing the host setup and starting a new run, which is the normal iteration loop anyway (main doc §9.7).
- **Observing changes nothing.** Listening on a sensor key (the Workbench, a recorder) isn't a subscription and can start or stop at any time. A sample depends only on the world state, the sensor's own parameters and its own seed, derived from the host id and the sensor name, never from a counter or the order of subscriptions, so no observer and no other subscription can change what a host receives.
- **Delivery**: `lockstep` (the sample's sequence is in the step's range and the host's phase 2 waits for it; the default) or `best_effort` (outside the range, for a sensor the model can do without in a step). It's the subscribing host's choice. Observers such as the Workbench don't choose a delivery: they listen to what the host subscribed, and whether a view waits for its samples is the observer's own matter (main doc §9.2).
- **Rates**: `rate_hz` and a `phase_ns` offset. A model captures on the steps closest to its schedule.
- **Commit**: samples carry a stream sequence like scene messages ([02 §6.3](design/02-communication.md#63-scene-stream-sequencing-and-commit)). The World's phase-2 message to a host lists the sequence range of that host's samples for the step, so the host knows when its inputs are complete, and the World's `step_result` lists the range of every lockstep sensor key for the step, so the Workbench can wait for the samples it shows in 3D (main doc §9.2, row 38). A retried step republishes cached samples (as [02 §6.2](design/02-communication.md#62-rules) rule 2).

### 4.3 World services and privileged queries

Main doc §8 adds a few non-sensor queries the hosts need. They're plain request/reply, and they fall into **two groups**, because some are needed to drive at all and others give knowledge a real vehicle couldn't have:

| Group | Requests | Rule |
|---|---|---|
| **World services** | `ground` (height, normal and surface under the wheels), `route` (the route polyline with speed hints, main doc §7.3), `world_info` (frames, datum, class and material tables, §4.4), and later `map` | **Always available, not privileged.** A real vehicle has their equivalent: its tyres meet the road, it has navigation and maps, and the metadata says nothing about the scene. Logged like any request, but not flagged |
| **Privileged** | `world_geometry` and `tile` (the mesh itself, §4.4), `ideal_objects` (below) | **Allowed by default**, flagged `privileged` in the catalogue, and **marked** in the host panel and on the timeline at every step a model uses them, so a run's use of knowledge a real vehicle couldn't have is always visible. A host setup can switch each of them off for its host (`privileged: { ideal_objects: false, world_geometry: false }`, main doc §5.2), for example to check that a model really drives on its own perception; a switched-off request is refused with a diagnostic |

The `privileged` flag thereby keeps one meaning everywhere: a mark in the Workbench means the model used something a real car wouldn't have.

**`ideal_objects`: perfect perception on request.** The successor of today's ground-truth oracle ([05 §4](design/05-driver.md#4-built-in-perception-ground-truth-oracle)), and the only way to get objects from the World. It isn't a sensor: there's no subscription, mount or rate. A model asks when it wants objects, and the World answers from its own state, the **simulation truth**: the actors it placed and the other hosted vehicles' reported poses. The name drops "ground truth" because there's no recorded truth to compare with any more, only the simulation's own state. It's for developing a planner before perception exists, and for telling planner problems from perception problems by switching between it and the model's own perception (main doc §9.1).

| Request field | Meaning |
|---|---|
| `origin` | `vehicle` (the requesting host's vehicle, the default) or a pose in the run frame |
| `range` | Maximum distance from the origin, or unlimited |
| `classes` | A class filter on Avis's class table |
| `occlusion` | `mesh`: an object counts only if rays from the origin reach enough of its box (the minimum share is a parameter); or `none`. With `mesh`, the effective range is at most the active-set radius `R` (main doc §10.9), because only active tiles can occlude: the reply reports the effective range, with a diagnostic when the request asked for more, and a world setup can raise `R` for models that need far perception. `none` keeps an unlimited range |
| `frame` | `vehicle` (as a perception module would report, the default) or `run` |
| `noise` | Optional and seeded: position and yaw noise, random dropouts, a constant size bias per track |

The reply is an **object list**: per object `track_id`, class, box (centre, extent, yaw), velocity, acceleration, confidence (1 without noise), and whether it's a recorded actor, a stationary actor or a hosted vehicle; plus the step index and time the answer belongs to. The per-object fields are today's `avis_detected_object` ([05 §5.3](design/05-driver.md#53-c-interface-avis_pluginh-abridged)) plus the acceleration and the origin type.

- **Which state it answers from**: the latest composed state. During phase 2 of step `k` (`observe`, main doc §3.2) that's state `k` with every vehicle placed; during phase 1 (`advance`) it's state `k−1`, so a model never sees the others at `t_k` before reporting its own pose (§4.4).
- **Determinism**: the answer depends only on the state and the request. Noise is seeded from the host's seed, the step index and the request's index within the step, so the same model asking the same questions gets the same answers.
- **Inspection**: every request and its answer are published on the host's objects key inside the step's commit range (and would be part of a World–host boundary recording once that exists, main doc §10.2), so the Workbench shows exactly the objects the model got at step `k` (main doc §9.2).
- **Visibility groups** (main doc §9.6) apply: ghosts don't appear in each other's answers.
- **The exact world** is the same request with `occlusion: none` and no range limit: every actor, without limits (§4.4).

### 4.4 World information for driving models

Sensors give a model what a real vehicle could perceive. Some models need more: a model that computes its own motion, possibly with its own physics engine (main doc §7.4), needs the surface its wheels touch, the obstacles it might hit and how the other actors move; a planner under development may want the exact world to rule out perception as the cause of a problem. Avis has no physics engine (main doc §7.4), so it **hands the world over** instead, and the model does what it wants with it. `world_info` and `ground` are world services; `world_geometry`, `tile` and `ideal_objects` are privileged (§4.3).

| Query | Request | Reply | Changes during a run? |
|---|---|---|---|
| `world_info` | — | The world's description: name and provenance, frames ([world doc §3.4](idea-world.md#34-the-standard-in-one-table)): the run frame's anchor cell and WGS84 origin, the datum and epoch, the quadtree levels (anchor and leaf), the extent as a set of tile ids, the **semantic class table** (id → name, `ground` and `drivable` flags, the ground slope limit), the `ground` rule's `h_up` and `h_down` (main doc §14 row 22), the **surface material table** (class → default friction coefficient and rolling-resistance hint), absolute-accuracy figures per tile | No |
| `ground` | A batch of points in world coordinates, typically all wheels in one request per step (main doc §14 row 26); or a corridor, for its ground mesh | Per point: height, normal, semantic class, surface material and `drivable` flag of the first ground face below (drivable or not), or `no_ground`. For a corridor: tile handles as for `world_geometry`, but filtered to **ground faces only**; fetching those ground-only tiles is part of the world service, not privileged (§4.3) | No |
| `world_geometry` | A region (a circle around a point, or a corridor along a route or polyline, with a width), a class filter (`ground`, `drivable`, `obstacle`, `all`), an LOD, and the tile payloads the model already has (their keys: tile id, hash, filter, LOD) | A list of **tile handles**: `{tile_id, anchor_cell, hash, origin f64x3, bounds, key}` for tiles in the region that the model doesn't have yet, with the origin and bounds in the anchor cell's ENU frame, plus one `anchor_to_run` rigid transform (`f64`) per anchor cell involved. The mesh itself is fetched per handle (below). | No |
| `tile` (fetch by key) | A tile handle's key | A **tile payload** derived from the stored tile ([world doc §6.1](idea-world.md#61-packaging)): z up in the tile's anchor frame, content-addressed by the stored tile's hash plus filter and LOD, so the bytes are the same in every run: `positions f32x3[]` relative to the tile origin in its anchor frame, `indices u32[]`, per-face `class u8`, per-face `material u8`, per-face `filled` flag (hole fill, [world doc §4.2](idea-world.md#42-surface-reconstruction-what-solid-mesh-can-mean)), optional per-vertex normals; filtered by the class filter and LOD of the handle's request. **No textures**: colour is for rendered cameras (the World reads it from the asset pack) and the Workbench (asset references, [world doc §6.4](idea-world.md#64-the-workbench-and-the-world-mesh)); a texture flag could be appended later if a model ever needs one | No (content-addressed by hash) |
| `ideal_objects` (§4.3) | `occlusion: none`, a range or none, a class filter, `frame: run` | Every actor in range at the latest composed step: id, class, box (centre, extent, yaw), velocity, acceleration, origin type, and the other hosted vehicles' reported states | **Yes**, per step |

**How each part is delivered:**
- **Static world** (`world_info`, `ground`, `world_geometry`, `tile`): the answers depend only on the world asset pack and, for `world_info`'s run frame, on the loaded scenario; never on the step, so during a run they're **pure** and can be asked at any time, including during `advance` (phase 1, main doc §3.2), without affecting determinism. Tiles are content-addressed by their hash, so a host can cache them across runs and steps. Typical use: fetch the corridor along the route at load, then extend it as the vehicle moves.
- **Dynamic world** (`ideal_objects`): the answer depends on the step, so it isn't a free query. It answers from the latest composed state, and every request and answer is published inside the step's commit range (§4.3).
- **Order inside a step**: in phase 1 a model integrates its motion over `(t_{k−1}, t_k]` using the static world and the objects it got in phase 2 of step `k−1` (or asks for in phase 1, which answers from state `k−1`). It never sees actors at `t_k` before reporting its own pose at `t_k`, which keeps the two-phase step causal.
- **Size**: a tile is typically 0.5 to 5 MB depending on LOD and filter, above the 1 MiB request/reply limit ([02 §4](design/02-communication.md#4-message-framing)). Tile fetches use a **bulk reply class** (up to the 32 MiB stream limit), or the tile is published once on its key and fetched with a Zenoh `get` on it; with shared memory (§6.3) co-located hosts map it without a copy.
- **Coordinates**: poses and query answers are in the run frame. Tiles stay in their anchor frame so they can be cached across runs; the host applies the `anchor_to_run` transform (or uses `avis::geo` to derive it from the anchor cell id). `world_info` carries what's needed to convert to WGS84.

What it doesn't do: no contact resolution, no tyre or suspension model, no physics stepping. If a model's own engine wants to resolve a collision with an obstacle, it does so in its own copy of the geometry and reports the resulting pose; the World still only **reports** contacts (main doc §8.1).

---

## 5. Payload sizes

The transport choice hinges on these. The sizes use KITTI-360's sensors as a yardstick for mesh-based sensors of the same resolution; the same numbers apply to recorded frames for the `recorded_trajectory` model.

| Stream | Per sample | At its rate |
|---|---|---|
| Perspective camera, 1408 × 376 RGB8, raw | ≈ 1.6 MB | ≈ 16 MB/s at 10 Hz |
| Same, PNG or JPEG encoded | Content-dependent; typically well under the raw size | Several MB/s |
| Two perspective cameras, raw | — | ≈ 32 MB/s |
| Fisheye, 1400 × 1400 RGB8, raw | ≈ 5.9 MB | ≈ 59 MB/s at 10 Hz |
| HDL-64E-class sweep, `quantized16` + intensity ([02 §5.8.6](design/02-communication.md#586-lidar_sweep)) | ≈ 0.85 MB | ≈ 8.5 MB/s |
| Same, `float32` xyz + intensity | ≈ 1.9 MB | ≈ 19 MB/s |
| GNSS/IMU sample; `ideal_objects` reply | < 10 KB | negligible |

A gigabit LAN carries roughly 110 MB/s. All default sensors fit with raw images; adding both fisheyes raw doesn't. On one machine, copying 30 to 90 MB/s through a network stack is affordable but wasteful, and it adds latency to every step. Two practical consequences, whatever the transport:

- **Images: lossless unless asked otherwise.** Whatever the World chooses on its own must give the **same pixels everywhere**; otherwise a model's inputs, and so the run, would depend on whether World and host share a machine. The rule:
  - **Same machine** (shared memory, §6.3): rendered frames go **raw**.
  - **Across a LAN**: rendered frames go **losslessly compressed** with a fast image codec, QOI-class (`encoding: qoi`). PNG is lossless too but costs tens of milliseconds per frame at these sizes, inside the lockstep path; a QOI-class codec takes a few. QOI's format fits on one page, so it can be implemented in Avis or vendored as a single header, with no further dependency. It covers `rgb8` and `rgba8`; `gray8`, `depth_f32` and `label_u16` go raw until they become a bandwidth problem.
  - **Recorded frames** (the `recorded_trajectory` model) are forwarded as stored, PNG bytes without decoding (A-14), on either path: lossless already, and no work for the World.
  - **JPEG only on request**: a client that sets `encoding: jpeg` gets lossy frames, and the sample header says so. That choice is the client's, in its host setup, so it's reproducible like any other parameter.
  - **Hashes** (`--record-hashes`, main doc §10.2) are taken over the decoded pixels, never over the encoded bytes, so raw and QOI deliveries of the same frame hash the same.
- The **1 MiB request/reply limit and 32 MiB stream limit** ([02 §4](design/02-communication.md#4-message-framing)) need a new class for sensor samples: one raw fisheye frame is 5.9 MB, fine for 32 MiB, but sample messages should never travel as query replies.

---

## 6. Transport options

### 6.1 Candidates

| | A. Zenoh (queryables + pub/sub) | A+. Zenoh with shared memory | B. gRPC | C. Other middleware (eCAL, iceoryx2, DDS / ROS 2) | D. Raw shared memory + Zenoh control |
|---|---|---|---|---|---|
| **Fit with the current design** | **Native**: [02](design/02-communication.md) is Zenoh, A-05, D-39; `avis::network` is already specified ([02 §1](design/02-communication.md#1-library-component-avisnetwork), task 13) | Same API; SHM is a buffer-provider option on publishers | A second stack next to Zenoh, or a replacement for it | A second stack or a replacement | Zenoh unchanged, plus a custom side channel |
| **Discovery** | Scouting, liveliness (used today) | Same | None built in: configure endpoints | eCAL, DDS: built in. iceoryx2: local only | Zenoh's |
| **Pub/sub, fan-out to several observers** | Yes | Yes | No native pub/sub; server-streaming RPC per subscriber | Yes | Custom |
| **Request/reply** | Queries (timeouts and correlation, used today) | Same | **Best in class**: typed RPC, deadlines, streaming | eCAL services, DDS RPC (weak), iceoryx2 request-response | Zenoh's |
| **Schema / IDL** | None: Avis framing + `serializer` ([02 §4](design/02-communication.md#4-message-framing)) | Same | Protobuf: generated code, schema evolution rules, many languages | eCAL: protobuf (optional); DDS: IDL | None |
| **Large payloads, same machine** | Copied through the loopback stack; fragmented | **Zero copy** to local subscribers; falls back to the network for remote ones | Copied, serialised, HTTP/2 framed; default 4 MB receive limit (configurable) | eCAL and iceoryx2: zero-copy SHM; DDS: vendor-dependent | **Zero copy**, fastest |
| **Large payloads, LAN** | Good (fragmentation, reliable/blocking as today) | Same as A | Good | eCAL: UDP multicast; DDS: good; iceoryx2: not across machines | Not possible: needs the Zenoh path anyway |
| **Lockstep / blocking congestion control** | Reliable + block (used today, [02 §3](design/02-communication.md#3-key-expressions)) | Same | HTTP/2 flow control | Varies | Custom |
| **Python clients** (main doc §11 C) | zenoh-python | zenoh-python (SHM support to check) | Excellent | eCAL: yes; ROS 2: yes; iceoryx2: yes | Hard |
| **Windows / MSVC build cost** | Prebuilt zenoh-c + header-only zenoh-cpp (00 §6) | Needs a zenoh-c build with the shared-memory (and possibly unstable-API) features enabled: **to verify** whether the prebuilt Windows release includes them | Heavy: protobuf, abseil, gRPC (vcpkg or a long CMake build) | eCAL: Windows-native installer; iceoryx2: Rust core with C/C++ bindings; DDS/ROS 2: heavy | None extra |
| **Crash safety** | Process-isolated | Shared segments outlive a crashed publisher; Zenoh manages them | Process-isolated | eCAL/iceoryx2 handle it | **You** handle stale segments and half-written buffers |
| **Ecosystem pull** | Robotics (ROS 2 has a Zenoh RMW) | Same | Cloud services, CARLA-like simulators use RPC (CARLA uses its own msgpack RPC) | eCAL: automotive tooling and recording (eCAL has a recorder and player); ROS 2: huge | — |

### 6.2 Trade-offs in short

- **A (plain Zenoh)** costs nothing new and keeps one transport, discovery, liveliness and the inactivity rule exactly as designed. Its weaknesses are copies on one machine and the lack of an IDL: every message is hand-written in `serializer` style, which is fine for Avis-to-Avis, and every contract is Avis-to-Avis now (main doc §11). Third-party hosts would have to re-implement the framing, but they aren't planned.
- **A+ (Zenoh + SHM)** fixes the copy problem without changing the programming model: a publisher allocates the sample in a shared-memory buffer, local subscribers map it, remote ones get it over the network. The risk is build and maturity: the shared-memory API sits behind feature flags in zenoh-c 1.x and may need a source build (which brings a Rust toolchain back, which A-05 avoided). Verify before committing.
- **B (gRPC)** gives the best RPC and an IDL that third parties can generate clients from, and it's the most familiar shape for "query a simulator". But it has no discovery and no fan-out, so the Workbench and recorders need their own streams, and the lockstep publisher-with-blocking model of [02 §3](design/02-communication.md#3-key-expressions) has to be rebuilt on HTTP/2 streams. Running it **next to** Zenoh means two transports, two timeout models and two failure paths in one step. Replacing Zenoh undoes D-39.
- **C (eCAL / iceoryx2 / DDS)**: eCAL is the strongest alternative on Windows for this exact workload (SHM on one host, UDP across hosts, a recorder built in, automotive heritage). iceoryx2 is the leanest zero-copy local IPC but doesn't cross machines. DDS/ROS 2 brings an ecosystem at a large build and configuration cost. Any of them would mean revisiting 02 and A-05 wholesale.
- **D (raw shared memory)** is fastest on one machine but only on one machine, and it pushes lifetime, synchronisation and crash recovery into Avis code. It's what A+ gives you, without the maintenance.
- **An IDL on top of Zenoh** is a separate, orthogonal choice: Zenoh carries opaque bytes ([02 §2](design/02-communication.md#2-zenoh-topology-and-discovery)), so the payload could be FlatBuffers or Cap'n Proto (zero-copy readable, schema evolution, code generation for C++, Python, Rust) instead of the custom serializer. It would matter only if own-process models in other languages became a goal (§6.3, point 3).

### 6.3 Recommendation

**Decided** ([main doc §14](idea-driver-elaborated.md#14-decisions) rows 18 and 35):

1. **Keep Zenoh** (A) for everything: discovery, control queries, subscriptions as key expressions, samples as pub/sub. It reuses all of [02](design/02-communication.md) and task 13.
2. **Add Zenoh shared memory** (A+) for sensor samples when World and host share a machine, behind a configuration switch, so the same code runs over the LAN without it. The design is written for plain Zenoh: shared memory is only a buffer option on publishers, so the API, the messages and the code paths are the same with the switch on or off. **The Windows zenoh-c build is verified before the World is built** (main doc §13, M6), not before the design: a spike publishes a 6 MB buffer through SHM between two processes, measures it, and checks whether the prebuilt release includes the feature. If it doesn't hold up, the switch stays off, since the LAN path must work regardless.
3. **Stay with the custom serializer** for every contract, the World–host one included: all three applications are Avis's own, since driving models are built into the Driver Host (main doc §11). An IDL (FlatBuffers is the natural candidate) is considered only if own-process models in other languages become a goal; then the World–host contract, and only that one, would move to it.
4. Revisit **eCAL** only if Zenoh SHM turns out unworkable on Windows, since it's the one alternative that covers both the local zero-copy and the LAN cases.

---

## 7. Message sketch (Zenoh, the chosen transport)

Names follow [02 §3](design/02-communication.md#3-key-expressions) style. Framing is [02 §4](design/02-communication.md#4-message-framing).

| Key expression | Pattern | Message |
|---|---|---|
| `avis/world/{world_id}/rpc/describe` | queryable | `world_describe_reply`: identity, the worlds it can serve with their extents (the successor of the data catalogue of [02 §5.2](design/02-communication.md#52-describe)), the datum, `sensor_models[]` (§2.2), the world services and privileged requests offered (§4.3), API version. Nothing that depends on a run: the run frame comes with `load` (main doc §10.9) |
| `avis/{session}/world/{world_id}/rpc/subscribe` | queryable, during `load` only | `subscribe_request {host_id, sensors[]}` → `{sensor_id, key, effective_parameters, calibration, diagnostics}[]`; refused once step 0 has run |
| `avis/{session}/world/{world_id}/rpc/register_vehicle` | queryable, during `load` only | `{host_id, contact_mesh, display_model?}` → `{entity_id, diagnostics}`: the host's vehicle shape for contacts, lidar and occlusion, and optionally its look for cameras (main doc §8.1); sent before `subscribe`, refused once step 0 has run |
| `avis/{session}/world/{world_id}/rpc/capture` | queryable, Workbench and tools only | One-shot, read-only against the committed step (§4.1 C); refused for hosts; large results returned as a key to fetch, not in the reply |
| `avis/{session}/world/{world_id}/rpc/ground`, `…/rpc/route` | queryable | World services (§4.3) |
| `avis/{session}/world/{world_id}/rpc/ideal_objects` | queryable | Privileged (§4.3) |
| `avis/{session}/world/{world_id}/objects/{host_id}` | pub/sub, reliable | Each `ideal_objects` request and answer of that host, inside the step's commit range, for the Workbench and recorders (§4.3) |
| `avis/{session}/world/{world_id}/rpc/world_info`, `…/rpc/world_geometry` | queryable | World information (§4.4): `world_info` is a world service, `world_geometry` is privileged and returns tile handles, not meshes |
| `avis/world/{world_id}/tile/{tile_id}/{lod}/{hash}/{filter}` | queryable, bulk reply class | One tile payload (§4.4). Session-independent, since tiles don't change between runs. Privileged, except with the `ground` filter: ground-only payloads are part of the `ground` world service (§4.3) |
| `avis/world/{world_id}/asset/{tile_id}/{lod}/{hash}` | queryable, bulk reply class, Workbench only | A stored tile in its rendering form (glTF with its textures) for the Workbench's tile cache ([world doc §6.4](idea-world.md#64-the-workbench-and-the-world-mesh)). Session-independent; never served to hosts, which get tile payloads |
| `avis/{session}/world/{world_id}/sensor/{host_id}/{sensor_id}` | pub/sub, reliable, block (lockstep) or best effort | `sensor_sample`: common header (§2.1) + kind payload |

A subscription request entry. A host setup's sensor entry has the same fields; omitted fields take the defaults below:

| Field | Type | Notes |
|---|---|---|
| `name` | string | The host's name for it, unique per host (e.g. `front_left`); required |
| `kind` | enum | `camera`, `lidar`, `gnss_imu`; required |
| `model` | string | From the catalogue; required |
| `pose_binding` | enum | `vehicle` or `world` (§3); default `vehicle` |
| `mount` | `pose` | Relative to the binding target; default identity (the vehicle's rear-axle origin, or the world pose itself) |
| `rate_hz`, `phase_ns` | f32, i64 | Capture schedule; default the sensor model's own rate, and `phase_ns: 0` |
| `kind_parameters` | per-kind struct | §2.3, all optional, with the defaults given there |
| `parameters` | YAML text | Validated by the model's schema; defaults from the schema |
| `delivery` | enum | `lockstep`, `best_effort`; default `lockstep` (§4.2) |

---

## 8. Open points

None left. The points discussed here are decided and recorded in [main doc §14](idea-driver-elaborated.md#14-decisions), rows 29 to 37; later reviews added rows 38 (sensor ranges in `step_result`), 42 (`capture`), 43 (`register_vehicle`, `see_own_vehicle`), 44 (`describe`), 45 (occlusion range) and 46 (`max_distance`).
