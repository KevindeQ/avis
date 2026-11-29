# 02a — World–Host Protocol

> This document fixes the contract between the **World** and its **hosts**: the second lockstep hop (`advance`, `observe`), the **sensor API** (kinds, models, subscriptions, samples), the **world services** and **privileged requests**, tile payloads, and the one-shot `capture` the Workbench uses. Transport, framing, session binding and the Workbench-facing protocol are in [02](02-communication.md). Sources: [`idea-driver-world-api.md`](../idea-driver-world-api.md), [`idea-driver-elaborated.md`](../idea-driver-elaborated.md) §3, §7, §8, §10; decisions D-207, D-210, D-212, D-222 to D-226, D-229 to D-246 ([99](99-decisions-and-open-questions.md)).

## Code placement

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| Message catalogue of this contract | `avis::network::protocol::world_host` | `AVIS_LIB` | `include/avis/network/protocol/world_host/` |
| Sensor payload types and codecs (lidar layout, image encodings incl. QOI) | `avis::network::protocol::world_host` | `AVIS_LIB` | `include/avis/network/protocol/world_host/sensor_payloads.h`, `lib/avis/network/protocol/world_host/` |
| World side: host coordinator, sensor service, request handlers | `avis::world` | `AVIS_WORLD` | `apps/world/` ([05](05-world.md)) |
| Host side: World client, step executor | `avis::driver_host` | `AVIS_DRIVER_HOST` | `apps/driver_host/` ([05a](05a-driver-host.md)) |

## 1. Principles

- **The World owns the simulation; a host owns the pose of its one vehicle.** The World never integrates a hosted vehicle and never moves it; a host never sees the world except through its sensors, the world services and the privileged requests.
- **A fixed set of sensor kinds, few assumptions per kind.** A kind fixes the payload shape; everything else is a sensor model's parameters (§4).
- **Subscriptions, fixed for the run.** Hosts declare their sensors during `load`; samples are pushed to them every step a capture falls. A run's inputs are therefore its host setups, pinned by the scenario (D-232).
- **Lockstep and deterministic.** A sample belongs to a step, and a step isn't complete until its samples are delivered. The same subscriptions at the same steps give the same samples ([03 §6](03-simulation-core.md#6-determinism-rules)).
- **Several observers.** The Workbench (and later a recorder) can listen on any sample key without affecting the run.
- **Segregated contracts.** Hosts see only this catalogue (`avis::network::protocol::world_host`); the Workbench's control messages are a separate catalogue ([02 §5](02-communication.md#5-message-catalogue)). Within it, world services, privileged requests and sensor samples are separate key groups, so each side's code depends only on the messages it uses, and a new request or sensor kind is an addition, never a change (§8).
- **One frame convention.** Everything is in the run frame or a body frame of Avis's one convention: right-handed, z up, bodies x forward, y left ([00 §4.1](00-overview.md#41-coordinate-systems-and-units)). Point payloads are in the sensor frame.

## 2. Key expressions

All keys follow [02 §3](02-communication.md#3-key-expressions). W = World, H = host, V = Workbench. `{host_id}` here, and every `host_id` field of this contract, is the host's id in the session: the scenario's ([02 §5.4](02-communication.md#54-connect--disconnect)).

| Key expression | Pattern | Direction | Message |
|---|---|---|---|
| `avis/{session}/host/{host_id}/rpc/advance` | queryable on H | W → H | Phase 1 (§3.2) |
| `avis/{session}/host/{host_id}/rpc/observe` | queryable on H | W → H | Phase 2 (§3.3) |
| `avis/{session}/host/{host_id}/status` | pub/sub, best effort | H → W, V | `host_status` (§3.4) |
| `avis/{session}/world/{world_id}/rpc/register_vehicle` | queryable on W, during load only | H → W | Vehicle shape and privileged switches (§3.1) |
| `avis/{session}/world/{world_id}/rpc/subscribe` | queryable on W, during load only | H → W | Sensor subscriptions (§4.5) |
| `avis/{session}/world/{world_id}/rpc/{world_info,ground,route}` | queryable on W | H → W | World services (§6.2) |
| `avis/{session}/world/{world_id}/rpc/{world_geometry,ideal_objects}` | queryable on W | H → W | Privileged requests (§6.3, §7) |
| `avis/world/{world_id}/tile/{tile_id}/{lod}/{hash}/{filter}` | queryable on W, bulk reply | H → W | One tile payload (§7.2); session-independent |
| `avis/{session}/world/{world_id}/sensor/{host_id}/{sensor_id}` | pub/sub, reliable, blocking; shared memory when enabled | W → H, observed by V | `sensor_sample` (§5) |
| `avis/{session}/world/{world_id}/objects/{host_id}` | pub/sub, reliable | W → V | Every `ideal_objects` request and answer of that host (§6.3) |
| `avis/{session}/world/{world_id}/rpc/capture` | queryable on W, Workbench and tools only | V → W | One-shot capture (§9) |
| `avis/{session}/world/{world_id}/capture/{capture_id}/{sample,recorded}` | queryable on W, bulk reply | V → W | A capture's payload and recorded frame (§9) |

## 3. Lockstep: `advance` and `observe`

Each step has **two phases** (D-207). A sample at `t_k` must see every vehicle at `t_k`, including the host's own, so every host first reports its pose at `t_k`, and only then does the World sense:

1. **Phase 1, `advance k`**: every host integrates its model's last decision over `(t_{k−1}, t_k]` and reports its vehicle state at `t_k`. Barrier.
2. The World places the vehicles, checks contacts and composes **state `k`**.
3. **Phase 2, `observe k`**: the World produces the samples at `t_k` and tells each host the ranges to wait for; the host's model perceives and decides what to do over `(t_k, t_{k+1}]`, and the host publishes its belief and debug stream.

The causality is clean (sense at `t_k`, act on `(t_k, t_{k+1}]`), "the world as sensed at `t_k`" means the same for every host, and a developer stepping through a run sees vehicles, samples and decisions that belong together. Hosts run each phase concurrently; the World waits for all of them, and processes their replies in **host-index order**, never arrival order ([03 §6](03-simulation-core.md#6-determinism-rules)).

### 3.1 Load sequence

```mermaid
sequenceDiagram
    participant V as Workbench
    participant W as World
    participant H as Host
    V->>W: load {world setup, hosts[]}
    W-->>V: {run_frame, step_count, hosts[] {vehicle_entity, initial_state}}
    V->>H: load {host setup, contact mesh, display model, run_frame, initial_state, …}
    H->>H: create model, reset(initial_state)
    H->>W: register_vehicle {host_id, api version, contact_mesh, display_model?, privileged}
    W-->>H: {vehicle_entity, diagnostics}
    H->>W: subscribe {host_id, sensors[]}
    W-->>H: {sensor_id, key, effective_parameters, calibration, diagnostics}[]
    H-->>V: load ok {effective parameters, sensors}
    V->>W: step 0
```

- **`register_vehicle`** (request/reply): `{host_id, world_host_api_major/minor, contact_mesh (glTF bytes), display_model (optional glTF bytes), privileged {world_geometry u8, ideal_objects u8}}` → `{status (ok | version_mismatch | not_expected | invalid_mesh), vehicle_entity, diagnostics[]}`. The contact mesh is the vehicle's shape for contacts, lidar and occlusion; the display model, if any, its look for cameras and the Workbench ([05 §7](05-world.md#7-contacts-and-drivable-area)). `privileged` carries the host setup's switches; the World refuses a switched-off request (§6.1). A host id that the World's `load` didn't list is `not_expected`. Sent before `subscribe`; refused once step 0 has run. It carries the meshes, so it's bulk-request class ([02 §4](02-communication.md#4-message-framing)).
- **`subscribe`** (request/reply): every sensor of the host setup in one request (§4.5). It completes the host's registration, also with an empty list. Refused once step 0 has run.
- **A load's failures**, in the order they're found: the setup, a mesh that's missing, the timestep, the run frame or the initial pose → `invalid_setup`; the model → `model_not_found` (at `host.model.name`); its parameters → `invalid_parameters`; an error or exception of the model's creation or `reset` → `load_failed`; a refused `register_vehicle` or `subscribe` → `world_refused` with the World's diagnostics; a World that doesn't answer, or answers for another vehicle entity or other sensors → `load_failed`. Diagnostics the host finds start with `host`, the World's with the scenario's host id; the Workbench locates both. The World's warnings are in a successful reply too.
- The host waits for the World without an inactivity timeout, as the Workbench does with a backstop of 10 min (02 §7.2): a World that's gone ends the request.
- The World is in `waiting_for_hosts` until every listed host has subscribed ([02 §7.1](02-communication.md#71-world-state-machine)).

### 3.2 `advance`

- **Request**: `step_index (u64)`, `simulation_time_ns (i64)` = `t_k`, `delta_time_ns (i64)`.
- **Reply**:

| Field | Type | Notes |
|---|---|---|
| `step_index` | u64 | Echo |
| `status` | enum | `ok`, `host_fault`, `out_of_order` |
| `fault_message` | string | When status ≠ ok |
| `vehicle_state` | `vehicle_state` | Exactly one vehicle per host (D-239) |
| `request_count` | u32 | World requests the model made during this phase (a step's request index goes on across both, §6.1); without tile fetches |
| `timings` | `{phases[] {name, microseconds}}` | Diagnostics only; excluded from determinism and `--record-hashes` ([03 §6](03-simulation-core.md#6-determinism-rules)) |

`vehicle_state`:

| Field | Type | Notes |
|---|---|---|
| `simulation_time_ns` | i64 | Must equal `t_k` |
| `pose` | `pose` | Run-frame pose of the vehicle frame (rear-axle centre on the ground; x forward, y left, z up) |
| `linear_velocity`, `angular_velocity`, `acceleration` | f64x3 each | Vehicle frame |
| `speed` | f64 | m/s, signed |
| `steering_angle` | f32 | rad, road-wheel angle; 0 for models without one |
| `discontinuity` | u8 | `1` when `pose` is a jump, not motion since the previous step |

**Validation.** The World checks every report: finite numbers, a unit quaternion (within 1e-6), `simulation_time_ns == t_k`, and a jump only with `discontinuity = 1` (a pose change larger than `|v| Δt` plus a tolerance of `max(0.5 m, 3 |v| Δt)` without it is a jump). A violation is a `host_fault`, never a silent correction. The host checks its model's report the same way before it replies ([05a §5.1](05a-driver-host.md#51-calls)). Step 0 returns the initial state given at load.

### 3.3 `observe`

- **Request**:

| Field | Type | Notes |
|---|---|---|
| `step_index`, `simulation_time_ns` | u64, i64 | |
| `sensor_ranges[]` | `{sensor_id, first u64, end u64}` | Per sensor of this host: the sample sequences of step `k` (§5.2). The host waits until it has them all, then calls the model. |
| `contacts[]` | `{other entity_id, type (obstacle, kerb, actor, vehicle), depth f32, point f32x3}` | The vehicle's current contacts in state `k` ([05 §7](05-world.md#7-contacts-and-drivable-area)) |
| `on_drivable` | u8 | Whether all four corners of the contact mesh's footprint are on drivable ground in state `k` ([05 §7.2](05-world.md#72-tests)) |

- **Reply**: `step_index`, `status (ok | host_fault | out_of_order)`, `fault_message`, `stream_first`, `stream_end` (the host's scene stream range for step `k`, [02 §7.3](02-communication.md#73-stream-sequencing-and-commit-per-source)), `request_count`, `timings`.
- The host publishes its belief and debug stream for step `k` **before** it replies, so the range it reports is already on the wire.

### 3.4 `host_status`
A heartbeat from the host's service thread, every 500 ms while it's loading or in a phase, and once when it ends: `state`, `step_index`, `phase (loading, advance, observe, publishing)`, `phase_elapsed_ms`, `debug_mode u8`. The World uses it for its inactivity rule ([02 §7.2](02-communication.md#72-rules) rule 5) and reports it in `world_status.waiting_for`; the Workbench listens too.

### 3.5 Retries and caches
- A host keeps `next_step` and the **last result of each phase**, with the stream messages it published in that phase. A repeated `advance k` or `observe k` for the step it last answered returns the cached reply and re-publishes the cached stream messages with their original sequences; the model is never called twice for one phase. Any other step index is `out_of_order`.
- A request for the phase in progress is held and answered with the same result.
- The World keeps the cached samples of the last step per sensor key and re-publishes them on a retry, with their original sequences.
- When a host is silent, the World answers the Workbench with `host_unresponsive` and keeps the replies of the other hosts. A Workbench retry re-sends the pending phase to the silent host only ([02 §8](02-communication.md#8-failure-handling)).

### 3.6 Host state machine

```mermaid
stateDiagram-v2
    [*] --> unbound
    unbound --> connected: connect (Workbench)
    connected --> unbound: disconnect / Workbench gone
    connected --> loading: load (Workbench)
    loading --> connected: load failed
    loading --> run: registered and subscribed
    state run {
        [*] --> ready
        ready --> advancing: advance k
        advancing --> advanced: reply k
        advanced --> observing: observe k
        observing --> ready: reply k
        advancing --> faulted: fault
        observing --> faulted: fault
    }
    run --> loading: load (restart at step 0)
    run --> connected: unload / World gone
    run --> unbound: disconnect / Workbench gone
```

The rules of [02 §7.1](02-communication.md#71-world-state-machine) carry over: requests that arrive while a phase runs are deferred until it finishes, `describe` is answered in every state, and a host whose World's liveliness disappears unloads its run. In `faulted` the host answers a repeat of the failed phase with its cached fault reply and any other step with `out_of_order`; only `load` (restart at step 0), `unload` or a disconnect leave it.

In detail:
- `load`, `unload`, `disconnect` and the Workbench's or the World's loss are deferred while a load, a phase or an unload runs, and applied in order. `advance` and `observe` never are: a repeat of the phase in progress is held, anything else is answered at once (§3.5). `layers` is answered at once in every bound state.
- The cached replies are those of the current step: `advance k + 1` drops step `k`'s. A repeat that arrives while the other phase of its step runs, or in `faulted`, gets its cached reply without re-publishing.
- `unload` runs on the step executor, since it destroys the model, so it may take a while; the state stays the run's meanwhile, and phases are `out_of_order`. It sends no `host_status`.
- The World's liveliness is watched from the start of `load`, so a World lost during the load unloads the run right after it.
- A request that doesn't decode is answered with `host_fault` and changes no state.

## 4. Sensors

### 4.1 Sensor kinds (the fixed set)

| Kind | Payload (kind-level contract) |
|---|---|
| `camera` | An image: `width`, `height`, `format` (`rgb8`, `rgba8`, `gray8`, `depth_f32`, `label_u16`), `encoding` (`raw`, `qoi`, `png`, `jpeg`, §5.4), `row_stride`, bytes; plus the **calibration actually used** (`pinhole` with Brown–Conrady distortion, or `mei`) |
| `lidar` | A point set in the sensor frame: `encoding` (`float32` positions, or `quantized16` positions × `scale`, default 5 mm, ±163 m), optional channels `intensity` (u8), `ring` (u8), `color`, `time_offset` (i32 ns from `capture_time_ns`), `label` (u16 class id) |
| `gnss_imu` | A navigation record: WGS84 position (ellipsoidal height) and run-frame position, velocity, attitude (and a compass heading as a separate field), angular rates and specific force in the body frame, each with an accuracy; a fix type; optional raw IMU and raw GNSS sub-records |

- **No `radar` kind** until a model needs one (D-230). Adding it is an append-only change advertised as a capability (§8); a detection list (range, azimuth, elevation, radial velocity, optional RCS) from an object-level model on the actor boxes is the obvious start.
- **Objects aren't a sensor kind.** Perfect perception is the privileged `ideal_objects` request (§6.3, D-229). Learned perception belongs to the driving model.

### 4.2 Sensor models

A **sensor model** produces samples of one kind. Models are built into the World behind an internal interface ([05 §8](05-world.md#8-sensor-models)) and advertised in `world_describe` ([02 §5.2](02-communication.md#52-world_describe)):

| Field | Meaning |
|---|---|
| `name`, `version`, `kind` | e.g. `raycast_mesh` / `lidar` |
| `pose_bindings[]` | Which bindings it serves (§4.4) |
| `world_content[]` | What it needs from the world: `mesh`, `textures`, `semantics`, `reflectivity`, `actors`; a model is unavailable for a world without them |
| `parameters_schema` | YAML schema text, the subset and rules of [05a §4](05a-driver-host.md#4-parameter-schemas) |
| `privileged` | `1` for models a real vehicle couldn't have (none in this iteration) |
| `default_rate_hz` | Used when a subscription gives no rate |

Models in this iteration: `raycast_mesh` (`lidar`), `ideal_gnss_imu` (`gnss_imu`), and from milestone 2 `rasterized_camera` (`camera`) ([05 §8](05-world.md#8-sensor-models)). `recorded_frames` (`camera`, `lidar`) serves the recorded frames at the recorded poses, for the `recorded_trajectory` example model only ([05a §7](05a-driver-host.md#7-example-models)).

### 4.3 Parameters

- **Mount**: a pose relative to what the sensor is bound to (§4.4); for vehicles in the vehicle frame. A camera's mount points its x axis along the viewing direction; the optical-axis convention (z forward, x right, y down) stays inside the camera model. No kind-specific mount fields.
- **Kind-level parameters**, understood by every model of the kind, kept to the minimum: `camera` → optional `width`, `height`, `format`, `encoding`, a requested calibration, and `max_distance` (default 500 m; it sizes the cameras' far ring, [05 §5.2](05-world.md#52-active-set-and-far-ring)); `lidar` → optional `encoding` and channel mask; both → `see_own_vehicle` (default `false`: rays and renders skip the sensor's own vehicle, D-243). In a host setup, the values of `format`, `encoding` and `channels` are the protocol's names, and `calibration` is a map of `camera_calibration`'s fields (`model` `pinhole` or `mei`; `width`, `height`, `fx` and `fy` required, the rest 0).
- **Model parameters** (field of view, beam pattern, noise, range, …) are free-form YAML validated by the model's schema.
- **Mismatch is reported, not guessed.** A model that can't honour a request returns what it will actually deliver, the **effective** parameters and calibration, and a warning diagnostic. The host decides whether that's acceptable.

### 4.4 Pose binding

| `pose_binding` | Mount relative to | Example |
|---|---|---|
| `vehicle` | The subscriber's own vehicle, at the pose it reported for the step | A roof lidar: the normal case |
| `world` | A fixed run-frame pose | An infrastructure camera |

There's no binding to another vehicle or actor, for hosts or the Workbench (D-231): a chase view is drawn by the Workbench's own renderer, and a view from somewhere else is a one-shot `capture` at a `world` pose (§9).

### 4.5 Subscriptions

`subscribe` request: `{host_id, sensors[]}`, one entry per sensor of the host setup; a host setup's sensor entry has the same fields:

| Field | Type | Notes |
|---|---|---|
| `name` | string | The host's name for it, unique per host; required |
| `kind` | enum | `camera`, `lidar`, `gnss_imu`; required |
| `model` | string | From the catalogue; required |
| `pose_binding` | enum | `vehicle` (default) or `world` |
| `mount` | `pose` | Relative to the binding target; default identity |
| `rate_hz`, `phase_ns` | f32, i64 | Capture schedule; default the model's `default_rate_hz` and 0 |
| `kind_parameters` | per-kind struct | §4.3, all optional. Not tagged on the wire: `kind` names the alternative, and only its fields are written (none for `gnss_imu`); parameters of another kind are refused. A new kind appends an alternative. |
| `parameters` | YAML text | Validated by the model's schema; defaults from the schema |

Reply: `status (ok | refused)`, `diagnostics[]`, and per sensor `{name, sensor_id u32, key, effective_parameters (YAML), calibration (cameras), diagnostics[]}`, or a refusal with diagnostics (unknown model, missing world content, invalid parameters), which fails the host's load. `effective_parameters` is the capture schedule as it will be, then the model's parameters with the schema's defaults filled in: `rate_hz: 50`, `phase_ns: 0`, `parameters: {range: 120, …}`. `sensor_id` is the sensor's index in the request.

- **Fixed for the run**: no `unsubscribe`, no subscribing after step 0 (D-232). A model that needs a sensor only sometimes keeps it and ignores samples.
- **Rates**: a sensor captures on the steps closest to its schedule: step `k` has a capture when `t_k` is the step time nearest to a capture instant `phase_ns + n / rate_hz` (ties go to the earlier step). With `Δt` = 20 ms and 10 Hz, four steps out of five carry nothing. A rate above the step rate is clamped to one capture per step (A-91): `effective_parameters` give the effective rate, with a warning diagnostic, so a step never carries two samples of one sensor.
- **Delivery**: every subscription is lockstep: its samples are listed in the step's ranges and the host's phase 2 waits for them. A `best_effort` delivery, for a sensor a model can do without in a step, is deferred ([02 §5.13](02-communication.md#513-not-yet-in-the-catalogue), A-99): whatever rule hands such samples to a model would make its input depend on network timing. Observers don't hold anything up either way (camera panels don't hold the commit, D-238).
- **Seeds**: a sensor's noise seed is `SplitMix64(host_seed, xxh3(sensor name))`; a sample never depends on a counter or on the order of subscriptions, so no observer and no other subscription can change what a host receives.

## 5. Sensor samples

### 5.1 Header
Every `sensor_sample` starts with: `sensor_id u32`, `kind`, `model` (string), `step_index u64`, `capture_time_ns i64` (always `t_k`: `phase_ns` only selects the steps, §4.5), optional `capture_end_time_ns` (sweeps, rolling shutters), `sensor_pose` (the sensor frame's pose in the run frame, `f64` position; where a recorded sample was measured, [05 §8.4](05-world.md#84-recorded_frames)), `status` (`ok`, `no_data`, `degraded`, `unavailable`), `status_message`. Then the kind's payload (§4.1).

### 5.2 Sequences and ranges
- Each sensor key has its own **sample sequence**, starting at 0 after each load. A step's samples on a key form a range `[first, end)`; equal values mean no sample this step.
- `observe k` lists a host's lockstep ranges (§3.3); the World's `step_result k` lists every lockstep key's range ([02 §5.6](02-communication.md#56-step)), so the Workbench can hold its 3D view for the samples it shows.
- A sample with `status = no_data` is still published when a capture was due, so a missing capture is visible.

### 5.3 Where a sample comes from
Every sample is computed by a sensor model against the world state `k`: the mesh tiles of the active set, the actors and the other hosted vehicles' shapes, at the pose the binding gives ([05 §8](05-world.md#8-sensor-models)). Visibility groups apply: a host's sensors don't see vehicles in other groups ([05 §6.3](05-world.md#63-visibility-groups)).

### 5.4 Image encoding
Whatever the World chooses on its own gives the **same pixels everywhere**, so a model's inputs never depend on where the World and the host run (D-234):

| Path | Encoding |
|---|---|
| World and host on one machine (shared memory) | `raw` |
| Across a LAN | `qoi`: lossless, a few ms per frame, for `rgb8` and `rgba8`; `gray8`, `depth_f32` and `label_u16` stay `raw`. QOI is implemented in `avis::network` (its format fits on one page); no new dependency. |
| Recorded frames (`recorded_frames`) | Forwarded as stored (PNG), without decoding |
| A host setup that asks for `encoding: jpeg` | Lossy JPEG; the header says so. The client's choice, reproducible like any parameter |

The World chooses `raw` or `qoi` per host from whether the host's session peer is local (how it learns which peer a host is comes with the cameras, task 22.13: no message carries it yet). Hashes (`--record-hashes`) are taken over the **decoded pixels**, so raw and QOI deliveries hash the same.

### 5.5 Payload sizes

| Stream | Per sample | At its rate |
|---|---|---|
| Perspective camera, 1408 × 376 RGB8, raw | ≈ 1.6 MB | ≈ 16 MB/s at 10 Hz |
| Fisheye, 1400 × 1400 RGB8, raw | ≈ 5.9 MB | ≈ 59 MB/s at 10 Hz |
| HDL-64E-class sweep, `quantized16` + intensity | ≈ 0.85 MB | ≈ 8.5 MB/s |
| Same, `float32` + intensity | ≈ 1.9 MB | ≈ 19 MB/s |
| GNSS/IMU sample; `ideal_objects` reply | < 10 KB | negligible |

A gigabit LAN carries about 110 MB/s, so QOI matters for several cameras across machines, and shared memory for one machine ([02 §2.1](02-communication.md#21-shared-memory)). Samples use the sample message class (32 MiB) and never travel as query replies.

## 6. World services and privileged requests

### 6.1 Two groups

Decided in D-236:

| Group | Requests | Rule |
|---|---|---|
| **World services** | `world_info`, `ground`, `route`; later `map` | Always available, never privileged: a real vehicle has their equivalent. Logged by the World at debug level, not marked. |
| **Privileged** | `world_geometry` and `tile` (the mesh itself, §7), `ideal_objects` (§6.3) | Allowed by default, flagged `privileged` in the catalogue, and **marked**: the World publishes a `privileged_use` timeline event ([02 §6.8](02-communication.md#68-timeline_event)) at every step a host uses one (for the mesh: when `world_geometry` hands out tile keys, §7.1), and the host panel shows it. A host setup can switch each off (`privileged: { ideal_objects: false, world_geometry: false }`); a switched-off request is refused with a diagnostic. |

There's one mark per host, request kind and step. A mesh fetched while loading, or between two steps, is marked in the next step.

A mark in the Workbench therefore always means that the model used something a real car wouldn't have.

Every request from a host carries `host_id`, `step_index` and a **request index** (the host counts its World requests per step, from 0, across both phases; the load's requests are the first of step 0), in a common prefix. Every reply of both groups starts with `status (ok | refused | not_found | invalid_request | failed)` and `diagnostics[]`; a switched-off privileged request is `refused`. The World answers requests in any state of a run, from the **latest composed state** where it matters: during phase 1 of step `k` that's state `k−1`, during phase 2 state `k`, so a model never sees the others at `t_k` before reporting its own pose (§3).

### 6.2 World services

| Request | Request fields | Reply |
|---|---|---|
| `world_info` | — | The world's description: name and provenance, the run frame and datum, the quadtree levels, the extent as tile ids, the **class table** (id → name, `ground` and `drivable` flags, slope limit), the `ground` rule's `h_up` and `h_down`, the **material table** (class → default friction and rolling-resistance hint), per-tile absolute-accuracy figures ([04a](04a-mesh-world.md)) |
| `ground` (points) | A batch of run-frame points, typically all wheels in one request per step (D-226) | Per point: `height f64`, `normal f32x3`, `class u8`, `material u8`, `drivable u8`, or `no_ground` |
| `ground` (corridor) | A polyline and a width | Tile handles as for `world_geometry` (§7.1), filtered to ground faces only; fetching those ground-only payloads is part of the service, not privileged |
| `route` | A route name, or the one the scenario assigned; optional `timed` | The route polyline (`f64` run-frame points) with optional speed hints per vertex, and its length. With `timed`, for a route with recorded timing (`recorded_drive`): its poses `{time_ns, pose}` at the recorded rate, `t = 0` at the window start ([04 §2.3](04-scenario-and-dataset.md#23-world-setup)), in the bulk reply class (A-90) |

**The `ground` rule** (D-222): cast a ray down from `h_up` (2 m) above the point, take the first **ground** face it hits (drivable or not, reporting the flag), and answer `no_ground` if nothing is hit within `h_down` (5 m) below the point. It's unambiguous under bridges and overpasses; `world_info` reports both values, so a model probing the corridor mesh itself can apply the same rule. It runs on the World's CPU BVHs over the **whole world**, loading a missing tile for the request, so the answer never depends on the active set or the step ([05 §5.3](05-world.md#53-cpu-bvh), A-88).

### 6.3 `ideal_objects`
Perfect perception on request (D-229), the successor of the iteration-1 ground-truth oracle. A model asks when it wants objects; the World answers from its own state, the **simulation truth**: the actors it placed and the other hosted vehicles' reported poses.

| Request field | Meaning |
|---|---|
| `origin` | `vehicle` (the requesting host's vehicle, the default) or a run-frame pose |
| `range` | Maximum distance from the origin, or unlimited |
| `classes` | A class filter on Avis's class table |
| `occlusion` | `mesh` (the rays start at the origin; without one, at the top of the vehicle's contact mesh, since the vehicle's own origin lies on the road; the own vehicle hides nothing; the sample points are a 3×3×3 grid over nine tenths of the box): an object counts only if rays from the origin reach at least `min_visible` (default 0.1) of the sample points on its box; or `none`. With `mesh`, the effective range is at most the active-set radius `R` ([05 §5.2](05-world.md#52-active-set-and-far-ring)): the reply reports the effective range, with a diagnostic when the request asked for more (D-245). `none` keeps an unlimited range. |
| `frame` | `vehicle` (default) or `run` |
| `noise` | Optional and seeded: position and yaw noise, random dropouts, a constant size bias per track |

**Reply** (an object list): `step_index`, `simulation_time_ns`, `effective_range`, and per object `track_id`, `class`, box (`centre f64x3`, `extent f32x3`, `yaw f32`), `velocity f32x3`, `acceleration f32x3`, `confidence` (1 without noise), and `origin_type` (`recorded_actor`, `stationary_actor`, `hosted_vehicle`).

- **Values**: `track_id` is the object's entity id, unique in the run (a recording's track ids aren't: actors can be added, and stationary ones come from several drives). A hosted vehicle's box is its contact mesh's bounds and its class `car`; an added actor counts as stationary. `velocity` and `acceleration` are over ground, along the frame's axes; a recorded actor's come from its track within ±100 ms. The range counts to the box's centre.
- **Determinism**: the answer depends only on the state and the request; noise is seeded from the host's seed, the step index and the request index, and the object, so it doesn't depend on which other objects there are. The size bias is seeded from the host's seed and the object. With noise, `confidence` is 1 − the dropout probability.
- **Inspection**: every request and answer (not a refused or invalid one) is published on `objects/{host_id}` with the World's stream sequence, in request-index order at the end of the step's range ([02 §7.3](02-communication.md#73-stream-sequencing-and-commit-per-source)), so the Workbench shows exactly the objects the model got.
- **Visibility groups** apply: ghosts don't appear in each other's answers.
- **The exact world** is the same request with `occlusion: none`, no range and `frame: run`.
- Occlusion rays run on the CPU BVH with the fixed tie-break of [05 §5.3](05-world.md#53-cpu-bvh), against the mesh and the other vehicles' contact meshes.

## 7. World information and tiles

Avis has no physics engine; a model that computes its own motion, possibly with its own engine, gets the world handed over and does what it wants with it ([05a §2](05a-driver-host.md#2-model-interface)). The World never resolves contacts for a model.

### 7.1 `world_geometry` (privileged)
- **Request**: a region (a circle around a point, or a corridor along a polyline with a width), a class filter (`ground`, `drivable`, `obstacle`, `all`), an LOD, and the keys of the tile payloads the host already has.
- **Reply**: a list of **tile handles** `{tile_id, anchor_cell, hash, origin f64x3, bounds, key}` for the tiles in the region that the host doesn't have yet, origin and bounds in the anchor frame, plus one `anchor_to_run` rigid transform (`f64`) per anchor cell involved.
- Tile keys are handed out by `world_geometry` (marked, §6.1) and by the `ground` corridor (ground-only filter, unmarked). The `tile` fetch itself is session-independent and anonymous, since a Zenoh queryable doesn't know who asks, so it can't be marked or refused per host. Like the rest of the protocol this relies on a trusted LAN (D-302, A-89): a host that builds tile keys itself, or changes a corridor key's filter, bypasses the mark. The Driver Host doesn't; its models get the mesh only through `privileged_world` ([05a §2.1](05a-driver-host.md#21-narrow-interfaces-for-models)).

### 7.2 `tile` (fetch by key)
- **Key**: `avis/world/{world_id}/tile/{tile_id}/{lod}/{hash}/{filter}`, bulk reply class.
- **Payload**, derived from the stored tile ([04a §6.3](04a-mesh-world.md#63-tile-payloads)): z up in the tile's anchor frame, `positions f32x3[]` relative to the tile origin, `indices u32[]`, per-face `class u8`, `material u8`, `filled u8`, optional per-vertex normals; filtered by class and LOD. **No textures** (D-237).
- Content-addressed by the stored tile's hash plus filter and LOD, so the bytes are the same in every run and a host can cache them across runs. A typical tile is 0.5 to 5 MB; with shared memory, local hosts map it without a copy.
- Tiles stay in their anchor frame so they can be cached; the host applies `anchor_to_run` (or derives it from the anchor cell id with `avis::geo`, [04a §3](04a-mesh-world.md#3-geospatial-index)).

### 7.3 Static and dynamic
- **Static** (`world_info`, `ground`, `route`, `world_geometry`, `tile`): during a run the answers never depend on the step, so they're pure and can be asked at any time, including during `advance`.
- **Dynamic** (`ideal_objects`): the answer depends on the step, and every request and answer is published (§6.3).

## 8. Versioning

The World–host contract has its own `world_host_api_major/minor`, reported in both `describe` replies and checked at `register_vehicle` (the constant `world_host_api`, {1, 0}, which the header of every `0x05xx`–`0x08xx` message carries, [02 §4](02-communication.md#4-message-framing)): a major mismatch is refused, and minor additions follow the append-only rule ([02 §4](02-communication.md#4-message-framing)). The sensor payload format of each kind is stable within a major version; new kinds, models and requests are capabilities advertised in `world_describe`, not version checks. A host drives exactly one vehicle; several would need a new major version (D-239). Sensor-model parameters are versioned by their schemas, like driving-model parameters.

## 9. `capture`

A one-shot, read-only sensor query against the **committed** state, for the Workbench and offline tools (D-242):

- **Request**: `kind`, `model`, a `world` pose (the binding is always `world`), `kind_parameters`, `parameters`, and `recorded_frame` (optional: also return the recorded frame of that sensor at that time, for the sensor check, [05 §8.5](05-world.md#85-sensor-checks)).
- **Reply**: the sample's header, a `capture_id`, and the keys `…/capture/{capture_id}/sample` and, if asked, `…/capture/{capture_id}/recorded` from which to fetch the payloads (bulk reply class; large results are never in the reply). The World keeps a capture's results until the next `capture` or `unload`.
- **Not for hosts**, so a host's inputs stay its fixed subscriptions and its requests. A request doesn't say who asks, so like the `tile` fetch (§7.1) this relies on a trusted LAN: the Driver Host doesn't offer it. Results are marked non-lockstep, belong to no step's commit, and come from the same sensor models as subscriptions.
- Uses: checking the sensor models against recorded frames, "what would it see from here", and views from another vehicle's current pose.
