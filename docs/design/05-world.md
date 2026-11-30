# 05 — World Application

> The World is the **owner of the simulation**: a headless process that holds the world state (the mesh world, every actor on it, the hosted vehicles' reported poses) and advances it one fixed step each time the Workbench pulses it, driving its hosts through the two lockstep phases. It replaces the iteration-1 Driver together with the Driver Host ([05a](05a-driver-host.md)). Sources: [`idea-driver-elaborated.md`](../idea-driver-elaborated.md) §2.2, §7, §8, §10.9; [`idea-world.md`](../idea-world.md) §6; decisions D-201, D-210, D-212, D-220 to D-225, D-243 to D-246, D-261, D-262 ([99](99-decisions-and-open-questions.md)).

## Code placement

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| World application (service, step executor, host coordinator) | `avis::world` | `AVIS_WORLD` | `apps/world/` |
| World store (tiles, residency, active set, far ring) | `avis::world` | `AVIS_WORLD` | `apps/world/world_store.*` |
| CPU two-level BVH (`ground`, contacts, occlusion) | `avis::world::geometry` | `AVIS_WORLD` | `apps/world/geometry/` |
| Actors, routes, spawns | `avis::world` | `AVIS_WORLD` | `apps/world/actors.*`, `apps/world/routes.*` |
| Contacts | `avis::world` | `AVIS_WORLD` | `apps/world/contacts.*` |
| Sensor model interface and built-in models | `avis::world::sensors` | `AVIS_WORLD` | `apps/world/sensors/` |
| Request handlers (world services, privileged requests, `capture`) | `avis::world` | `AVIS_WORLD` | `apps/world/requests/` |
| World state and scene publisher | `avis::world` | `AVIS_WORLD` | `apps/world/world_state.*`, `apps/world/scene_publisher.*` |
| World asset pack reader, `avis::geo` | `avis::world_asset`, `avis::geo` | `AVIS_LIB` | [04a](04a-mesh-world.md) |
| Ray tracing in the RHI | `avis::rhi` | `AVIS_LIB` | [19](19-rhi-ray-tracing.md) |
| Command line, the configuration's common sections, crash handler, stop signal (shared with the Driver Host) | `avis::application` | `AVIS_APPLICATION` | `apps/shared/application/` |
| Shader loading (lidar shaders, the renderer's copy) | `avis::shader_loading` | `AVIS_SHADER_LOADING` | [12 §10](12-workbench.md#10-shader-loading) |

The executable is `world` (`avis_world.exe`).

## 1. Purpose

On each pulse `step k` the World:

1. advances the world-owned **actors** to `t_k` (§6.1);
2. sends **`advance k`** to every bound host and collects their vehicle states at `t_k` ([02a §3.2](02a-world-host-protocol.md#32-advance));
3. **places** the vehicles, validates them, checks **contacts** and the drivable area, and composes **state `k`** (§7);
4. produces the **sensor samples** the hosts subscribed to, at their vehicles' poses (§8);
5. sends **`observe k`** to every host with its sample ranges and contacts, and waits for their replies ([02a §3.3](02a-world-host-protocol.md#33-observe));
6. diffs its world state and publishes the **World's scene stream** ([02 §6](02-communication.md#6-scene-stream));
7. replies with one `step_result` that covers itself and every host ([02 §5.6](02-communication.md#56-step)).

Between the phases and during them it answers the hosts' world services and privileged requests ([02a §6](02a-world-host-protocol.md#6-world-services-and-privileged-requests)). It **never integrates or moves** a hosted vehicle: it stores the reported pose and uses it for sensors and contacts. Contacts are reported, never resolved.

It's headless and starts as a console application, locally or on a server, but it **needs a GPU**: lidar is ray traced and cameras are rasterised (§8). It reads world asset packs; it reads sequence packs only for recorded frames (§8.4, §8.5), finding a drive's pack under its dataset roots by the recording id in the world's manifest ([04a §6.2](04a-mesh-world.md#62-index-and-manifest)).

## 2. Process structure

```
apps/world/
  main.cpp                    # CLI, configuration, avis::runtime, run loop
  world_root.{h,cpp}          # composition root: creates the RHI, its views and every component (§2.2)
  world_service.{h,cpp}       # Zenoh queryables, state machine (02 §7.1)
  step_executor.{h,cpp}       # the deterministic step pipeline (§3)
  host_coordinator.{h,cpp}    # advance/observe to every host, retries, host timeouts (02a §3)
  world_store.{h,cpp}         # world asset pack, tile residency, active set, far ring (§5)
  geometry/                   # CPU two-level BVH, ground rule, contact tests (§5.3, §7)
  actors.{h,cpp} routes.{h,cpp}
  contacts.{h,cpp}
  sensors/                    # sensor_model interface; raycast_mesh, ideal_gnss_imu, rasterized_camera, recorded_frames
  requests/                   # world_info, ground, route, world_geometry, tile, ideal_objects, capture, asset
  world_state.{h,cpp}         # entities per step (§9)
  scene_publisher.{h,cpp}     # diff → scene stream, stream sequence, retry cache
  step_faults.{h,cpp}         # which status a failure ends its step with (§11)
  record_hashes.{h,cpp}       # --record-hashes (§13)
apps/shared/application/
  hash_file.{h,cpp}           # the hash file's form, shared with the Driver Host (§13)
  diagnostics_publisher.{h,cpp} # logs and telemetry, shared with the Driver Host (§14)
```

### 2.1 Threads

| Thread | Role |
|---|---|
| Main | Startup and shutdown, waits for the stop signal |
| Zenoh threads | Receive queries and samples, forward them to the service queue or the request handlers |
| Service thread (pool, long-running) | State machine, control replies, `world_status` heartbeat every 500 ms while loading or stepping ([02 §5.11](02-communication.md#511-world_status-pubsub-best-effort)) |
| Step executor (pool, long-running) | Runs exactly one step at a time (§3). Sensor dispatch and contact checks happen here. |
| Diagnostics (pool, long-running) | Publishes the logs and the telemetry (§14) |
| Request threads (pool, long-running, 2 by default) | Answer world services and privileged requests from the latest composed state (§3.1); static requests run in parallel, `ideal_objects` serialised per host in request-index order |
| GPU completion thread (pool, long-running) | `graphics::gpu_completion_thread`: drives the RHI's completions for headless use ([09 §5.2](09-rhi.md#52-driving-completions)) |
| IO threads (pool, long-running) | Async tile reads for prefetch ([07](07-io-layer.md)) |
| Parallel workers (runtime's `exec::static_thread_pool`) | BVH builds, acceleration-structure inputs, QOI encoding, per-host fan-out ([15](15-parallel-scheduler.md)) |

All threads except Main and Zenoh's are long-running threads on the default thread pool ([06](06-thread-pool.md)). Shutdown stops them in the order service → diagnostics → request threads → step executor → IO threads (the handlers read the executor's run, and a capture waits for its thread), then waits for the GPU to go idle and stops the GPU completion thread last, in line with the reverse-order rule of [01 §8](01-system-architecture.md#8-startup-and-shutdown).

### 2.2 Components and dependencies

The World is a composition of small components, each with one reason to change, wired together by one composition root, `world_root` (the counterpart of the Workbench's `workbench_root`). Components depend on **interfaces they own or that sit below them**, never on Zenoh, the RHI device or each other's internals; only `world_root` knows the concrete types.

```mermaid
flowchart TB
    root["world_root<br/>(composition)"] -.creates.-> service
    service["world_service<br/>state machine"] --> executor["step_executor<br/>orders the pipeline"]
    executor --> hosts["host_channel (interface)<br/>advance, observe"]
    executor --> actors["actor_track_player"]
    executor --> contacts["contact_checker"]
    executor --> sensors["sensor_model (interface)<br/>× registry"]
    executor --> publisher["scene_publisher"]
    publisher --> sink["scene_sink (interface)"]
    contacts --> rays["ray_caster (interface)"]
    sensors --> tiles["tile_source (interface)"]
    requests["request_dispatcher"] --> handlers["request_handler (interface)<br/>× registry"]
    handlers --> rays
    handlers --> state["composed_state_view (read-only)"]
    rays --> store["world_store<br/>implements tile_source, tile_residency"]
    hosts -.implemented by.-> zhost["zenoh_host_channel / fake_host_channel"]
    sink -.implemented by.-> zsink["zenoh_scene_sink / recording_scene_sink"]
```

| Interface | Responsibility | Implementations | Principle |
|---|---|---|---|
| `host_channel` | `advance(k)`, `observe(k, ranges, contacts)` for one host, completing through a callback (a virtual function can't return an unnamed sender, D-66); retries and timeouts live behind it | `zenoh_host_channel`; `fake_host_channel` for tests | The step executor depends on an abstraction, so it's tested without processes or a network (dependency inversion) |
| `sensor_model` | Declares its world-content needs and tile radius; produces one sample for a pose and a composed state; may contribute GPU work to the step's submission | `raycast_mesh`, `ideal_gnss_imu`, `rasterized_camera`, `recorded_frames` | New models are added by registering them in `sensor_model_registry`, without touching the executor or the protocol (open/closed). Every model passes the same conformance tests (substitutability). |
| `request_handler` | One request kind (`ground`, `route`, `world_info`, `world_geometry`, `tile`, `ideal_objects`, `capture` and its payloads, `asset`), from a frame or a key to the reply's frame | One class each, put together in `world_requests`; the `request_dispatcher` runs them and `request_server` declares their queryables | One class per request (single responsibility); a new request is a new handler (open/closed) |
| `privilege_gate` | Refuses switched-off privileged requests and emits `privileged_use` markers | A decorator around the privileged handlers | The privilege policy is in one place, not in every handler |
| `ray_caster` | `cast(rays, filter) → hits` and `overlap(mesh, filter)` on the CPU BVH, with the fixed tie-break | `bvh_ray_caster` | `ground`, contacts and occlusion share one narrow interface (interface segregation) |
| `tile_source` / `tile_residency` | Read access to tiles, loading a missing one for a read (`ground` outside the active set) / making the active set and far ring resident | Both implemented by `world_store`; consumers get only `tile_source` | Readers can't change the active set or far ring (interface segregation) |
| `composed_state_view` (the type is `composed_state`, always behind a pointer to const) | Immutable state `k−1` or `k` (§3.1) | A `composed_state` snapshot per step, shared as `shared_ptr<const composed_state>` and swapped atomically | Request threads read without locks and can't mutate the simulation |
| `run_access` | What a request sees of the run: an immutable `run_view` (the loaded run, the registrations, `R`), the latest composed state, and one-shot captures | `step_executor`; fakes for tests | A handler keeps what it answers from, past an unload, without locks |
| `request_journal` | What the requests add to a step: `privileged_use` markers and `ideal_objects` records, taken when the step's stream is published | One class, the step executor's | Both lie in the step's range, in host and request order |
| `capture_stage` | One capture against the committed state ([02a §9](02a-world-host-protocol.md#9-capture)) | `sensor_capturer` (`sensors/`) | Shares the sensor stage's GPU scene; runs on the step executor's thread, between two stages |
| `scene_sink` | Publish a scene stream message with its sequence, or an `ideal_objects` record; its sibling `sample_sink` publishes a lockstep sample on its sensor key | `zenoh_scene_sink`, `sample_publisher` (`sensors/`); `recording_scene_sink` for tests and, later, saved runs | The publisher doesn't know the transport |
| `step_wiring` | Makes what a run's steps call, once per run at step 0: a `host_channel` per host, the sinks, the `contact_stage` (§7) and the `sensor_stage` (§8) | `world_root`'s Zenoh wiring; `fake_step_wiring` for tests | The executor creates nothing concrete (abstract factory); a stage the wiring doesn't give is none (no contacts, no samples) |

The same rule holds inside: the step executor contains no sensor, contact or protocol logic; it calls the components in the order of §3 and nothing else. GPU components take only the RHI views they use ([09 §4.3](09-rhi.md#43-subsystem-views)): the acceleration scene takes `resources`, `command_lists`, `queue<compute>`, `ray_tracing` and, to wait for its submissions, `synchronization` ([19](19-rhi-ray-tracing.md)).

## 3. Step pipeline

```mermaid
flowchart LR
    pulse["step k"] --> actors["1. Actors to t_k"]
    actors --> adv["2. advance k → every host"]
    adv --> place["3. Validate, place,<br/>contacts, state k"]
    place --> sense["4. Samples at t_k"]
    sense --> obs["5. observe k → every host"]
    obs --> pub["6. World scene stream"]
    pub --> result["7. step_result k"]
```

- **Ordering.** Host replies are processed in **host-index order**, never arrival order; everything that iterates hosts, actors or tiles iterates in id order.
- **Prefetch.** Before each step, step 0 included, the step executor asks the world store to ensure the active set for each vehicle's current pose (§5.2); if an active tile isn't resident, the step waits for it (`phase = loading` in the heartbeat). Results never depend on load timing.
- **Sensors** are dispatched once all vehicles are placed: GPU lidar and camera work for every host is recorded into one submission per step and waited on before `observe`; `ideal_gnss_imu` runs on the CPU. Lockstep samples are published before `observe k` is sent.
- **Retry cache.** The executor keeps the last step's `step_result`, its scene stream messages and its lockstep samples, for the idempotent retry of [02 §7.2](02-communication.md#72-rules) rule 2. A retry re-publishes them byte for byte (their sequences are in their frames) and re-sends `observe k` with the same requests, so each host re-publishes its own stream from its cache ([02a §3.5](02a-world-host-protocol.md#35-retries-and-caches)); no component runs again. Resuming a pending `observe` publishes its samples again too, since the host may be silent because one didn't reach it.
- **Asynchronous stages.** The pipeline runs on the step executor's thread one stage at a time; a stage that waits (the active set, a host phase) ends there, and its completion posts the next stage to the thread. The thread never blocks on a host, so the host channels' inactivity checks run on it too.

### 3.1 Which state answers a request
The World keeps two composed states: `k−1` (committed) and `k` (being composed). During phase 1 of step `k` requests answer from `k−1`; once state `k` is composed (after step 3), from `k`. An `ideal_objects` request must name the step in progress, and its answer is given only while that step can still publish it. Before step 0's state there's none to answer from (`failed`). A `capture` uses the last **committed** step's state, so during step `k` it's `k−1`. Static requests don't depend on either ([02a §7.3](02a-world-host-protocol.md#73-static-and-dynamic)).

## 4. Loading a run

On `load` ([02 §5.5](02-communication.md#55-load-world)) the World:

1. parses and validates the world setup ([04 §2.3](04-scenario-and-dataset.md#23-world-setup)) and checks its pinned manifest hash against the pack on disk;
2. checks the GPU: the RHI's required features plus DXR 1.1 ([19 §2](19-rhi-ray-tracing.md#2-feature-check)); without them it refuses **every** load with `gpu_unsupported`, since the sensors aren't known yet and runs are expected to use lidar or cameras (A-87);
3. builds the **run frame** from the anchor cell of the first spawn, or the cell the setup names ([04a §2.3](04a-mesh-world.md#23-run-frame)); a first spawn given in the run frame (a pose, or a drawn route) can't place the frame, so the world's first anchor cell does;
4. loads the actors and routes the setup keeps, and the tiles under the spawns, enough for the `ground` rule;
5. resolves spawns into initial states (§6.2) and assigns entity ids to the hosted vehicles;
6. replies and enters `waiting_for_hosts`; hosts then register their vehicles and subscribe ([02a §3.1](02a-world-host-protocol.md#31-load-sequence)). On `register_vehicle` it builds the vehicle's contact-mesh BVH (its acceleration structure comes with the first traced step, §5.4) and checks the display model's bounds against the contact mesh (§7.1). Registration is open in `waiting_for_hosts` only, so it closes once every host has subscribed, before step 0;
7. once every host has subscribed, computes `R` and `R_far` from the subscriptions (§5.2), enters `run`, and loads the first active sets and far rings with their CPU BVHs; their acceleration structures are built in the first step that traces them (§5.4). Step 0 waits for them like any step that waits for an active tile (§3).

A load can take long; the heartbeat reports `phase = loading`. A restart (`load` while a run is loaded) keeps resident tiles of the same world.

## 5. The world in memory

### 5.1 Tiles and residency
The world store reads the pack index once per world, then loads tiles on demand: glTF parse, y-up to z-up, anchor-to-run transform into `f32` run-frame vertices ([04a §2.4](04a-mesh-world.md#24-precision)), border welding, and the per-face attributes. A tile is welded against the borders of every neighbour the world has, as loaded, not only the resident ones: a neighbour that isn't resident is loaded for its borders, which the store keeps, so a tile's vertices never depend on load order or on what was prefetched (§3). Each resident tile has a CPU BVH and, when a sensor needs it, a bottom-level acceleration structure. Eviction is least recently used over tiles outside every active set and far ring, within `world_store.memory_budget`.

### 5.2 Active set and far ring
One deterministic rule decides which tiles take part in a step (D-221):

- **Active set**: every tile within radius `R` of each hosted vehicle and of each `world`-bound sensor. `R` is the maximum range of the subscribed sensors (lidar ranges, camera `max_distance` capped at `R_active_max`, 200 m) plus a 25 m margin, or larger when the world setup sets `active_radius`. Only active tiles, at **full detail**, take part in lidar rays, contacts and `ideal_objects` occlusion; tiles outside it are ignored even if resident. `R` and `R_far` are fixed once every host has subscribed (§4). `ground` is the exception: it answers from the whole world (§5.3, A-88). A world small enough to lie within `R` everywhere is loaded whole.
- **Far ring** (cameras only, D-246): tiles between `R` and `R_far` load at a coarse LOD by distance: level 18 out to 500 m, level 17 beyond. `R_far` is the largest `max_distance` of the subscribed cameras (default 500 m). Only camera rendering uses it; beyond `R_far` the backdrop shows ([04a §8](04a-mesh-world.md#8-appearance)).
- **Prefetch** loads tiles ahead in the background, around each vehicle's pose extrapolated by its velocity over `prefetch_horizon` (default 2 s). A step waits only if an active or far-ring tile isn't resident yet.

### 5.3 CPU BVH
Avis's own **two-level BVH** (D-220), no dependency: a BVH per tile (SAH build, fixed traversal order) and a top level over the active tiles, the actor boxes and the hosted vehicles' contact meshes, rebuilt each step for moving entries. **Tie-break** for hits at equal distance: lowest tile id, then lowest triangle index (and for entities, lowest entity id; a tile wins over an entity), so `ground`, contacts and occlusion are fully deterministic. Queries filter by face flags (ground, drivable, obstacle) and by visibility group.

`ground` isn't limited to the active set: a point outside it is answered from its tile's BVH, and a tile that isn't resident is loaded for the request (the request waits), so the answer never depends on where the vehicles are ([02a §7.3](02a-world-host-protocol.md#73-static-and-dynamic)).

### 5.4 GPU acceleration structures
Bottom-level structures per resident tile (built once at load), per actor box shape and per contact mesh; a top-level structure rebuilt each step from the active tiles, the actors at `t_k` and the placed vehicles, with **instance masks** (A-92): bit 0 for the static tiles and the actors, bits 1–7 one per hosted vehicle by host index. A sensor's ray mask is bit 0, plus the bits of the vehicles in its visibility group, minus its own vehicle's unless `see_own_vehicle` is set (§8.1). With more than seven hosts, vehicles share bits and are marked non-opaque, and the lidar shader traces without `RAY_FLAG_CULL_NON_OPAQUE` and rejects candidates by instance id. Building and tracing use the RHI's ray-tracing support ([19](19-rhi-ray-tracing.md)).

- **Shapes.** A bottom-level structure and its faces' attributes (class, reflectivity, normal) are one immutable *shape*. Shapes are built and compacted when a traced step first needs them, in submissions of their own before the step's: a tile's when it's first active in a step with a lidar capture, an actor box's (one per extent) when an actor of that size first appears, a contact mesh's at the first traced step. So a run without lidars builds none, and a step that reaches new tiles takes longer. Only compacted structures are traced.
- **Lifetime.** Tile shapes outlive the run: a shape is kept while the world store (or a composed state) holds its tile, so a restart on the same world builds nothing again. They aren't counted in `world_store.memory_budget`. Boxes and contact meshes are the run's.
- **Attributes.** Each shape has its own attribute buffer rather than a share of one for all active tiles, so nothing is repacked when the active set changes. An instance record, by instance id, names that buffer and, for an actor or a vehicle, the class and reflectivity of every face; a vehicle's also has its host index and group, which the shader needs beyond seven hosts. A hosted vehicle has the class `car`.
- **Instance ids** number the step's instances in their build order: tiles by tile id, actors by entity id, vehicles by host index.

## 6. Actors, routes, spawns and run length

### 6.1 Actors
- **Recorded actors** move along their tracks: position interpolated linearly, orientation with slerp, at `t_k`; never snapped to the mesh (D-225). They exist from their first to their last track sample and disappear after it. They don't react to hosted vehicles.
- **Stationary actors**, as the pack marks them (its builder's rule: under 1 m of travel, [04b §5](04b-world-conversion.md)), keep their one recorded pose. The world setup keeps them (default), leaves them out, or replaces them ([04 §2.3](04-scenario-and-dataset.md#23-world-setup)).
- **Added actors** (the world setup's) are stationary boxes standing upright at their yaw. Their pose is the box's bottom centre, as a spawn's is the vehicle's ground point; without a height they stand on the topmost ground, and with one the `ground` rule below gives their height offset.
- Each actor is an entity of category `actor` under the World's `actors` group ([02 §6.2](02-communication.md#62-entity_update)) with a box display and its class; the measured height offset is an inspector property (`actor.height_offset`).

### 6.2 Routes and spawns
- **Routes** are polylines from the pack (or the setup), served by the `route` world service and published as `route` geometry entities. `recorded_drive` also keeps the recorded drive's timing, which `route` returns on request for the `recorded_trajectory` model ([02a §6.2](02a-world-host-protocol.md#62-world-services)).
- **Spawns** are either a run-frame pose on the drivable surface or a distance along a route (`at: 20m`); a distance is resolved to the route point, oriented along the route, with the height and normal from the `ground` rule. The initial state has zero velocity unless the spawn gives a speed.

### 6.3 Visibility groups
Each host belongs to a visibility group (scenario, default `shared`). Hosts in the same group see each other's vehicles in their sensors and `ideal_objects`, and contact each other; across groups they're **ghosts** that don't. Actors and the static world are seen by every group. This iteration runs one host; the groups are part of the protocol so a second host needs no redesign.

### 6.4 Run length
`step_count` comes from the scenario's duration, by default the recorded time window: from the first to the last recorded actor sample, or the world setup's `frames` window ([04 §2.3](04-scenario-and-dataset.md#23-world-setup)). The last step returns `end_of_data`. After the recorded actors' tracks end the static world stays.

## 7. Contacts and drivable area

After placing the vehicles in step 3, the World runs **plain geometric checks** on the CPU BVH (D-223):

### 7.1 Vehicle shape
- Each hosted vehicle has a **contact mesh**: a simplified, closed triangle mesh in the vehicle frame (rear-axle origin, x forward, z up), rigid, without moving wheels, within a triangle budget (`contact_mesh_budget`, default 2 000; larger meshes are refused at `register_vehicle`). Its bounding box is what other hosts see in `ideal_objects`.
- **What sensors see of a vehicle** (D-243): lidar rays and the occlusion test hit the contact mesh; cameras and the Workbench use the optional **display model** (textured glTF in the same frame), or the contact mesh in the class colour for cars without one. The World warns at registration when the display model's bounds differ from the contact mesh's by more than 5 cm.

### 7.2 Tests
- A vehicle's contact mesh is tested against the active **obstacle** faces, the actors' boxes and other vehicles' contact meshes in its visibility group, within a **tolerance** of 2 cm, so grazing a wall still counts.
- **Kerbs** are their own contact type, `kerb` (an obstacle face of class kerb), so climbing a kerb isn't reported as a crash.
- **Drivable area**: each step the World casts the `ground` rule at the four corners of the contact mesh's footprint; when any of them lands on ground that isn't drivable, or has `no_ground`, the vehicle has **left the drivable area**. Leaving and re-entering are timeline events, not contacts (D-258). The footprint is the contact mesh's bounding box's horizontal corners on the vehicle frame's ground plane (`z = 0`, the rear-axle centre on the ground).
- **One contact per pair** `(other, type)`: the world mesh (`other` = none) as `obstacle` or `kerb`, an actor, another vehicle. Its point is the closest pair of triangles' midpoint, in the vehicle frame. Its **depth** is an estimate from the contact mesh's bounding box, 0 while the meshes are within the tolerance but apart. When they intersect, it is how far the touched world faces reach into that box: their deepest corner inside it, measured from the box's nearest side (0 when all their corners lie outside it, as with a face larger than the car). A kerb under a car's sill gives the sill's height below the kerb's top. For an actor or another vehicle it is the overlap of the two boxes along its thinnest axis.

### 7.3 Reporting
Start and end events per contact pair (`contact_start`, `contact_end`) and `left_drivable` / `entered_drivable` as timeline events ([02 §6.8](02-communication.md#68-timeline_event)); `collision.state`, `collision.other` and `collision.type` properties on the vehicle; the current contacts to the host in `observe` ([02a §3.3](02a-world-host-protocol.md#33-observe)). A two-second scrape is one start and one end. Contacts are **reported, never resolved**: what a contact does to the vehicle is the driving model's business.

The events and properties are derived from the composed states `k−1` and `k` (`contact_report.h`), so they don't depend on which component found the contacts, and a retried step re-publishes them without recomputing them. A pair starts when it is in `k` and not in `k−1`, and ends the other way round. `no_ground` is reported when a footprint corner first has no ground, not every step. The properties are sent only when they change, and all three in the run's first state: `collision.state` is `contact` or `none`; `collision.other` is the entity id of the deepest contact (0 for the world mesh, or with no contact); `collision.type` is that contact's type, or `none`. Before step 0 a vehicle is taken to have no contacts and to be on drivable ground.

## 8. Sensor models

Sensor models are built into the World behind one internal interface (`avis::world::sensors::sensor_model`): created from a subscription and its validated parameters, they declare their world-content needs and their tile radius, and produce a sample for a pose and state `k`. A model works on the CPU (`produce`), or on the GPU: it records its work into the step's one submission and reads its sample back after it. The `sensor_producer` runs the models: it picks the captures due, fills the sample headers, numbers the samples and publishes a capture that gave nothing as `no_data`. Its markers are on the World's `timeline_event`, after the contact and drivable-area events, named after the sensor: a model's warnings (`warning`), and a sensor whose status becomes degraded or without data (`sensor_degraded`, `sensor_no_data`, once when it starts). A model that fails is the step's `world_fault`. Every model reads the same tiles, through the GPU acceleration structures (lidar), the renderer's buffers (cameras) or the CPU BVH.

### 8.1 `raycast_mesh` (lidar)
- **GPU ray tracing** with DXR 1.1 **inline ray queries** in a compute shader (D-262): one thread per beam, `RayQuery` against the step's top-level structure ([19](19-rhi-ray-tracing.md)). The own vehicle is masked out unless `see_own_vehicle: true`.
- Parameters (schema): beam table (elevations, azimuth resolution) or a named preset (`hdl64e`, `vlp16`, `os1_64`, `generic`), `min_range`, `max_range`, `rate_hz`, range noise σ, dropout probability, the intensity model (`p`, ring gains). Sweep duration and rolling shutter are ignored at first; `capture_end_time_ns` and per-point `time_offset` have room for them.
- **Intensity**: `gain(ring) × ρ × cos θ / r^p` with the hit face's reflectivity ρ ([04b §8.3](04b-world-conversion.md#83-reflectivity)), quantised to `u8`. Actors and vehicles use their class's default reflectivity.
- Channels: intensity, ring, `label` (the hit face's class, or the actor's), `time_offset`.
- **Beams**: `azimuth_count` (360° over `azimuth_resolution_deg`, rounded) times the rings, azimuth 0 along the sensor's x axis and then counterclockwise. A sweep's points are in beam order, without the beams that gave nothing; all of it is at `t_k`, so `time_offset` is 0. The presets have their datasheet's geometry at 10 Hz, rings from the top down. `generic` takes `elevations_deg` (at most 128 rings), by default 32 from 10° to −25°. `azimuth_resolution_deg`, `min_range` and `max_range` replace a preset's when they aren't 0; the finest azimuth resolution is 0.05°, so that the largest sweep fits a sample.
- **Rays start at the sensor**, so a surface nearer than `min_range` blocks the beam and there's no return. A point is the beam's direction times the range, in the sensor frame.
- **Own vehicle**: a `vehicle`-bound lidar doesn't see its host's vehicle unless `see_own_vehicle` is set. A `world`-bound one isn't on a vehicle and always sees it.
- **Intensity** is `255 × gain × ring gain × ρ × cos θ / r^p`, clamped, with `p = 0` (a sensor that compensates range) and gains of 1 by default, as 04b §8.3 takes a rig's. On a world without reflectivity the channel isn't delivered, with a warning when it was asked for. `color` never is.
- **Noise and dropout** draw from a hash of the sensor's seed, the step and the beam. Noise changes the range after the intensity is computed, within 0 to `max_range`.
- **Encoding**: `quantized16` at 5 mm, or as fine as `max_range` allows beyond 163 m; `float32` on request. The subscription's effective parameters give the beam table, the encoding and the channels.

### 8.2 `ideal_gnss_imu`
From the reported vehicle state (D-224): the pose converted to WGS84 with `avis::geo`, heights ellipsoidal; velocity, angular rates and acceleration as reported, checked against the pose sequence (a disagreement beyond a threshold raises a `warning` marker); the IMU part as a real IMU measures it, specific force (acceleration minus gravity, so +9.81 m/s² up at rest) and angular rates in the body frame. Optional seeded noise and a fix type.

- **Body frame**: the record's body frame is the sensor frame (the header's `sensor_pose`). A mount off the vehicle's origin gives the velocity and acceleration of its own place on the rigid vehicle, with the angular acceleration taken from the change of the reported angular velocity since state `k−1` (zero at step 0 and at a discontinuity). It serves the `vehicle` binding only.
- **Up and north** are the ellipsoid's at the sensor, not the run frame's axes: 10 km from the anchor they differ by about 1.6 mrad. The compass heading is the sensor's x axis, clockwise from that north. Gravity is 9.81 m/s² everywhere. Velocity and attitude are in the run frame.
- **Parameters**: `fix_type` (`autonomous`, `differential`, `rtk_float`, `rtk_fixed`, `dead_reckoning`; default `rtk_fixed`) and `noise`, the 1σ of `position_horizontal`, `position_vertical`, `velocity`, `attitude`, `heading`, `angular_rate` and `specific_force` (default 0), which are also the accuracies the record reports. Each sample has its own generator, seeded with the sensor's seed and the step; every value is drawn whatever its σ. The default rate is 50 Hz. The raw sub-records are left out.
- **The check against the poses**, at each capture after step 0, compares the two reports `k−1` and `k` with the motion between them: the horizontal velocity with the positions (0.5 m/s), the yaw rate with the orientations (0.1 rad/s), and the horizontal acceleration with the change of the reported velocities (2 m/s²). A value disagrees when it's farther than its threshold from the segment between the two reports, so a model may integrate with either end's value or anything between. Heights and tilts aren't checked, since a model that keeps its vehicle on the mesh's triangles changes them in jumps. The marker is raised when a quantity starts to disagree; the record keeps what was reported.

### 8.3 `rasterized_camera` (milestone 2)
Rendered headless by the World with the existing renderer ([11 §16](11-renderer.md#16-sensor-views)), on the textured mesh (active set at full detail, far ring at coarse LODs), with the **deterministic render profile** (no TAA, fixed exposure, no temporal effects) (D-261). Pinhole cameras render directly; MEI fisheyes render a cube map and warp it. Formats `rgb8`, `rgba8`, `gray8`, `depth_f32`, `label_u16`. Holes follow [04a §8](04a-mesh-world.md#8-appearance).

### 8.4 `recorded_frames`
Serves the recorded frames of a sequence pack at the recorded poses, for the `recorded_trajectory` example model only ([05a §7](05a-driver-host.md#7-example-models)). PNGs are forwarded as stored. A subscription with this model on a vehicle whose pose differs from the recorded pose by more than 5 cm returns `degraded`.

- **The recording** is the main drive's sequence pack, `<root>/<recording id>` under `datasets.roots`, and the lidar the `sensor` parameter names in its rig (by default the only one). A recording, lidar or stream that isn't there, or whose files don't fit together, refuses the subscription. Hashes aren't checked: a recording has tens of gigabytes, and `avis-pack-inspect` does it.
- **The sweep** is the one nearest to `t_k` on the recording's clock, the earlier of two as near. A recording's rate is never exactly the run's, so a sweep may be served twice or not at all. None within the sweeps' average period is `no_data`.
- **`sensor_pose`** is where the sweep was measured: the recorded vehicle pose at the sweep's time, with the rig's extrinsics. So the points are unchanged and still in their right place, although the sweep isn't exactly at `t_k`. The `time_offset`s count from `t_k` as always, and are delivered even when the recording has none per point.
- **The recorded poses** are those of the run's `recorded_drive` route, which the setup has to list, not the pack's own: they went through the conversion's alignment. The vehicle's pose at `t_k` is compared with the recorded one at `t_k`, in rotation too (1°), and the mount with the rig's extrinsics; either too far off, or no recorded pose, is `degraded`. That the host runs `recorded_trajectory` isn't checked: the World doesn't know a host's model.
- **Encoding**: `quantized16` by default, 5 mm or as fine as the sweep's farthest point allows; `float32` gives the stored positions. Intensity is the stored one (0 to 1) in 255 steps. `label` and `color` aren't recorded.
- It serves the `vehicle` binding. The catalogue gives a model one kind, so the camera part (task 22) needs a second entry or a wider one.

### 8.5 Sensor checks
To check the sensor models against the recording, the Workbench sends `capture` at a recorded sensor pose with `recorded_frame` set ([02a §9](02a-world-host-protocol.md#9-capture)); the World returns the synthetic sample and the recorded one, and the Workbench shows them side by side or overlaid ([12 §11.1](12-workbench.md#111-sensor-views)). It's a visual check of the world and the sensor models, not of a driving model; the World logs simple numbers to point at bad tiles: a ray through every n-th recorded return (at most 4096), from where it was measured, gives the share that meets no mesh within 2 m past it, the mean distance between return and mesh along the ray, and the three tiles with the largest one.

- **The recorded sensor** isn't named by the request: of the recording's lidars it's the one that measures nearest to the capture's pose at that time. Its `sensor_pose` is where it measured; a capture more than 5 cm or 1° from there makes it `degraded` (§8.4). No recording, or no sweep then, is a warning, not a failure.
- **What a capture sees**: the tiles within the model's range of its pose, loaded if they aren't resident, every visibility group and no own vehicle. It's checked like a subscription with the `world` binding, so a model that doesn't serve it (`ideal_gnss_imu`, `recorded_frames`) is refused.

## 9. World state and scene publishing

The world state is everything the World publishes: hosted vehicles and their sensors, actors, routes, world bounds and the tile list. Each step the scene publisher diffs it against the previous step and publishes the changes on the World's scene topics in the fixed order of [02 §6](02-communication.md#6-scene-stream), numbered with the World's stream sequence, followed by the `objects/{host_id}` records of the step. At step 0 it publishes `world_tiles` and the world bounds, and creates each hosted vehicle with one `sensor` entity per subscribed sensor under it (the mount as local pose, a frustum for cameras); a `world`-bound sensor is a root entity at its pose. Each sensor entity carries its effective calibration as `sensor.*` properties (intrinsics, distortion, resolution, rate). It keeps the step's messages for the retry cache.

- **Names and ids**: a vehicle is `{host_id} vehicle`, a sensor its subscription's name (a root one `{host_id} {name}`). Entity ids are in the order vehicles, routes, actors group, actors, world bounds, sensors, so a parent's id is always below its children's, and the operations of a step are sorted by id.
- **Looks**: a vehicle is a `mesh_asset` with the hash of its display model, or of its contact mesh without one; its extent is that mesh's. A route is a line, the world bounds the edges of the world's box. A camera's frustum has its effective calibration's angles of view (without distortion, at most 170°) and is drawn 3 m long, since its real range would dwarf its vehicle; a lidar, a `gnss_imu`, and a camera whose calibration isn't known, are axes.
- **Properties**: `sensor.kind`, `sensor.model`, `sensor.rate` (Hz), `sensor.range` (m: a lidar's range, a camera's `max_distance`), and for a camera's calibration `sensor.resolution.*` (px), `sensor.intrinsics.*` (px) and `sensor.distortion.*`; `actor.class`, `actor.origin` (`recorded`, `stationary`, `added`) and `actor.height_offset` (m). They never change, so they're published once, with the entity.
- **Discontinuities**: an actor that appears after step 0 is created and is in the same step's `transform_update` as discontinuous. Actors never jump otherwise: their poses are interpolated along their tracks. A vehicle's jump is in its `vehicle_state`.
- **The sun** is the main drive's, or the load's `sun_override`, as a direction; its colour is white.
- **Large geometry** is cut into chunks of 4096 vertices, each relative to its own origin, and an entity's chunks into messages of at most 8 MiB of vertices and indices.

## 10. Debug mode

As for the Driver Host ([05a §9](05a-driver-host.md#9-debug-mode)): `--debug`, `debug: { enabled: true }` in `world.yaml`, or starting under a debugger. Zenoh is opened with a long lease, the World reports `debug_mode` in `world_describe`, and the Workbench relaxes its timeouts ([02 §8.1](02-communication.md#81-with-a-process-in-debug-mode)). Determinism is unaffected.

## 11. Faults

| Fault | Handling |
|---|---|
| Invalid vehicle report | `host_fault` for that host with the violation ([02a §3.2](02a-world-host-protocol.md#32-advance)) |
| Corrupt tile or pack file, oversized message | `data_error`: an error of the IO, parse, scene, world asset, dataset or protocol domain |
| GPU device removed, out of GPU memory | `world_fault` with the RHI's error; the run pauses and needs a reload. A removed device doesn't come back in the process, so every load after it is refused with `gpu_unsupported` and says that the World must be restarted. |
| An exception in a request handler | The request is answered with `internal_error` (status `failed`, the diagnostic `internal_error: …`; an error reply for a fetch by key); the run continues, and the World logs it |
| An exception in the step executor | `world_fault` with its text (an exception that carries an error: by the rows above). In a retry of the last committed step it's logged, and the service answers with the cached result. |
| An exception in a load | The load is refused with `load_failed`, `internal_error: …` |
| Crash | Process dies → liveliness lost → the Workbench pauses and the hosts unload. An unhandled-exception filter writes a minidump to `logs/` first. |

## 12. Configuration and CLI

```
avis_world.exe [--configuration world.yaml] [--world-id <id>]
               [--log-level trace|debug|info|warn|error] [--record-hashes <file>]
               [--debug]
```

`world.yaml` ([01 §7](01-system-architecture.md#7-configuration)): `world_id`, world asset roots and dataset roots, Zenoh (including `shared_memory`), runtime, logging, `lockstep: { host_communication_timeout, long_step_notice }`, `world_store: { memory_budget, prefetch_horizon }`, `gpu: { adapter }`, `debug`. On startup the World loads its configuration, initialises `avis::runtime` and the RHI device, loads its shaders (the lidar shaders and, from milestone 2, its copy of the renderer's) with `AVIS_SHADER_LOADING` ([12 §10](12-workbench.md#10-shader-loading)), scans its asset roots (building the world catalogue for `describe`), opens Zenoh with scouting replies enabled, declares its liveliness token and the `describe`, `connect` and `asset` queryables, and waits `unbound`.

## 13. Determinism

The World follows [03 §6](03-simulation-core.md#6-determinism-rules): host replies in host-index order; actors, tiles and hosts iterated in id order; the BVH tie-break; seeds from the scenario seed, the host id and the sensor name; requests numbered per host and step. GPU lidar and camera samples are deterministic for the **same GPU and driver** (D-261, D-262): acceleration-structure builds are driver-specific, so which of two equidistant triangles a ray reports may differ between drivers. `--record-hashes <file>` writes an xxh3 per item, one line each: `run`, `step`, `kind`, `name`, `sequence` and `hash` (16 hexadecimal digits), separated by tabs. `run` counts the process's loads from 1. A line starting with `#` is a comment, and a tab, line break or backslash in a name is escaped with a backslash. A step's lines are, in this order:

| `kind` | `name` | `sequence` | What's hashed |
|---|---|---|---|
| `sample` | `{host_id}/{sensor}`, in publication order | The sample's | The frame. An image: its header, calibration and **decoded pixels**, so raw and QOI deliveries hash the same (PNG and JPEG as stored until [task 22](../tasks/22-milestone-2-cameras.md)) |
| `stream` | The channel, or `objects/{host_id}`, in stream order | The stream's | The frame |
| `request` | `{host_id}/{request}`, in host and index order | The request index | The World's reply to a host's request that names the step (world services, privileged requests) |
| `reply` | `step_result` | The step | The `step_result` without its `timings` |

A faulted step has its samples and its `step_result`. Left out, since they depend on timing or on the session: re-publications for a retry, a step that ends with `host_unresponsive` or `host_lost` (it's recorded when a retry completes it), captures, fetches by key (`tile`, `asset`), and the load and registration replies (what they fix is in step 0's messages). A request is recorded before its reply is sent, so it's there when its step ends. The file is flushed after each step.

## 14. Logs and telemetry

While the World is bound it forwards its logs and its telemetry to the Workbench ([02 §5.12](02-communication.md#512-log-record-and-telemetry-pubsub-best-effort)), best effort:

- **Logs**: every logger's records of `info` and above, at the configured levels. A record logged while a step runs (its resume and replay included) carries that step, any other none. More than 1024 records waiting are dropped, and a record says how many. Records that arise while publishing aren't forwarded.
- **Telemetry**, once per second:

| Counters | |
|---|---|
| `tiles.resident`, `tiles.resident_bytes`, `tiles.active`, `tiles.loads`, `tiles.border_loads`, `tiles.load_failures`, `tiles.evictions` | The world store's; counts since it started |
| `prefetch.hits`, `prefetch.misses`, `prefetch.waits`, `prefetch.wait_us` | Tiles that were, or weren't, resident when they became active; steps that waited for one |
| `gpu.memory_usage`, `gpu.memory_budget` | Bytes of local video memory; not without a device |
| `run.steps`, `run.stream_messages`, `run.stream_bytes` | The run's committed steps, and the World's scene stream |
| `timings.world.{phase}_us`, `timings.hosts.{host_id}.{phase}_us` | The run's cumulative phase timings, from the step results |
