# Splitting the Driver: World + Driver Host (elaborated proposal)

| | |
|---|---|
| Status | **Proposal, decisions made**: every decision is recorded in §14 and [world doc §7.3](idea-world.md#73-decisions). It changes nothing in `docs/design/` or `docs/tasks/`; the design documents are written from it (§13). |
| Source | [`idea-driver.md`](idea-driver.md) |
| Companion | [`idea-driver-world-api.md`](idea-driver-world-api.md): the world query API and its transport options |
| The world | [`idea-world.md`](idea-world.md): how a dataset (cameras, lidar, IMU, GNSS) becomes the **geo-referenced triangle-mesh world** that every run takes place in. This document is the run-time side of that idea. |
| Read with | [00](design/00-overview.md), [01](design/01-system-architecture.md), [02](design/02-communication.md), [03](design/03-simulation-core.md), [04](design/04-scenario-and-dataset.md), [05](design/05-driver.md), [08](design/08-scene-management.md), [12](design/12-workbench.md), [99](design/99-decisions-and-open-questions.md) |

This document expands the notes in `idea-driver.md`, checks them against the current design, lists what the notes leave open, and lays out the options for each decision with the outcome (**Decision**) next to them. Section references like `02 §6.2` point into `docs/design/`.

The applications are the **World**, the **Driver Host** (in the protocol simply a *host*) and the **Workbench**, the former Visualizer (§6).

---

## 1. Summary

### 1.1 Purpose: a visual workbench for driving models

Avis is a tool for **developing** driving models, and the way a developer judges a model is by **looking at it drive**: a human watches the vehicle, what its sensors delivered, what the model believed and what it planned, steps through the moments that look wrong, changes something, and runs again. Avis doesn't score models, and it doesn't compare them against a recorded reference. That matches [00 §1](design/00-overview.md#1-purpose) (*developing and demonstrating*, evaluation deferred), and this proposal takes it one step further: there is **no ego vehicle and no shadow vehicle** any more.

The world the models drive through is **built from a real dataset**: camera images, lidar, IMU and GNSS are converted offline into a **geo-referenced 3D world made of triangles** ([`idea-world.md`](idea-world.md)). That mesh is the basis for everything at run time: vehicles travel on its drivable surface, their sensors sense it, contacts are checked against it, and the Workbench shows it.

Today a model drives a *shadow vehicle* next to the recorded *ego vehicle*, and sensor data comes from the recording (D-02, [00 §5](design/00-overview.md#5-glossary)). That setup exists to replay recorded sensors and to show how far the model drifts from what the human driver did ([08 §8.2](design/08-scene-management.md#82-trails), Q-08). Under this proposal:

- A **vehicle** is simply a vehicle driven by a model in a host. Each host owns exactly one (§10.3); nothing in the World drives "the" vehicle.
- A **recording becomes a world**: the triangle mesh of the street, the recorded moving objects as actors with their tracks, and the recorded drive as a **route** a model may follow. The recording vehicle itself doesn't appear in the simulation.
- **Sensor data is produced at the vehicle's pose**, wherever the model drives it, by sensor models that work against the mesh (§7.2).
- The Workbench's job grows from "show the scene" to **"help a human see what the model did and why"**: sensor views, belief overlays, model debug drawing, plots, a timeline and pausing on the moments that matter (§9).

### 1.2 Overview

| Today ([01 §2.3](design/01-system-architecture.md#23-split-of-concerns)) | Proposed |
|---|---|
| 2 processes: Workbench, Driver | 3 kinds of process: Workbench, World, one or more Driver Hosts |
| Workbench owns the clock and the scenario file; the Driver owns the world state, replays data, runs perception, the vehicle model and the shadow vehicle | Workbench keeps the clock and the scenario file and becomes the inspection tool. **World** owns the simulation and the world state: it loads the mesh world built from a dataset, moves its actors, and answers sensor queries against the mesh. **Driver Host** runs the driving models and owns the pose of its vehicle. |
| Open-loop replay: recorded sensors at the recorded ego's poses (D-02) | Closed loop in a mesh world built from the recording: vehicles drive on the mesh, and sensors are simulated against it at each vehicle's pose |
| Lockstep Workbench ↔ Driver ([02 §6](design/02-communication.md#6-lockstep-protocol)) | Two-level lockstep: Workbench → World → Hosts. The World only advances on a Workbench pulse and never advances a host on its own. |
| The Driver hands sensor samples to plug-ins in-process ([05 §5.3](design/05-driver.md#53-c-interface-avis_pluginh-abridged)) | Hosts **subscribe** to sensors on the World through a standard sensor-suite API (observer pattern), once at load for the whole run. Samples come back each step. |
| `driver.yaml` + the scenario's `driver:` section | `world.yaml`, `driver_host.yaml`, and a scenario that references a world setup and one host setup per host (§5) |

What stays: the Zenoh wrapper, framing and serializer ([02 §1](design/02-communication.md#1-library-component-avisnetwork), [02 §4](design/02-communication.md#4-message-framing)), the scene stream message set ([02 §5.8](design/02-communication.md#58-scene-stream)), the inactivity-timeout rule ([02 §6.2](design/02-communication.md#62-rules) rule 5, D-59), the virtual clock and silent slowdown ([03](design/03-simulation-core.md)), the determinism rules ([03 §6](design/03-simulation-core.md#6-determinism-rules)), the sequence pack ([04 §4](design/04-scenario-and-dataset.md#4-sequence-pack-format)), and the fault firewall and debug mode ([05 §6](design/05-driver.md#6-fault-isolation), [05 §8](design/05-driver.md#8-debug-mode)), now around driving models built into the Driver Host. The plug-in C ABI goes ([05 §5](design/05-driver.md#5-plug-in-sdk), §11).

Timing is good. The Workbench's Part B (scene stream, lockstep, scenario editing: [tasks/12](tasks/12-workbench.md) Part B, [13](tasks/13-network.md), [14](tasks/14-simulation-core.md), [15](tasks/15-scenario.md)) isn't implemented yet, and `apps/driver/` is still the prototype that [05 §2](design/05-driver.md#2-process-structure) says gets reworked. Splitting now costs design work. Later it would cost rework too.

```mermaid
flowchart LR
    user(["Developer<br/>(watches, pauses, steps)"]) --> workbench
    subgraph gpu["GPU workstation"]
        workbench["Workbench<br/>clock, scenario, inspection"]
    end
    subgraph sim["Simulation server (or same PC)"]
        world["World<br/>simulation owner, world state,<br/>recorded scene + actors, sensor models (GPU)"]
        pack[("World asset packs<br/>geo-referenced mesh tiles")]
    end
    subgraph compute["Model compute (or same PC)"]
        host_a["Driver Host A<br/>driving model, vehicle A"]
        host_b["Driver Host B (later)<br/>vehicle B"]
        plugins[["Driving model<br/>(built in)"]]
    end
    workbench -- "control + clock pulse (step k)" --> world
    world -- "world scene stream, step_result" --> workbench
    world -- "step k, sensor samples" --> host_a
    host_a -- "vehicle pose, sensor subscriptions" --> world
    world -.-> host_b
    host_a -. "belief + debug stream (direct, §10.8)" .-> workbench
    world --- pack
    tools["Offline conversion<br/>dataset → mesh world"] --> pack
    pack -. "mesh tiles by hash" .-> workbench
    host_a --- plugins
```

---

## 2. Responsibilities

### 2.1 Split of concerns

| Concern | Workbench | World | Driver Host |
|---|---|---|---|
| Simulation clock, step authority, speed | **Owner** (unchanged, D-36, [02 §6.2](design/02-communication.md#62-rules) rule 3) | Follower of the Workbench; **leader** of the hosts | Follower of the World |
| Scenario file | **Owner**: opens, edits and saves the scenario and the files it references; sends each file's content to its application | Receives the world setup | Receives its host setup |
| Simulation state (actors, map, ground, time) | Shows it | **Owner** | Sees only what its sensors, world services and privileged queries return |
| Pose of a hosted vehicle | Shows it | Stores the reported pose, uses it for sensors and contacts, never moves it | **Owner** (the driving model computes it, §7.4) |
| World and dataset access | Loads world mesh tiles by hash for display ([world doc §6.4](idea-world.md#64-the-workbench-and-the-world-mesh)); never reads recordings (D-36) | **Owner** of the loaded world (world asset packs); reads sequence packs only for sensor checks and recorded frames (§10.9) | None |
| Sensor models | Shows what they delivered (§9.2) | **Runs** them, at the hosted vehicles' poses | Declares the sensor rig, consumes the samples |
| Perception, planning, control | Shows belief, plans and debug drawing (§9) | Optional perfect perception on request (`ideal_objects`, §10.9) | **Runs** them |
| Vehicle motion (dynamics) | — | Geometric contact checks only, no physics (§8.1) | Inside the driving model, its own implementation detail (§7.4) |
| Time navigation (pause, step, resume; no rewinding, §9.3) | **Owner** | Follows (restart) | Follows |
| Rendering | Yes | Headless, but on a GPU: ray-traced lidar, later rasterised cameras ([world doc §6.2](idea-world.md#62-where-sensor-simulation-runs)) | No (headless) |

### 2.2 World

The World is the **owner of the simulation**: a headless process that holds the authoritative world state (the mesh world, every actor on it, routes) and advances it by one fixed step each time the Workbench pulses it.

On each pulse `step k` it:
1. advances the world-owned actors to `t_k` (actors replayed along their recorded tracks, scripted actors later);
2. **propagates** the step to every bound Driver Host and collects their vehicle poses (the order is the main design choice of §3.2);
3. produces the sensor samples the hosts subscribed to, at the poses and parameters they gave;
4. detects contacts between hosted vehicles and the world (reported, never resolved, §8.1);
5. diffs its world state and publishes the **world scene stream** to the Workbench ([02 §5.8](design/02-communication.md#58-scene-stream));
6. replies to the Workbench with one `step_result` that covers itself and every host (§10.1).

It takes over these parts of today's Driver: pack reading and prefetch, now of mesh tiles ([05 §3.1](design/05-driver.md#31-sensor-replay)), the ground (now from the mesh), boxes (now actor tracks) and the oracle ([05 §4](design/05-driver.md#4-built-in-perception-ground-truth-oracle), now the `ideal_objects` request), `describe` ([02 §5.2](design/02-communication.md#52-describe)), whose data catalogue becomes the list of worlds the World can serve, the choice of the run's coordinate frame (today the run origin, [04 §4.4](design/04-scenario-and-dataset.md#44-coordinate-frames-and-precision); now the run frame, §10.9), and `step_count` / `end_of_data` ([02 §5.4](design/02-communication.md#54-load_scenario)), which now mean the end of the recorded actor tracks or the scenario's duration (§7.3). Replaying recorded sensor streams to the model is dropped (§7.2).

### 2.3 Driver Host

The Driver Host runs in its own process, separate from the Workbench and the World. It hosts one of the user's driving models (§11) and **owns the pose of its vehicle**. Per step it receives the step pulse and its sensor samples from the World, runs the model (perception, planning, control and its own motion, however the model splits them), and reports the resulting vehicle state back.

It takes over: the fault firewall, debug mode and parameter schemas ([05 §6](design/05-driver.md#6-fault-isolation), [§8](design/05-driver.md#8-debug-mode), [§5.8](design/05-driver.md#58-parameter-schema)), now for driving models compiled into the host (§11); plug-in loading and the C ABI ([05 §5](design/05-driver.md#5-plug-in-sdk)) don't carry over; and the publication of what the model thinks and does: perceived objects, belief geometry, trajectory, `control.*` / `planner.*` properties ([05 §3.4](design/05-driver.md#34-world-state-and-scene-publishing)), and the model's own debug drawing and signals (§9.4).

### 2.4 What changes for the Workbench

Little in rendering, a fair amount in Part B, and a new emphasis on inspection (§9):
- It connects to a **World** instead of a Driver. Discovery, `describe`, `connect` and the lockstep coordinator ([02 §2](design/02-communication.md#2-zenoh-topology-and-discovery), [02 §6](design/02-communication.md#6-lockstep-protocol)) are the same pattern against a different key expression.
- It must also know which hosts take part (§4).
- The scene comes from more than one publisher (World + each host's belief and debug stream), so the commit rule of [02 §6.3](design/02-communication.md#63-scene-stream-sequencing-and-commit) needs one range per source (§10.8).
- The Driver panel ([12 §6](design/12-workbench.md#6-panels-and-controls)) becomes a World panel plus one panel per host, with sensor views, debug layers, plots and a timeline (§9).

---

## 3. Clock and lockstep chain

### 3.1 The chain

The notes ask for a clock signal from the Workbench to the World, which propagates it downstream, everything in lockstep. That fits [02 §6.2](design/02-communication.md#62-rules) rule 1 (one step in flight) and rule 3 (the Workbench owns time): the World becomes the Workbench's only lockstep partner, and is itself the lockstep coordinator for the hosts.

```mermaid
sequenceDiagram
    participant V as Workbench (clock)
    participant W as World
    participant H as Driver Host(s)
    V->>W: step k (t_k, Δt)
    W->>W: advance world actors to t_k
    W->>H: phase 1: advance k
    H-->>W: vehicle state at t_k
    W->>W: place vehicles, contacts, compose state k
    W->>H: phase 2: sensor samples at t_k
    H->>H: perceive, plan, control (for (t_k, t_k+1])
    H-->>W: done k (+ belief stream range)
    W-->>V: scene stream k, step_result k (all ranges)
```

### 3.2 Order inside one step: who goes first?

A sensor sample at `t_k` must see every vehicle at `t_k`, including the host's own, but the host only knows its pose at `t_k` after integrating the command it chose earlier. The notes don't fix this order, and it determines latency and parallelism.

| Option | How | Pros | Cons |
|---|---|---|---|
| **A. Two phases per step** | Phase 1: every host integrates its last command over `(t_{k−1}, t_k]` and reports `pose_k`. Barrier. World composes state `k`. Phase 2: World sends samples at `t_k`; hosts perceive and decide the command for the next interval. | Sensors always see the current poses of all vehicles. Clean causality: sense at `t_k` → act on `(t_k, t_{k+1}]`. Works for many hosts. | Two round trips per step. |
| B. One phase, sense first | World sends samples of state `k−1` (poses from the previous step); hosts decide and integrate to `pose_k` in one call. | One round trip. | Sensors lag one step behind the other vehicles' poses. With many hosts each sees the others one step late. Muddy semantics. |
| C. One phase, act first | The host reports `pose_k` and in the same reply asks for nothing; samples for `t_k` arrive with `step k+1`. | One round trip, correct poses. | The model always gets data one step late (one `Δt` of artificial latency). Fine at 20 ms, but it's a hidden constant in every model. |

**Decision: A.** It's the only option where "the world as sensed at `t_k`" means the same thing for every host, and it's also the easiest to explain when a human steps through a run: at step `k` the Workbench shows the vehicles, the samples and the decision that belong together. The second round trip is cheap on loopback and a LAN (sub-millisecond to a few ms against a 20 ms step), and silent slowdown ([03 §4](design/03-simulation-core.md#4-tick-loop)) absorbs it anyway. The choice is reversible inside the World–host protocol without touching the Workbench.

With A, the host-side contract becomes a pair of calls per step, `advance(Δt) → vehicle_state` and `observe(samples) → belief`. The driving model answers both: in `advance` it moves its vehicle by its own motion model over the interval, in `observe` it perceives and decides. That replaces today's pipeline, where the Driver's shadow vehicle integrates a control command and `perceive` → `step` produce it ([05 §3](design/05-driver.md#3-step-pipeline)).

### 3.3 Silent slowdown and timeouts through two hops

- A slow host slows the World's step, which slows the Workbench's commit. Silent slowdown works unchanged end to end ([03 §4.2](design/03-simulation-core.md#42-algorithm-simulation-thread)).
- The inactivity rule ([02 §6.2](design/02-communication.md#62-rules) rule 5, D-59) must hold over two hops. The World's `world_status` heartbeat (the successor of `driver_status`, [02 §5.11](design/02-communication.md#511-driver_status-pubsub-best-effort)) reports its own phase **and** which hosts it is waiting for, with their last heartbeat age. The Workbench then shows *"Waiting for host-a: advance, 12 s"*. Failures are in §10.1.

---

## 4. Sessions, discovery and binding

[02 §2](design/02-communication.md#2-zenoh-topology-and-discovery) binds one Driver to one Workbench session. With three roles, someone has to put the hosts together with the World.

| Option | How | Pros | Cons |
|---|---|---|---|
| **A. The Workbench binds everything** | Scouting finds Worlds and Hosts (different key prefixes). The user picks one World and the hosts for the scenario. The Workbench sends `connect` to each, all with its session id; then `load` to the World names the host ids it must wait for. | One owner of the session (as today, A-53). The scenario names the hosts. The UI shows everything in one dialog. | The Workbench talks to hosts for binding and loading, not only the World. |
| B. Hosts register with a World | A host is configured with a World id and announces itself; the World lists registered hosts in `describe`. | Hosts can be started anywhere and "just join". | Two places decide the run's makeup (host configs and scenario). Harder to make reproducible. |
| C. The World binds hosts | The Workbench binds the World only; `load` lists host ids, and the World scouts and connects them. | The Workbench knows only the World. | The World now needs scouting, UI-facing errors for hosts travel through it, and model catalogues for the editor must be relayed. |

**Decision: A.** It keeps the existing ownership rule (the Workbench is the session owner, the others never initiate, [02 §2](design/02-communication.md#2-zenoh-topology-and-discovery)) and the scenario editor needs each host's model catalogue (from its `describe`, [12 §6.1](design/12-workbench.md#61-editing-workflow)) anyway. After binding, the World drives the hosts' steps; the Workbench never sends `step` to a host.

Suggested key expressions (extending [02 §3](design/02-communication.md#3-key-expressions)):

| Key expression | Purpose |
|---|---|
| `avis/world/{world_id}`, `avis/host/{host_id}` | Liveliness, bound or not |
| `avis/world/{world_id}/rpc/{describe,connect}`, `avis/host/{host_id}/rpc/{describe,connect}` | Before binding |
| `avis/{session}/world/{world_id}/rpc/{load,step,unload,…}` | Workbench → World control |
| `avis/{session}/host/{host_id}/rpc/{load,unload}` | Workbench → Host configuration (no `rescan`: models are built in, §11) |
| `avis/{session}/host/{host_id}/rpc/{advance,observe}` | World → Host lockstep |
| `avis/{session}/world/{world_id}/sensor/{host_id}/{sensor_id}` | Sensor samples (see the API document) |
| `avis/{session}/world/{world_id}/scene/*`, `avis/{session}/host/{host_id}/scene/*` | World and belief/debug scene streams |

---

## 5. Independent configuration

The notes ask that the two applications' configurations be independent. There are two layers to separate, and today's design already separates them for one application ([01 §7](design/01-system-architecture.md#7-configuration)): **application configuration** per machine, and the **scenario** per run.

### 5.1 Application configuration (per machine)

Fully independent files, each with only what that process needs:

| File | Contents |
|---|---|
| `world.yaml` | `world_id`, world asset roots and dataset roots (moved from `driver.yaml`), Zenoh, runtime, logging, `lockstep: { host_communication_timeout, long_step_notice }` for its side of the chain |
| `driver_host.yaml` | `host_id`, Zenoh, runtime, logging, `debug`, `watchdog` (moved from `driver.yaml`) |
| `workbench.yaml` (formerly `visualizer.yaml`) | Renamed with the application (§6.3); otherwise unchanged except naming (`world` instead of `driver` where it appears), plus inspection settings such as which markers pause the run (§9.5) |

Neither file references the other. A host never needs a dataset root, and a World never needs model code.

### 5.2 Run configuration (the scenario)

Today the scenario's `driver:` section mixes model choice with sensor choice and shadow-vehicle dynamics ([04 §2.2](design/04-scenario-and-dataset.md#22-schema-version-1)). Three ways to make it independent:

| Option | Shape | Pros | Cons |
|---|---|---|---|
| **A. One scenario, independent sections** | `world:` (the mesh world, time window, actors, routes, spawn points, available sensor models) and `hosts: [ {id, vehicle, sensors, models…} ]`. The Workbench sends `world:` to the World and each `hosts[i]` to its host. Sections reference each other only by stable names (host id, spawn name, route name). | One file is still the whole run (D-36: the Workbench opens, edits, saves a run). Each application validates only its section. | The schema grows. |
| B. Scenario references per-application files | The scenario names a `world` file and one `host` file per host. | Files can be swapped (same world, different model). | A run is several files; portability and saving get harder. |
| C. Hosts configure themselves | The host's own config chooses its models; the scenario holds only the world. | Maximum independence. | The run isn't reproducible from the scenario alone; the editor can't edit models. |

**Decision: B, a scenario that references one file per application.** A run is three kinds of file, each with a type key on its first line so no file is mistaken for another:

| File | Type key | Contents | Sent to |
|---|---|---|---|
| **Scenario** | `avis_scenario: 2` | The run itself: `simulation:` (step, seed, duration), the world setup it uses, the hosts it uses, and what ties them together: each host's spawn and route, by name. Plus `visualization:` | Read by the Workbench |
| **World setup** (`worlds/*.yaml`) | `avis_world_setup: 1` | The mesh world (world asset pack, time window), actors, routes, spawn points | Its content to the World |
| **Host setup** (`hosts/*.yaml`) | `avis_host_setup: 1` | The vehicle (its **contact mesh** and optional **display model**, §8.1), its **sensors**, the driving model and its parameters, the `privileged` switches ([API §4.3](idea-driver-world-api.md#43-world-services-and-privileged-queries)) | Its content to its host |

A host setup names no world, spawn or route, so the same model with the same sensors can drive in any world; the scenario puts it somewhere. The host declares its sensors, not the World: they're a property of the vehicle and the model that needs them, and the World only says which sensor *models* it can serve. A sketch:

```yaml
# scenarios/lane_follower_0000.yaml
avis_scenario: 2
simulation: { timestep: 20ms, random_seed: 42, duration: recorded }   # or e.g. 120s (§7.3)
world: { setup: ../worlds/kitti360_0000.yaml, hash: 3f9c…a1 }
hosts:
  - { id: host-a, setup: ../hosts/lane_follower.yaml, hash: 77d0…5e, spawn: start, route: recorded_drive }
visualization: { … }                    # unchanged, plus default debug layers and plots (§9)
```

```yaml
# worlds/kitti360_0000.yaml
avis_world_setup: 1
asset: { pack: kitti360_2013_05_28_drive_0000, frames: { start: 250, end: 1450 } }   # mesh world built from the dataset
actors: { recorded: true, parked: true }        # recorded actors on the mesh; parked ones stationary (§7.2)
routes:  [ { name: recorded_drive } ]           # stored in the world asset pack (§7.3)
spawns:  [ { name: start, on_route: recorded_drive, at: 0m } ]
```

```yaml
# hosts/lane_follower.yaml
avis_host_setup: 1
vehicle: { contact_mesh:  { file: ../vehicles/compact_car_contact.glb, hash: 9b21…c4 },   # in the vehicle frame (§8.1)
           display_model: { file: ../vehicles/compact_car.glb, hash: 51ae…07 } }          # optional, for cameras and the Workbench
# no dynamics section: how the vehicle moves is part of the driving model (§7.4)
sensors:
  - { name: roof_lidar, kind: lidar,    model: raycast_mesh,   mount: [0.8, 0, 1.73, 0, 0, 0] }
  - { name: gnss,       kind: gnss_imu, model: ideal_gnss_imu }
model: { name: example_lane_follower, parameters: { target_speed: 8.0, wheelbase: 2.71, objects: ideal_objects } }   # one built-in model per host, by name (§11); it asks the World for ideal_objects (API §4.3)
```

**Rules that keep a run reproducible across several files:**
- **Content travels, not paths.** The Workbench reads every file and sends the world setup's content to the World and each host setup's content to its host. World and hosts never need access to the Workbench's disk, as today.
- **Paths** in any of these files are relative to the file that contains them: a scenario's paths to the scenario, a host setup's (its contact mesh) to the host setup. Each referenced file is pinned by its own hash in the file that names it.
- **Hashes pin the parts.** On save, the scenario records each referenced file's content hash. On open, the Workbench compares them: a file that changed since the scenario was saved (for example a host setup that another scenario also uses) is shown as changed, and the run proceeds only after the user accepts the new version, which updates the hash on the next save.
- **Later, saved runs** (§10.2) store the hashes too and embed copies of every file the scenario references, directly or through a host setup, so they stay self-contained after the files have moved on.
- **Editing and sharing.** The editor ([12 §6.1](design/12-workbench.md#61-editing-workflow)) shows the scenario, the world setup and each host setup as tabs; *Save* writes every changed file. **Export run** writes the scenario and every file it references into one folder, with paths rewritten, so a run can be handed to a colleague as one unit.

Consequences for the current design: [04 §2.2](design/04-scenario-and-dataset.md#22-schema-version-1) gets a scenario schema version 2 and two new file types; validation ([04 §2.3](design/04-scenario-and-dataset.md#23-validation)) checks the world setup against the World's catalogue, each host setup against its host's model catalogue, and the scenario's spawn and route names against the world setup.

---

## 6. Names

"World" collides with the glossary: [00 §5](design/00-overview.md#5-glossary) defines **world state** as *the Driver's* model of what it knows, which in the new split is the host's **belief**, while the World application would hold the simulation's state. That glossary entry therefore splits into *world state* (owned by the simulation application) and *belief* (owned by a host). "Driver" was also overloaded in the code: `visualizer_driver` was the Workbench's composition root (now `workbench_root`, §6.3), `rhi::completion_driver` is an RHI view (D-93), and GPU drivers are everywhere in the RHI documents.

Avis is Latin for *bird*, which gives a theme if you want one.

### 6.1 The world application

| Name | Reasoning |
|---|---|
| **World** | Plain and obvious, matches CARLA/LGSVL vocabulary. Needs the glossary split above. |
| **Stage** | The place where actors perform; the Workbench is the audience and the director's clock. Fits a tool whose point is *watching* models perform. No clash with "world state". Short CLI name (`avis_stage`). |
| **Arena** | Same idea as Stage with a hint of competing agents (multiple hosts). Slightly gamey. |
| **Aviary** | On theme: the enclosure that houses the birds (the drivers). Memorable, but you have to explain it once. |
| **Environment** | Accurate and common in RL (an *environment* is stepped by an *agent*). Long, and "environment" already means the sky/sun settings in the scenario ([04 §2.2](design/04-scenario-and-dataset.md#22-schema-version-1) `visualization.environment`). |
| **Simulator** | Says what it does, but too generic: the Workbench also "simulates" in users' minds, and the clock lives there. |

**Decision: World** (`apps/world/`, `avis::world`, `AVIS_WORLD`, executable `world`), the name these documents already use. The glossary splits accordingly: *world state* is the simulation's state, owned by the World, and a host's model of what it knows is its *belief*. In writing, "the World" (capitalised) is the application; "the world" is the mesh world it holds.

### 6.2 The driver-host application

| Name | Reasoning |
|---|---|
| **Pilot** | Short, active; the thing that drives. The driving models become *pilot modules* or stay *models*. No clash with any existing identifier. Bird-adjacent. |
| **Cockpit** | The place where the driving happens and models sit, i.e. the *host*. Pairs well with World. |
| **Agent Host** | The RL/robotics term: a host for agents. Precise, but less friendly. |
| **Driver Host** | Your working name. Clear, but keeps the overloaded "driver". |
| **Nest** | On theme with Aviary: where the fledgling models are raised. Cute, but says nothing about driving. |
| **Ego** | With the recorded ego vehicle gone (§7.2), the word is free again, and "ego" is what robotics calls the vehicle a model drives. But it names the vehicle, not the process, and several hosts means several egos. |

**Decision: Driver Host**, the working name, kept: clear about what it does, and already used throughout. In code it's `apps/driver_host/`, `avis::driver_host`, `AVIS_DRIVER_HOST`, executable `driver_host` (following the Workbench's naming, §6.3), replacing today's `apps/driver/` prototype; the plug-in SDK target `AVIS_DRIVER_SDK` goes with the plug-ins (§11). The protocol keeps the generic role word **host** (`host_id`, `avis/host/*`): the World speaks to hosts, and the Driver Host is Avis's host implementation, so a model running as its own process (§11 C) is a host too. The overloaded word is defused on the other side: the Workbench's composition root becomes `workbench_root` (§6.3).

### 6.3 The Visualizer becomes the Workbench

The pivot to a visual development tool (§1.1) changes what the Visualizer is for: it no longer only shows a scene, it's where a developer **works on a driving model**: edits the scenario, runs it, pauses and steps, reads sensor views, debug layers and plots, changes parameters and runs again (§9). It's renamed to **Workbench**; the rename has been done in code, CMake and documents (commit `bc6b61da`).

| | Before | After the rename (done) |
|---|---|---|
| Application | Visualizer | **Workbench** |
| Executable, CMake target, QML module | `visualizer`, `AVIS_VISUALIZER`, `Avis.Visualizer` | `workbench`, `AVIS_WORKBENCH`, `Avis.Workbench` |
| Code | `apps/visualizer/`, `avis::visualizer::*`, `AVIS_VISUALIZER_*` include guards | `apps/workbench/`, `avis::workbench::*`, `AVIS_WORKBENCH_*` |
| Composition root | `visualizer_driver` (`apps/visualizer/visualizer_driver.h`) | `workbench_root`, which also frees the overloaded word "driver" (the code already uses it: `apps/workbench/workbench_root.h`) |
| Configuration | `visualizer.yaml` | `workbench.yaml` (§5.1) |
| Design document, tasks | `12-visualizer.md`, `tasks/12-visualizer.md` | `12-workbench.md`, `tasks/12-workbench.md` |

Why **Workbench**: it says what the application is for (a place to build and examine models), it's neutral about the rendering inside it, and it doesn't collide with anything in the code or the glossary. It fits next to World (§6.1) and Driver Host (§6.2). The renderer, the render graph and the RHI keep their names: they're library components that the Workbench and the headless World ([world doc §6.2](idea-world.md#62-where-sensor-simulation-runs), from milestone 1 for the GPU lidar) both use.

It was done as one mechanical commit before the Part B tasks start, while Part A's code was still one application folder (§13, M1).


---

## 7. Vehicles, poses and the dataset

The notes say the Driver Host, or its models, own the vehicle's pose. With the ego and shadow vehicles gone, that rule is also the whole story: a hosted vehicle goes wherever its model drives it, and the World makes the world, sensors included, follow.

### 7.1 What pose ownership means for the World

- The World **never integrates** a hosted vehicle. Each step it receives `{pose, velocity, angular_velocity, acceleration, steering, discontinuity}` (today's `vehicle_state`, [02 §5.8.3](design/02-communication.md#583-vehicle_state)) and places the vehicle there.
- It **validates** the report: finite numbers, unit quaternion, and a jump only when `discontinuity = 1`. A violation is a host fault (`host_fault`), not a silent correction.
- Collisions are **detected and reported, never resolved** (§8.1): the World can't push a vehicle back, because it doesn't own the pose. What a contact does to the vehicle, if anything, is the driving model's business.
- **Spawning** is the one place the World speaks first: at load it gives each host an initial state from the scenario's spawn point (§7.3). That becomes the model's `reset(initial_state)` ([05 §5.3](design/05-driver.md#53-c-interface-avis_pluginh-abridged)).
- **Ground height** moves out of reach: today the shadow vehicle samples the ground tiles in the Driver ([05 §3.3](design/05-driver.md#33-shadow-vehicle)). A driving model that computes its own motion needs the ground, which is now the mesh's ground faces, from the World. Options in §8.2.

### 7.2 Using a recording without an ego vehicle

KITTI-360's sensor data only exists **at the recording vehicle's poses and times**. That's why today's design replays the recording open loop and lets the model drive a ghost (D-02, A-28). Once a model's vehicle can be anywhere, recorded camera images and lidar sweeps can't be its sensor input: they show the street from where the recording car was, not from where the model is. So the recording changes role, from sensor source to **the material the world is made of**. It's converted offline into a mesh world ([`idea-world.md`](idea-world.md) §1.1):

| From the recording | Becomes, in the mesh world |
|---|---|
| Lidar sweeps and fused point clouds ([04 §4.6](design/04-scenario-and-dataset.md#46-point-cloud-tiles-avt-avp)), poses, GNSS/IMU | **Geo-referenced triangle-mesh tiles**: the street that vehicles drive on, that sensors sense, and that the Workbench shows |
| Semantic labels, lidar intensities | Per-face classes (which faces are drivable), reflectivity |
| Camera images | Textures on the mesh, for camera simulation and for the Workbench |
| Dynamic 3D boxes with tracks (cars, cyclists, pedestrians) | **Recorded actors**, moved along their tracks on the mesh by the World. They don't react to the hosted vehicles; contacts with them are shown, not prevented (§8.1). |
| Parked cars, bicycles and other objects of a movable class | **Stationary actors**, never part of the static mesh ([world doc §4.1](idea-world.md#41-removing-what-moves-and-what-could-move)). A world setup can keep them (the default), leave them out, or replace them, so the same street can be tried with and without parked cars. |
| The recording vehicle's poses | A **route** (§7.3), and the place to spawn. Not a vehicle. |
| Recorded frames, kept as they are | A visual check of the sensor models (§9.6). Not model input. |

Today's point-cloud tiles, ground tiles and static boxes are **conversion inputs**; the World doesn't use them at run time. What the hosted vehicle senses is produced against the mesh, at its pose. Options for the next iteration:

| Option | Sensors available | Pros | Cons |
|---|---|---|---|
| **A. Synthetic against the mesh** | `raycast_mesh` lidar (rays against the mesh triangles and actor boxes), `ideal_gnss_imu` (the vehicle's own state, optional noise); `rasterized_camera` once the World can render ([world doc §6.2](idea-world.md#62-where-sensor-simulation-runs)). Objects come from the privileged `ideal_objects` request instead of a sensor (actors relative to the vehicle, occlusion by the mesh, [API §4.3](idea-driver-world-api.md#43-world-services-and-privileged-queries)) | Correct at any pose. No ego concept anywhere. One representation for driving, sensing and viewing. | Needs the first mesh world before the first run ([world doc §8](idea-world.md#8-roadmap) R1). Cameras wait for headless rendering in the World. |
| B. Approximate recorded sensors | A: plus the nearest recorded frame, re-projected to the vehicle's pose, flagged `degraded` with the offset | Gets camera images in front of the model before camera simulation exists. | Occlusion and perspective are wrong as soon as the vehicle leaves the recorded path; it quietly brings the recorded vehicle back as a hidden reference. |
| C. A recorded-trajectory model | A plain driving model, `recorded_trajectory`, that outputs the recording's poses. With it, the World may serve exact recorded frames. | Lets a developer check the world, the sensors and their perception module on real data, visually. No special vehicle in the World: it's just a model. | Only meaningful with that one model. |

**Decision: A + C.** Synthetic sensors against the mesh are the basis, and `recorded_trajectory` is a built-in example model for perception work on real recorded frames. B is the tempting shortcut, and it's the one that reintroduces the ego vehicle through the back door, so leave it out. This changes A-28 (no synthetic sensors) from "out of scope" to "required", and closed loop ([00 §3](design/00-overview.md#3-scope-of-iteration-1), out of scope today) becomes the only mode.

### 7.3 Spawning, routes and run length

Without the recorded ego, three things it used to provide need a home:

- **Where a vehicle starts**: named **spawn points** in the world setup (§5.2), assigned to hosts by the scenario, either a world pose on the drivable surface or a distance along a route. For a KITTI-360 run, "the start of the recorded drive" is the obvious default.
- **Where a model should go**: a **route**, a polyline with optional speed hints, offered to the host as a world service (§8.3) and to the Workbench as world geometry. For KITTI-360 the recorded drive is the natural route, since there's no HD map; it's just a path, not a reference to measure against. Later routes come from a map or are drawn in the editor.
- **When the run ends**: today `end_of_data` is the end of the recording. Now it's the scenario's `duration`, defaulting to the recorded time window (when the recorded actors' tracks end). After their tracks end, recorded actors disappear; the static world stays.

### 7.4 Who computes the motion: the model

The notes allow the host or its models to own the pose. Today the Driver integrates the model's control command with a kinematic model or a physics engine ([05 §3.3](design/05-driver.md#33-shadow-vehicle), A-01, A-12). This proposal takes vehicle motion out of the Avis suite entirely: **how a vehicle moves is an implementation detail of the driving model.** Avis ships no physics engine and no vehicle-dynamics module.

| Option | How | When it fits |
|---|---|---|
| **A. The model owns the pose** | The driving model reports its vehicle state in `advance` (§3.2), computed however it likes: a kinematic bicycle in its own code, a physics engine it links itself, a learned model, or a trajectory it follows exactly. The host just relays it. | Every model. Keeps Avis free of physics and keeps the model's motion assumptions visible in the model's own code. |
| B. The host offers a motion helper | The Driver Host ships a small, optional kinematic integrator (no physics engine) that a model may call, so simple models don't each re-implement a bicycle model. | Convenience for example and teaching models. It's library code the model chooses to use, not a host stage. |
| C. A dynamics slot in the host | Dynamics as a separate plug-in kind that integrates a control command. | Only if many models want to share one motion model. Brings a vehicle-dynamics concept back into the suite. |

**Decision: A**, with **B** as a small helper in the Driver Host's model library at most. The World doesn't care: it receives a pose either way. Examples (`example_lane_follower`, `recorded_trajectory`) carry their own simple motion code. Consequences: the scenario loses `dynamics:` (§5.2), the model interface has no control command as a required output (the model may still publish its commands as `control.*` properties for inspection, §9.4), and the `semantics` capability is no longer needed for dynamics (D-51, [04 §3.1](design/04-scenario-and-dataset.md#31-what-is-used)).

---

## 8. Things the World must offer besides sensors

### 8.1 Contacts

The World knows every actor, so it's the natural place to notice contacts (today: `collision.*` properties on the shadow vehicle from the physics engine, [05 §3.3](design/05-driver.md#33-shadow-vehicle)). Decision: after placing the vehicles in phase 1, the World runs **plain geometric checks**, no physics engine, on the CPU BVH (§10.9):

- **Vehicle shape: a contact mesh supplied by the model.** Each host setup names a simplified, closed triangle mesh of its vehicle in the vehicle frame (rear-axle origin, x forward, z up), a glTF file with a triangle budget (for example 2 000), rigid, without moving wheels. It's pinned by hash like the other files (§5.2); the Workbench sends its content with the host setup, and the Driver Host hands it to the World at `load` with `register_vehicle` ([API §7](idea-driver-world-api.md#7-message-sketch-zenoh-the-chosen-transport)). A model may also generate it from its own parameters and report it at `load`. Its bounding box is what other hosts see as that vehicle's box in `ideal_objects`.
- **What sensors see of a hosted vehicle**: lidar rays and the occlusion test of `ideal_objects` hit the **contact mesh**. Cameras and the Workbench use an optional **display model**: a textured glTF in the same vehicle frame, named in the host setup, pinned by hash and handed to the World at `load` like the contact mesh. Without one, both draw the contact mesh in the class colour for cars. The World warns when the display model's bounds differ from the contact mesh's by more than a few centimetres, so what cameras show and what lidar and contacts use don't drift apart.
- **A vehicle's own sensors don't see their own vehicle** by default: their rays and renders skip it, as real lidars mask their own body. A sensor parameter `see_own_vehicle: true` turns it on, for example for a camera that should show the bonnet.
- **What it's tested against**: the mesh's **obstacle faces** only (everything that isn't ground: walls, poles, kerb sides), recorded and stationary actors' boxes, and other hosted vehicles' contact meshes, except across visibility groups (ghosts, §9.6). Actor meshes replace actor boxes once they exist.
- **Tolerance**: a fixed margin (for example 2 cm), so grazing a wall still counts.
- **Kerbs** are their own contact type, `kerb`, so climbing a kerb isn't reported as a crash. Leaving the drivable area is a separate timeline event, not a contact ([world doc §7.3](idea-world.md#73-decisions) row 8).
- **Reporting**: start and end events per contact pair, on the timeline and as `collision.*` properties in the scene stream (§9.5), and the current contacts to each host with phase 2. A two-second scrape is one marker, and pause on marker can stop on it.

Contacts are **reported, never resolved**: nothing pushes a vehicle anywhere. With recorded actors that don't react, contacts will happen; showing them clearly is more useful than preventing them.

### 8.2 Ground and map

A driving model that computes its own motion needs the ground height under its wheels (and its normal, for slopes). In a mesh world the ground is the mesh's **ground** faces: everything a wheel can stand on, of which the **drivable** faces (road, parking) are a subset ([world doc §1.1](idea-world.md#11-the-world-a-geo-referenced-triangle-mesh)).

| Option | Pros | Cons |
|---|---|---|
| **A. A `ground` query** on the World (a world service, §8.3): height, normal and surface class at a list of points (a ray cast down onto the ground faces, with the drivable flag in the answer), or the ground mesh in a corridor | The world stays the World's. Works with bridges and overpasses. The ground mesh of a corridor is small enough to fetch once at load. | A new API surface that isn't a sensor. |
| B. The host reads mesh tiles from the world asset pack | No new API. | Breaks "only the World owns the world"; the host needs asset roots and its own ray casting. |
| C. The World computes the vertical component (snaps reported poses to the ground) | Simple models. | Breaks pose ownership. |

**Decision: A**, with a **batched** per-point query as the default (all of a model's points, typically one per wheel, in one request per step, so one round trip per host per step) and the corridor ground mesh for models that need many dependent samples within a step and probe it themselves (§14 row 26). The rule: cast down from `h_up` (2 m) above the point, take the first ground face, and answer `no_ground` if nothing is hit within `h_down` (5 m) below it (§14 row 22). A vehicle that leaves the recorded corridor will reach the edge of the mesh; the query reports "no ground" there, and the Workbench shows the world bounds ([08 §8.3](design/08-scene-management.md#83-world-bounds)).

### 8.3 World services and privileged queries

This generalises: next to the sensor suite, the World's API needs a small group of plain requests, in two parts ([API §4.3](idea-driver-world-api.md#43-world-services-and-privileged-queries)):

- **World services**, always available and not privileged, because a real vehicle has their equivalent: `ground`, `route` (the route polyline and speed hints, §7.3), `world_info` (the world's description), and later `map` (lanes, if a map source appears).
- **Privileged requests**, allowed by default but marked in the host panel and on the timeline whenever a model uses them, and switchable off per host in its host setup: the mesh around the vehicle with surface classes and materials (`world_geometry`, `tile`), and exact actor states (`ideal_objects`). This is what a model-side physics engine (§7.4) works from ([API §4.4](idea-driver-world-api.md#44-world-information-for-driving-models)).

Keeping `ground` and `route` out of the privileged group keeps the mark meaningful: it appears only when a model used knowledge a real vehicle wouldn't have, like the oracle is documented as a perfect-perception module today ([05 §3.2](design/05-driver.md#32-ego-estimate)).

---

## 9. Inspecting a model visually

This is the section the pivot adds. The split creates the data paths; this is what the Workbench does with them so a developer can *see* how a model performs. Nothing here is a score: everything is put in front of a human, who judges.

### 9.1 What a developer wants to see

| Question | What shows it | Source |
|---|---|---|
| Where did the vehicle go, and how? | Vehicle, trail ([08 §8.2](design/08-scene-management.md#82-trails)), speed and steering plots | World (pose), host (`control.*`) |
| What did the model get as input? | Per sensor: frustum or coverage, the lidar points it received, camera images in a panel, the objects it got from `ideal_objects` | Sensor subscriptions and the published `ideal_objects` answers (§9.2) |
| What did the model believe? | Perceived objects, belief geometry (drivable area, lanes, point map) next to the world's actors and scene | Host belief stream, World scene stream |
| What did it intend? | Planned trajectory, chosen target, candidate trajectories | Host belief and debug stream (§9.4) |
| Why did it do that? | Model-defined debug drawing, labels, named signals, log lines at that step | Host debug stream (§9.4), logs |
| When did something notable happen? | Timeline markers: contacts, faults, long steps, model-emitted events | World and host (§9.5) |

Showing belief and the world together is the most useful single view: a missed pedestrian or a phantom car is obvious at a glance. It stays a visual aid. There's no matching, no error metric, and no pass/fail.

### 9.2 Sensor views

Because sensors are subscriptions ([API §4](idea-driver-world-api.md#4-interaction-pattern-subscriptions-and-one-shot-queries)), the Workbench can observe exactly the samples a host received, opt in per sensor, with no extra protocol:

- **Lidar**: the vehicle's own sweep in the 3D scene, coloured by intensity, ring or label. The Workbench listens on the host's lidar key and fills its existing `lidar_points` scene component from each sample, through a small adapter; the component and the lidar representation stay as they are. The `lidar_sweep` scene message ([02 §5.8.6](design/02-communication.md#586-lidar_sweep)), which today carries the *recorded* sweep, is **dropped**: nothing produces recorded sweeps any more, and copying every sample into the scene stream would send each sweep twice.
- **Camera**: a panel per camera, plus the frustum in 3D ([02 §5.8.1](design/02-communication.md#581-entity_update) `frustum`). Camera images arrive in milestone 2 (§13.1), which changes D-08 (§12); the panel shows the frames of the host's camera key.
- **Objects**: boxes around the vehicle. The objects are those the model got from `ideal_objects`, taken from the World's published log of its requests ([API §4.3](idea-driver-world-api.md#43-world-services-and-privileged-queries)).
- **"What would it see from here"**: a one-shot `capture` ([API §4.1](idea-driver-world-api.md#41-options)) from a free camera pose, for checking the world without changing the run.

**Decision:** the World's `step_result` lists the range of every lockstep sensor key for step `k`, next to the per-source scene ranges (§10.8). The Workbench waits for the ranges of the samples it currently shows in 3D (lidar points), so the 3D view always shows exactly step `k`, also when single stepping and pausing on a marker. Camera panels show frames as they arrive: while playing they may be a frame behind the 3D view, and once paused they catch up and match. Large frames therefore never slow a step just because a panel is open.

### 9.3 Moving through time

**Decision: rewinding stays out of scope for now**, as [00 §3](design/00-overview.md#3-scope-of-iteration-1) has it. A run moves forward only: pause, single step and resume, as today, plus **pause on marker** (§9.5), so the run stops at the moment something notable happens instead of after it. Changing something and watching again means a new run from step 0, which determinism makes identical up to the change (§10.2). The options below are kept as the starting point for when rewinding comes back; none of them is built now.

| Option | How | Pros | Cons |
|---|---|---|---|
| **A. Workbench history** | The Workbench keeps every committed step's scene deltas (and opted-in sensor samples) in a ring buffer, and can show any past step. Scrubbing replays the deltas into a view; the live simulation stays paused at its latest step. | Cheap, no change to World or hosts. Covers "look back". | Look only: you can't change something and continue from the past step. Memory-bound (deltas are small, lidar and images aren't, so they need their own budget). |
| B. Deterministic re-run | Restart the run and step to `k` as fast as possible ([03 §6](design/03-simulation-core.md#6-determinism-rules) guarantees the same result). | Gives a live state at step `k`, from which you can continue differently (after changing a parameter, that's a new run from 0). | Slow for long runs. |
| C. Checkpoints | World and hosts save their state every N steps; the Workbench asks to resume from one. | Fast "go back and continue". | Models must save and restore their state: a new, demanding call in the model interface. |

When it comes back, the likely order is A first, B for "go to step `k` again", and C only if A and B prove too slow. A would also make saving a run (§10.2) a small step.

### 9.4 Debug drawing and signals from models

Today belief geometry ([02 §5.8.5](design/02-communication.md#585-geometry_update)) and properties ([02 §5.8.4](design/02-communication.md#584-entity_properties)) are how a model shows its internals. For a development tool that's the right base. **Decision:** it gets three additions:

- **Named layers**: every geometry entity and debug primitive belongs to a layer name chosen by the model (`planner/candidates`, `perception/clusters`), and the Workbench lists them as toggles per host. Layers off by default cost nothing on the wire if the host is told which are enabled.
- **An immediate-mode debug API** in the Driver Host's model API: `debug_line`, `debug_points`, `debug_box`, `debug_text`, valid for one step, so a model author can draw something in one line of code instead of managing entities and chunks. The host turns them into `geometry_update` chunks.
- **Signals**: named scalar values per step (`planner.cost`, `control.lateral_error`), plotted over time in a panel. Today's `entity_properties` already carry them; the Workbench keeps each signal's values over the run so far and plots them.

### 9.5 Timeline and events

A timeline under the viewport, with markers for contacts (§8.1), **leaving and re-entering the drivable area** (a wheel on ground that isn't drivable, such as a sidewalk), host faults and warnings, long steps, sensor `degraded` or `no_data`, and **events the model emits** (an `event("lane change started")` call in the model API). Clicking a marker shows what happened, when and in which host. **Pause on marker**: the developer chooses marker types (for example contacts, leaving the drivable area, host faults, or a model's own events) that pause the run as soon as they occur, so the moment can be inspected while it's on screen. That's what makes a two-minute run inspectable without rewinding.

### 9.6 Side by side and checking sensors

- **Two model variants at once**: two hosts in the same World, each with its own vehicle. They either share the road (they see and can hit each other) or run as **ghosts** that don't see each other: a per-host *visibility group* in the scenario. Ghosts let a developer watch variant A and variant B drive the same street from the same spawn, side by side. Comparing them is the human's job.
- **Checking a sensor model**: at a recorded frame, the World can show the synthetic sensor and the recorded frame from the same pose next to each other (a one-shot `capture` at the recorded sensor pose). That's a visual check of the *sensor model*, not of a driving model, and it's the main way to judge whether the world built from a recording looks right ([world doc §6.5](idea-world.md#65-checking-sensor-models-against-the-recording)).

### 9.7 Iterating on a model

The loop the tool should make short: watch → the run pauses on a marker, or the developer pauses it → inspect → change a parameter, or change the model and rebuild the Driver Host (the World and Workbench stay up) → run again from the start → the same marker pauses it at the same moment. Two things help: parameters editable in the Workbench between runs ([12 §6.1](design/12-workbench.md#61-editing-workflow), already planned), and pause on marker (§9.5), which brings a re-run to the moment of interest without rewinding.

---

## 10. What the notes leave open

### 10.1 Failure and timeout handling in lockstep

Today's table ([02 §7](design/02-communication.md#7-failure-handling)) covers one hop. With two:

| Failure | Detected by | Proposed action |
|---|---|---|
| Host silent (no heartbeat, reply or stream message for `host_communication_timeout`) | World | World reports `host_unresponsive(host_id)` in its heartbeat and in `step_result`. Workbench pauses, as for a silent Driver today. *Retry* re-sends the step; the World re-sends to the silent host only (idempotent retries need a **host-side result cache**, like [02 §6.2](design/02-communication.md#62-rules) rule 2). |
| Host liveliness lost | World and Workbench | Pause, host shown `disconnected`. Restart required (A-16 still applies). |
| Host model fault | World (from the host's reply) | `step_result.status = host_fault` with the host id and the fault text, and a timeline marker (§9.5). The run pauses on the fault, so the developer can inspect the state at that step. Reload restarts the whole run at step 0 (all hosts, the World), because world state depends on every host's past poses. |
| World silent / gone | Workbench | As for the Driver today. Hosts see the World's liveliness go and unload, as a Driver unloads when the Workbench disappears ([02 §7](design/02-communication.md#7-failure-handling)). |
| Host in debug mode at a breakpoint | World | The World must apply [02 §7.1](design/02-communication.md#71-with-a-driver-in-debug-mode) to that host: no pause on silence, *"host-a suspended?"*. The Workbench must learn it (from the World's heartbeat or from the host's own `describe`) to relax its own timeout too, since the World's step won't finish. |
| Required vs optional host | World | **Decided: a lost host pauses the run**, and continuing means reloading from step 0, so a run's outcome never depends on when a process died. Dropping a host and continuing (useful for multi-agent demos, but not reproducible) isn't offered; a per-host `required` flag could add it later without changing anything else. |

The deferral rules in [02 §6.1](design/02-communication.md#61-driver-state-machine) (requests queued while a step is running) carry over to both the World and the host state machines.

### 10.2 Determinism and recording

- Determinism matters more, not less, in a visual tool: *"run it again and look at the same moment"* (§9.7) only works if the run is the same. The definition in [03 §6](design/03-simulation-core.md#6-determinism-rules) extends naturally: same scenario, packs, World binary and Driver Host binaries (with their built-in models) → identical results. The World must process host replies in **host-id order**, never arrival order, when composing state `k`.
- Seeds: one per host, `SplitMix64(scenario.random_seed, hash(host_id))`, handed to the host's model. Sensor noise gets its own seed per sensor, from the host id and the sensor name ([API §4.2](idea-driver-world-api.md#42-subscription-lifecycle)).
- `--record-hashes` ([03 §6](design/03-simulation-core.md#6-determinism-rules)) on both World and hosts; `avis-hashdiff` ([13 §6](design/13-build-and-quality.md#6-testing-strategy)) compares per process.
- **Recording stays deferred.** Recording and replay without a Driver are deferred ([00 §3](design/00-overview.md#3-scope-of-iteration-1), D-54). Both stay deferred, with rewinding (§9.3). Two kinds would be within reach later: (a) a **saved run**, the Workbench's scene stream written to disk, which a developer can open later without a World or host (it needs the history of §9.3 A); and (b) the **World–host boundary** per step (vehicle reports in, sensor samples out), which lets a host be re-run against a recorded World for debugging a model offline.

### 10.3 Multiple hosts and vehicles

A-11 allows one Driver and one shadow vehicle; the protocol already carries `driver_id` ([01 §3](design/01-system-architecture.md#3-deployment)). For several hosts:
- **Entity ids**: today the top 8 bits are the source ([02 §5.7](design/02-communication.md#57-common-types)). With several hosts publishing, the id needs a host index too, e.g. bits 63–56 source, 55–48 host index, 47–0 local id. The World assigns host indices at load in scenario order.
- **Vehicles per host**: **Decision: exactly one**, with a single `vehicle_state` field in `advance`'s reply. A host that drives several vehicles (a fleet or platoon model) would need a major version of the World–host protocol (§10.5); it isn't planned.
- **Visibility groups** (§9.6): which hosted vehicles each host's sensors and contacts see. Default: all.
- **Phase-2 parallelism**: hosts run concurrently; the World waits for all. A slow host slows everyone (silent slowdown).
- **The primary vehicle** for the follow camera ([02 §5.8.1](design/02-communication.md#581-entity_update) `primary` flag): one per host, the Workbench offers a picker.

### 10.4 Time base and latency semantics

- A **sample's time** is its capture time. Synthetic sensors capture exactly at `t_k` (or at a configured phase offset).
- **Rates**: a subscription carries a rate; the World delivers on the steps where a capture falls. With `Δt` = 20 ms and 10 Hz, most steps carry nothing, as today.
- **Compute latency**: in lockstep, host compute takes zero simulated time. That's deterministic but optimistic. **Decision:** an optional `actuation_delay` in the host setup, in whole steps, default 0, so a decision made in `observe` at `t_k` takes effect in the model's motion from `t_{k+d}`. The model owns its motion, so there's no Avis command to hold back: the Driver Host passes the delay to the model through the model interface, and the model applies it, with a small helper in the model library that buffers its decisions. A delay other than 0 is shown in the host panel. Delays from real compute time are ruled out: they'd make runs non-deterministic.
- **Lidar sweep duration and rolling shutter**: ignored at first; the API has room for them (`capture_time` plus an optional `capture_end_time`), and a ray-cast lidar can model the sweep exactly once it matters.
- **Pose time**: phase-1 reports are poses **at** `t_k`, not "latest". The World rejects a report whose time isn't `t_k`.
- **Recorded actors** are interpolated from their tracks to `t_k`: linearly for position, slerp for orientation, never snapped to the mesh (§14 row 25).

### 10.5 Versioning of the API

There are now several contracts with different audiences:

| Contract | Parties | Proposed rule |
|---|---|---|
| Workbench ↔ World control | Avis binaries | `protocol_major/minor` as [02 §4](design/02-communication.md#4-message-framing): append-only fields, major mismatch refused |
| Workbench ↔ Host configuration | Avis binaries | Same header, same rule |
| **World ↔ Host lockstep and sensor API** | Avis World vs. the Driver Host | Its **own** major/minor, negotiated in `connect`: append-only fields, a stable sensor payload format per kind, capability flags instead of version checks where possible. It's Avis-internal (§11), so it doesn't need an IDL (§14 row 18); it's also the contract own-process models would speak if they ever come. |
| Debug and signal stream | Host vs. Workbench | Part of the scene stream's version; layer names and signal names are free text, never interpreted |
| Model interface | Driver Host vs. its built-in models | Internal C++ interface: no ABI to keep stable (§11) |
| Sensor-model parameters | World vs. host setup | Parameter schemas, as for driving models ([05 §5.8](design/05-driver.md#58-parameter-schema), D-49) |

### 10.6 Security and discovery

Q-10 assumes a trusted lab LAN. The split adds a process that **accepts poses** from others: on a shared network, anyone on the session's key space can impersonate a host. Mitigations, none needed in the next iteration: session-scoped keys with an unguessable session id (already 8 hex characters, [02 §2](design/02-communication.md#2-zenoh-topology-and-discovery); consider 16 to 32), Zenoh access control per key prefix, TLS. Discovery needs two scouting results now (Worlds and Hosts), told apart by `describe` on `avis/world/*` vs `avis/host/*`.

### 10.7 Process lifecycle and developer friction

Three processes to start by hand is friction for the single-machine case ([01 §3](design/01-system-architecture.md#3-deployment), topology 1), and friction matters more in a tool built for quick iteration (§9.7). Options: a tiny launcher script; a Workbench option *"start a local World and Host"* that spawns them with the right configuration; or a **combined local build** that runs World and Host in one process with Zenoh in-process (same protocol, no network). **Decision: the Workbench starts local processes, from the start** (no launcher script first). An option in the Workbench, *"start a local World and Driver Host"*, spawns them with matching local configurations, binds them (§4), collects their logs into the log panel, stops them with the session, and restarts the Driver Host when its binary has changed since the last run, so the rebuild loop of §9.7 needs no terminal. Remote Worlds and hosts are still found by scouting and bound as before. The combined build isn't planned: it halves the fault isolation (a model crash takes the World down too).

### 10.8 How the Workbench observes everything

Two kinds of source produce scene content now: the World (world state: the static scene, recorded actors, routes, hosted vehicles' reported poses, contacts) and each host (belief, plans, debug layers, signals).

| Option | How | Pros | Cons |
|---|---|---|---|
| **A. Direct publish, aggregated commit** | Each host publishes its belief and debug stream straight to the Workbench under its own key prefix and stream sequence. The host reports its range `[first, end)` to the World in its phase-2 reply; the World's `step_result` lists one range per source (`world`, `host-a`, …). The Workbench commits step `k` when all ranges are complete ([02 §6.3](design/02-communication.md#63-scene-stream-sequencing-and-commit), generalised). | No relay copy; belief and debug geometry can be large. The World doesn't parse belief. | The commit rule gets per-source ranges. |
| B. Relay through the World | Hosts send belief to the World, which republishes it in its own stream. | The Workbench still sees one stream, one range. | Double transfer; the World must understand belief messages. |
| C. Separate, uncommitted belief | Belief is shown as soon as it arrives, outside lockstep. | Simplest. | Breaks the "the image shows committed step `k` exactly" rule ([03 §5.2](design/03-simulation-core.md#52-time-anchor-commit-pause-single-step-resume)), and with it stepping and pause on marker (§9.5): the belief shown wouldn't belong to the step shown. |

**Decision: A.** For inspection it's essential that everything shown at step `k` (vehicle, lidar points, belief, debug drawing) belongs to step `k`; the one exception is camera panels, which may lag a frame while the run plays (§9.2, row 38). Who publishes the hosted vehicle's `vehicle_state`? **The World** (it's the world's state once placed and validated), with the host adding `control.*` / `planner.*` properties on the same entity through its belief stream. The entity id comes from the World's id space.

### 10.9 The world inside the World

- **What the World loads**: the world asset pack ([world doc §6.1](idea-world.md#61-packaging)): mesh tiles with their attributes and LODs (keyed by quadtree tile id, each stored in its anchor cell's ENU frame), actor tracks, routes and spawns. It builds the run's ENU frame and transforms the tiles into it ([world doc §3.3](idea-world.md#33-geospatial-index-a-custom-quadtree)). It builds GPU acceleration structures for the lidar (and the renderer's buffers for cameras later), and a CPU BVH of the same tiles for `ground`, contacts and the occlusion test of `ideal_objects` ([world doc §6.2](idea-world.md#62-where-sensor-simulation-runs)). Tiles are loaded around the hosted vehicles' positions, not along the recorded timeline, by one deterministic rule: each step's **active set** is every tile within radius `R` of each vehicle and sensor pose, and only active tiles take part in rays, `ground` and contacts; tiles outside it are ignored even if they're loaded. `R` is derived from the subscribed sensors' maximum ranges plus a margin, or set larger in the world setup. Prefetch loads tiles ahead in the background, and a step waits only if an active tile isn't resident yet, so results never depend on load timing. Sensors, `ground` and contacts use full-detail tiles only; LODs are for the Workbench and the cameras' far ring (below). A world small enough to lie within `R` everywhere is simply loaded whole. **Cameras get a second, far ring**: tiles between `R` and `R_far` load at a coarse LOD chosen by a fixed distance rule (for example level 18 out to 500 m, level 17 beyond), and only camera rendering uses them; lidar, `ground`, contacts and `ideal_objects` never do. `R_far` comes from the subscribed cameras' `max_distance` parameter (default 500 m); beyond it the backdrop shows ([world doc §4.2](idea-world.md#42-surface-reconstruction-what-solid-mesh-can-mean)). The far ring follows the same rule-based loading, so camera images stay deterministic. It's the one exception to "sensors use full detail only".
- **What it no longer loads per run**: point-cloud tiles, ground tiles and static boxes ([04 §4.6](design/04-scenario-and-dataset.md#46-point-cloud-tiles-avt-avp), [§4.6a](design/04-scenario-and-dataset.md#46a-ground-tiles-avt-avg)): they're conversion inputs. Sequence packs are read only for recorded frames (the recorded-trajectory model, §7.2 C) and sensor checks (§9.6). The `avis::dataset` readers ([04](design/04-scenario-and-dataset.md)) stay library code, used by both the World and the conversion tools.
- **The oracle** ([05 §4](design/05-driver.md#4-built-in-perception-ground-truth-oracle)) becomes the privileged **`ideal_objects` request** ([API §4.3](idea-driver-world-api.md#43-world-services-and-privileged-queries)), not a sensor: a model asks for objects when it wants them, and the World answers from its own state at the latest composed step. Its occlusion test casts rays against the mesh instead of today's recorded lidar points; with `occlusion: none` and no range limit it gives the exact world. The name drops "ground truth": there's no recorded truth to compare with any more, only the simulation's own state. Learned perception stays part of the driving model.
- **Capabilities** (`boxes`, `semantics`, D-51) become properties of the world, recorded in its manifest by the conversion: a world built from a recording without boxes (for example KITTI-360's test sequences, or an own recording without a tracker) has no recorded actors; one without labels gets its drivable faces from the conversion's fallbacks ([world doc §2.5](idea-world.md#25-what-happens-when-something-is-missing)).
- **Frames**: everything at run time is in the run frame, an ENU frame anchored at the quadtree cell of the first spawn ([world doc §3.4](idea-world.md#34-the-standard-in-one-table)). The run frame exists only once a scenario is loaded, so the World reports it in its **`load` reply** and in `world_info` during the run, and hosts get it with their own `load`: its anchor cell, WGS84 origin and datum, so hosts and the Workbench can convert to and from GNSS coordinates with the shared `avis::geo` component. `describe` reports only what doesn't depend on a run: the World's identity, the worlds it can serve with their extents, its sensor models, world services and privileged requests, and the datum.
- **Run end**: `end_of_data` and `step_count` are the World's ([02 §6.2](design/02-communication.md#62-rules) rule 6), from the scenario's duration (§7.3).

### 10.10 Smaller gaps

| Gap | Note |
|---|---|
| Run frame and precision | The World sends the run frame (anchor cell, WGS84 origin, datum) to hosts and the Workbench at load. Its origin is the only origin: there's no separate `world_origin` any more ([world doc §3.5](idea-world.md#35-one-convention-one-origin-fewer-transformations)). Poses are `f64` on the wire, geometry `f32` in the same frame; what precision a model uses inside is its own business. |
| Mid-run reconnect | Still out of scope (A-16). It becomes feasible with checkpoints, if rewinding returns (§9.3 C). |
| Headless stepper | [13 §6](design/13-build-and-quality.md#6-testing-strategy)'s stepper (A-26) now drives a World, and tests need a **fake host** as well as a fake World (successor of task 13's fake Driver). |
| Telemetry | Per-step timings ([02 §5.5](design/02-communication.md#55-step) `timings`) per process; the World adds "waiting for hosts". Shown as a signal plot (§9.4). |
| Logs | Both publish logs; the Workbench log panel tags by source ([12 §6](design/12-workbench.md#6-panels-and-controls)) and by step, so a log line can be found from the timeline. |
| Model rebuild | A changed model means rebuilding and restarting the Driver Host between runs; the Workbench rebinds it at the next `load`. The World and Workbench stay up. Mid-run reconnect stays out of scope (A-16). |
| Code placement | New `apps/world/` (`avis::world`, `AVIS_WORLD`) and `apps/driver_host/` (`avis::driver_host`, `AVIS_DRIVER_HOST`); the header-only `AVIS_DRIVER_SDK` goes, replaced by the Driver Host's internal model API (§11); `avis::network::protocol` gains `world` and `host` sub-catalogues ([00 §4.3](design/00-overview.md#43-code-placement-namespaces-and-cmake-targets)). |

---

## 11. Driving models: plug-ins or built in?

Today: plug-ins, C ABI, in-process (D-06, A-08, [05 §5](design/05-driver.md#5-plug-in-sdk)). The split adds a third option, because the World API is a network protocol: a model can be its **own process**.

| | A. Plug-ins (DLLs in the host) | B. Built into the host | C. Model is its own host process |
|---|---|---|---|
| **Iteration speed** | Rebuild the DLL, *Stop*/*Start* (D-46). No host rebuild. | Rebuild and restart the host for every change. | Rebuild and restart the model process; the World and Workbench stay up. |
| **Languages** | Anything with a C ABI (C, C++, Rust, Zig). Python is awkward (needs an embedded interpreter). | The host's toolchain only (C++23/MSVC). | **Any** language with Zenoh bindings, including Python (zenoh-python), which is where most AD research code lives. |
| **Fault isolation** | SEH firewall + output validation; plug-in threads aren't isolated (05 §6). A crash can take the host down, but not the World or Workbench. | Same as A, minus the ABI boundary checks. | Full process isolation per model. |
| **Debugging** | Attach to the host; debug mode (05 §8). | Simplest: one binary, full symbols, no ABI. | Attach to the model process; its own debug mode is up to the model. |
| **Debug drawing** (§9.4) | Through the SDK's debug API | Direct | Through a client library that speaks the debug stream |
| **Toolchain coupling** | None: the C ABI keeps the host's compiler out of plug-ins (D-06). | Total: models share the host's compiler, flags, dependencies. | None. |
| **Versioning burden** | Exact ABI match, rebuild all plug-ins on header change (D-45). | None. | The World–host protocol (§10.5), which must be kept compatible because third-party code speaks it. |
| **Performance** | Zero-copy inputs (05 §5.4). | Zero-copy, inlining possible. | Samples cross a process boundary (shared memory helps, API document §6). |
| **Distribution** | Ship a DLL. | Ship a host build. | Ship a program. |
| **Determinism** | Host enforces call order; plug-ins must follow the rules. | Same. | The model must implement lockstep itself correctly (cached retries, no wall clock). An SDK helps. |
| **Fits "the model owns the pose"** | Yes (§7.4). | Yes. | Yes: the process is the host. |

**Decision: B, models built into the Driver Host.** Driving models are C++ code compiled into the Driver Host, behind an **internal model interface** (`avis::driver_host::model`): created from its parameters, `reset(initial_state)`, `advance(Δt) → vehicle_state` and `observe(samples) → belief` (§3.2). A compile-time **model registry** lists each model's name, version and parameter schema (the schema rules of [05 §5.8](design/05-driver.md#58-parameter-schema) and D-49 are kept); the host's `describe` reports it as the catalogue the scenario editor uses. A host runs **one model**, named by a single `model:` entry in its host setup; a model splits perception, planning and control internally as its author likes, shares stages with other models as C++ libraries, and shows each stage through debug layers (`perception/…`, `planner/…`, §9.4). The example models (`example_lane_follower`, `example_constant_speed`, `recorded_trajectory`) are built in the same way and use the debug API (§9.4), so they double as examples of it.

- **Iteration**: changing a model means rebuilding the Driver Host and restarting it between runs. The World and the Workbench stay up, and the Workbench rebinds the restarted host at the next `load` (§4).
- **Faults**: model calls run inside the host's fault firewall ([05 §6](design/05-driver.md#6-fault-isolation)): exceptions, structured exceptions and invalid outputs become `host_fault` (§10.1). A crash takes the Driver Host down, never the World or the Workbench, and the run pauses (§10.1).
- **Debugging**: one binary with full symbols; debug mode ([05 §8](design/05-driver.md#8-debug-mode)) applies to the Driver Host as a whole.
- **What goes**: the plug-in C ABI and its version checks (D-45), DLL loading and unload-before-rebuild (D-46), plug-in search paths, `rescan`, and the header-only SDK target. Models share Avis's toolchain, flags and dependencies.
- **Own-process models (C)** aren't planned. The World–host protocol is a network protocol anyway, so it doesn't rule them out.


---

## 12. Conflicts with and reuse of the current design

| Current design | Status under this proposal |
|---|---|
| [00 §1](design/00-overview.md#1-purpose), [12](design/12-workbench.md): the **Visualizer** application | **Renamed** to Workbench (§6.3): `apps/workbench/`, `avis::workbench`, `workbench.yaml`, document 12. |
| [00 §1](design/00-overview.md#1-purpose): developing and demonstrating, evaluation deferred | **Kept and sharpened**: Avis is a visual development tool; no comparison against a reference, now or as a goal of this split (§1.1). |
| D-36, [01 §2.3](design/01-system-architecture.md#23-split-of-concerns): the Workbench owns the clock; the Driver owns the world state | **Reused** for the clock. Ownership of the world state moves to the World. The notes' *"instead of the visualizer being the owner of the simulation"* matches: the Workbench owns time and the run file, the World owns the state. |
| [00 §5](design/00-overview.md#5-glossary) glossary: *world state*, *ego vehicle*, *shadow vehicle*, *Driver* | **Conflicts**: world state splits into world state and belief; *ego vehicle* and *shadow vehicle* are **removed** (a *vehicle* is driven by a host; the recording vehicle is a route); *Driver* is renamed (§6). New terms: *recorded actor*, *route*, *spawn point*, *debug layer*, *signal*. |
| D-02: open-loop replay, model drives a shadow vehicle | **Replaced**: closed loop at the hosted vehicle's pose; the recording is world content (§7.2). |
| A-28, [00 §3](design/00-overview.md#3-scope-of-iteration-1): no synthetic sensors; closed loop out of scope | **Reversed**: synthetic sensors are required from the first run (ray-cast lidar, ideal GNSS/IMU, plus the `ideal_objects` request), and closed loop is the only mode (§7.2). |
| [00 §3](design/00-overview.md#3-scope-of-iteration-1): rewinding out of scope | **Unchanged**: rewinding stays out of scope (§9.3); pause on marker (§9.5) covers stopping at the moment of interest. |
| D-08: no camera images in the Workbench | **Changed** in this iteration: cameras are milestone 2 (§13.1), and their images show in a panel fed by the host's camera key, without a protocol change (§9.2). |
| Q-08, [08 §8.2](design/08-scene-management.md#82-trails): trails show where the shadow drifts from the recorded path | Trails stay, for the hosted vehicle's own path; the drift reading goes away. |
| A-11: one Driver per session, one shadow vehicle | **Extended** to several hosts (§10.3). The id layout of [02 §5.7](design/02-communication.md#57-common-types) (A-48) changes. |
| [02 §2](design/02-communication.md#2-zenoh-topology-and-discovery), A-53: the Workbench scouts and binds one Driver | **Reused** pattern for World and hosts (§4, option A). |
| [02 §3](design/02-communication.md#3-key-expressions) key expressions | **Replaced** by `avis/world/…` and `avis/host/…` (§4). |
| [02 §4](design/02-communication.md#4-message-framing) framing, serializer | **Reused** unchanged; message size limits revisited for sensor samples (API document §5). |
| [02 §5.5](design/02-communication.md#55-step) `step` / [02 §6.1](design/02-communication.md#61-driver-state-machine) state machine | **Reused** for Workbench ↔ World; a second, similar machine for World ↔ host with `advance`/`observe` (§3.2). |
| [02 §5.8.4](design/02-communication.md#584-entity_properties)–[§5.8.5](design/02-communication.md#585-geometry_update) properties, belief geometry | **Reused** and extended with layers, an immediate-mode debug API and signal history (§9.4). |
| [02 §5.8.6](design/02-communication.md#586-lidar_sweep) `lidar_sweep` (recorded sweep) | **Dropped** from the scene stream's message set. The Workbench observes the vehicle's lidar key and fills the existing `lidar_points` component from it; the lidar kind keeps the message's payload layout (§9.2). |
| [09](design/09-rhi.md): no ray tracing; [01 §6.3](design/01-system-architecture.md#63-severity-mapping): required GPU features | **Extended**: the RHI gains acceleration structures and inline ray queries (DXR 1.1) for the World's lidar, and DXR 1.1 joins the GPU features the World requires ([world doc §6.2](idea-world.md#62-where-sensor-simulation-runs)). The Workbench doesn't need it. |
| [02 §6.2](design/02-communication.md#62-rules) rules 1–6, D-59 | **Reused** at both hops; heartbeats report waiting hosts (§3.3). |
| [02 §6.3](design/02-communication.md#63-scene-stream-sequencing-and-commit), A-47: one stream range per step | **Generalised** to one range per source (§10.8). |
| [02 §8](design/02-communication.md#8-security-note), Q-10 | Unchanged assumption, larger attack surface (§10.6). |
| [03 §6](design/03-simulation-core.md#6-determinism-rules) determinism | **Reused**, plus host-id ordering and per-host seeds (§10.2); it's what makes "run again, same moment" work. |
| [04 §2.2](design/04-scenario-and-dataset.md#22-schema-version-1) scenario schema 1 | **Changes** to schema 2: the scenario references a world setup (actors, routes, spawns) and one host setup per host, pinned by content hash (§5.2). |
| [04 §4](design/04-scenario-and-dataset.md#4-sequence-pack-format) packs, D-50 to D-53 | **Reused** as the input of the offline conversion to a mesh world. The World reads them only for recorded frames and sensor checks (§10.9). |
| [04 §4.6](design/04-scenario-and-dataset.md#46-point-cloud-tiles-avt-avp) point-cloud tiles and static boxes as the world | **Replaced** as world content by geo-referenced mesh tiles in a world asset pack ([world doc §1.1](idea-world.md#11-the-world-a-geo-referenced-triangle-mesh)); the tiles remain a conversion input. |
| [04 §4.4](design/04-scenario-and-dataset.md#44-coordinate-frames-and-precision): `f64` world coordinates, run origin `O`, calibration re-expressed at load | **Changed**: the world coordinates are the run's ENU frame, built from quadtree anchor cells ([world doc §3.2–§3.4](idea-world.md#32-reference-frame)); the separate run origin is dropped (`f64` for motion, `f32` for geometry, both in the run frame); calibration is converted once at ingest ([world doc §3.5](idea-world.md#35-one-convention-one-origin-fewer-transformations)). |
| [00 §4.1](design/00-overview.md#41-coordinate-systems-and-units): world frame "X forward/east, Y left/north"; ISO 8855 vehicle frame | **Changed**: one convention for every frame (right-handed, z up); world frames are ENU, body and sensor frames are x forward, y left, z up, and yaw 0 faces east. Camera optical axes stay inside camera models ([world doc §3.5](idea-world.md#35-one-convention-one-origin-fewer-transformations)). |
| A-27: H3 vendored but unused | Still unused: the custom quadtree covers indexing and tiling ([world doc §3.3](idea-world.md#33-geospatial-index-a-custom-quadtree)). H3 can be removed from `external/`. |
| D-36: the Workbench reads no datasets | **Reworded**: the Workbench reads no sensor recordings; it may load world assets by hash, always through the World, never from pack files ([world doc §6.4](idea-world.md#64-the-workbench-and-the-world-mesh), world doc §7.3 row 20). |
| [05 §3.1](design/05-driver.md#31-sensor-replay)–[§3.2](design/05-driver.md#32-ego-estimate) replay, ego estimate | **Removed** as model input. The ego estimate comes from a synthetic `gnss_imu` sensor on the hosted vehicle. |
| [05 §3.3](design/05-driver.md#33-shadow-vehicle) shadow vehicle, A-12 | The *shadow vehicle* concept goes, and with it the kinematic model and the physics engine: vehicle motion is the driving model's (§7.4). Ground comes from a World query (§8.2), contacts from geometric checks in the World (§8.1). Resync to the recorded ego goes away. |
| [05 §3.4](design/05-driver.md#34-world-state-and-scene-publishing) world state and publishing | Split: world state in the World, belief and debug in the host (§10.8). |
| [05 §4](design/05-driver.md#4-built-in-perception-ground-truth-oracle) oracle, D-04 | Becomes the World's privileged `ideal_objects` request, relative to the hosted vehicle, with occlusion against the mesh (§10.9); no longer a module or a sensor. Learned perception stays part of the driving model. |
| A-01, A-61, [00 §6](design/00-overview.md#6-third-party-dependencies): Jolt Physics as a dependency; Jolt in origin-relative single precision | **Removed** from the suite: no physics engine in Avis (§7.4). A model that wants one links it itself. |
| D-52: ground tiles loaded as Jolt height fields | **Replaced** at run time: the ground is the mesh's ground faces, served by the `ground` query (§8.2). The tiles may still help the conversion. |
| D-51: `jolt_wheeled` needs `semantics`; `kinematic_bicycle` falls back to the ego height | The dynamics part goes; `semantics` stays a capability for sensor models and the classes in `ideal_objects` answers. |
| [05 §5](design/05-driver.md#5-plug-in-sdk)–[§8](design/05-driver.md#8-debug-mode), D-06, D-17, D-44 to D-49, A-08 | **Changed**: models are built into the Driver Host (§11). The C ABI, its version checks (D-45), DLL loading and unload-before-rebuild (D-46) and the SDK target go; the fault firewall (05 §6), debug mode (05 §8) and parameter schemas (D-49) are kept around built-in models. The control command stops being a required output (§7.4) and a debug-drawing API (§9.4) is added. |
| [00 §3](design/00-overview.md#3-scope-of-iteration-1), D-54: no recording/replay | **Unchanged**: recording and saved runs stay deferred (§10.2). |
| [01 §7](design/01-system-architecture.md#7-configuration) `driver.yaml` | Split into `world.yaml` and `driver_host.yaml` (§5.1). |
| [13 §6](design/13-build-and-quality.md#6-testing-strategy), A-26: stepper, fake Driver | Stepper drives a World; fake World and fake host needed (§10.10). |

---

## 13. Migration path

Nothing of the Driver is implemented yet beyond the prototype, and the Workbench's Part B hasn't started, so the cheapest order is to **redesign before building**.

| Step | What | Touches |
|---|---|---|
| M0 | Choose: purpose and no ego/shadow (§1.1, §7.2), the mesh world ([world doc §1.1](idea-world.md#11-the-world-a-geo-referenced-triangle-mesh)), reference frames and the quadtree index ([world doc §3.4](idea-world.md#34-the-standard-in-one-table)), names (§6), step order (§3.2), binding (§4), observation (§10.8), first sensor set (§7.2), no rewinding (§9.3), transport (API document §6), model packaging (§11), and the remaining decisions of §14 and [world doc §7.3](idea-world.md#73-decisions). Record them as D-entries in 99; retire D-02 and A-28. | 99 |
| M1 | ~~Rename the Visualizer to Workbench~~ (done, §6.3). Rewrite the system documents: 00 (purpose, scope, glossary), 01 (three processes, config), 02 split into a Workbench–World part and a World–Host part (or a new 02a), 03 (stepping and pause on marker), 04 scenario schema 2. | 00, 01, 02, 03, 04 |
| M2 | Add a world document (the mesh world, its format and the conversion pipeline). Split 05 into a World document (loading the world, actors, routes, ground, contacts, sensor models) and a host document (model interface and registry, belief, debug API). | new world doc; 05 → two docs |
| M3 | Task 13 (network) needs little change: the wrapper, framing and serializer (13.1–13.10) are unaffected; the catalogue and the fake Driver change into World/host catalogues and fakes. | tasks/13 |
| M4 | Tasks 14 and 15: the clock is unchanged; the scenario model gets schema 2 and the protocol mapping splits per section. | tasks/14, tasks/15 |
| M5 | Workbench Part B against a fake World (scene stream with per-source ranges, World panel, host panels), then the inspection features: debug layers, signal plots, timeline with pause on marker (§9). | tasks/12 Part B |
| M5a | The first world: the dataset-independent ingest with its first adapter (`kitti360`), then convert one KITTI-360 sequence into geo-referenced mesh tiles with a drivable surface and a world asset pack ([world doc §8](idea-world.md#8-roadmap) R0–R1). Independent of M3–M5, so it can run in parallel. | tools, new tasks |
| M6 | Spike first: Zenoh shared memory with the Windows zenoh-c build ([API §6.3](idea-driver-world-api.md#63-recommendation)). World: load the world asset pack and build the BVH, actors on the mesh, the `ideal_objects` request and `ideal_gnss_imu`, then ray tracing in the RHI and the ray-traced `raycast_mesh` lidar (DXR 1.1), contacts, ground and route queries. | new tasks |
| M7 | Host: the Driver Host with its model interface and registry, the built-in example models (§11), belief and debug publishing, `advance`/`observe`. The first end-to-end run: a lane follower driving the recorded route through the KITTI-360 mesh world, on its drivable surface, with objects from `ideal_objects` and a mesh lidar, inspected in the Workbench showing the mesh. | new tasks |
| M8 | The rest of the next iteration, as milestones after the first run (below): textured mesh and camera simulation, the compute path on raw data, dynamic actors from removed objects, fusing several drives ([world doc §8](idea-world.md#8-roadmap) R4–R7). | new tasks |

### 13.1 Scope of the next iteration

The next iteration is built in **milestones**, each ending in something a developer can watch in the Workbench:

| Milestone | Delivers | Steps |
|---|---|---|
| **1. The first end-to-end run** | A lane follower driving the recorded route through the KITTI-360 mesh world: GPU lidar, `ideal_objects`, `ideal_gnss_imu`, `ground` and contacts, inspected with debug layers, signals, the timeline and pause on marker | M0–M7, [world doc §8](idea-world.md#8-roadmap) R0–R3; needs KITTI-360's `data_poses` downloaded |
| **2. Cameras** | Textured mesh tiles and the rasterised camera sensor model, with the deterministic render profile; needs KITTI-360's `data_2d_raw` downloaded | R4 |
| **3. The compute path on raw data** | Every ingest stage in `compute` mode, tested on KITTI-360's raw data in steps T1–T5; can start in parallel once R0 exists | R5 |
| **4. Dynamic actors from removed objects** | Moving objects removed during reconstruction become actors with tracks, also for recordings without annotated boxes | R6 |
| **5. Fusing several drives** | Cross-drive registration, fusion per anchor cell, the change rule and cell versions, first on passes of one KITTI-360 sequence over the same street | R7 |

The order after milestone 1 can change with what that run teaches. **Not in this iteration**, but designed for so they need no redesign later: a second host with ghost runs (§9.6, §10.3), and worlds from own recordings, whose adapter waits for the rig (world doc §7.3 row 14). Out of scope by decision: rewinding and saved runs (§9.3, §10.2), radar, own-process models (§11) and photoreal appearance.

### 13.2 Order of work

**Decided: redesign first.** The alternative was to **build the current single Driver first** and split later. It reaches a first demo sooner, but most of the Driver's internals (world state, publisher, replay placement, state machine) would be written twice, and the replay-and-shadow design it implements is the part this proposal removes.

---

## 14. Decisions

| # | Decision | Options | Outcome |
|---|---|---|---|
| 1 | Purpose and vehicles | Visual development tool without ego/shadow / keep open-loop replay with a shadow vehicle (§1.1) | **Decided:** visual tool, no ego or shadow vehicle |
| 2 | What the world is | Geo-referenced triangle mesh built from the dataset / point cloud and ground tiles as today ([world doc §1.1](idea-world.md#11-the-world-a-geo-referenced-triangle-mesh)) | **Decided:** triangle mesh, used for driving, sensing and viewing |
| 3 | Reference frames and global index | ENU / ECEF / map projection; H3 / S2 / custom quadtree ([world doc §3.2–§3.3](idea-world.md#32-reference-frame)) | **Decided:** ITRF2020 ellipsoidal reference; ENU anchor frame per level-16 cell of a custom Web Mercator quadtree (no S2, no H3); one ENU run frame per run; vehicle and sensor frames follow the same convention ([world doc §3.5](idea-world.md#35-one-convention-one-origin-fewer-transformations)) |
| 4 | Name of the world application | World, Stage, Arena, Aviary, Environment, Simulator | **Decided:** World, with the glossary split into *world state* (the World's) and *belief* (a host's) |
| 5 | Name of the driver host | Pilot, Cockpit, Agent Host, Driver Host, Nest | **Decided:** Driver Host (`apps/driver_host/`); the protocol role stays *host* |
| 6 | Name of the Visualizer | Keep Visualizer / Workbench (§6.3) | **Decided:** Workbench |
| 7 | Order inside a step | Two phases / sense first / act first (§3.2) | **Decided:** two phases |
| 8 | Who binds the hosts | Workbench / hosts register / World binds (§4) | **Decided:** the Workbench binds the World and every host |
| 9 | Scenario layout | Sections / referenced files / self-configured hosts (§5.2) | **Decided:** a scenario referencing a world setup and one host setup per host, pinned by content hash; hosts declare their sensors in their host setup |
| 10 | First sensor set | Synthetic / approximate recorded / recorded-trajectory model (§7.2) | **Decided:** synthetic against the mesh (mesh lidar, ideal GNSS/IMU; cameras later) and the `ideal_objects` request, plus `recorded_trajectory` as an example model |
| 11 | Who computes vehicle motion | The model / host helper / dynamics slot (§7.4) | **Decided:** the model; no physics engine or dynamics in Avis |
| 12 | Ground for the models | Query on the World / host reads pack / World snaps (§8.2) | **Decided:** a query on the mesh's ground faces, as a world service (row 36), batched per step (row 26) |
| 13 | Looking back in time | Workbench history / deterministic re-run / checkpoints (§9.3) | **Decided:** out of scope for now; forward only, with pause on marker (§9.5) |
| 14 | Model debug output | Belief geometry only / plus layers, debug API and signals (§9.4) | **Decided:** layers, debug API and signals |
| 15 | Lost host | Pause / drop out (§10.1) | **Decided:** pause; reload from step 0 to continue |
| 16 | Belief to the Workbench | Direct + per-source commit / relay / uncommitted (§10.8) | **Decided:** direct + per-source commit; the World publishes each hosted vehicle's state |
| 17 | Models | Plug-ins / built in / own process (§11) | **Decided:** built into the Driver Host, behind an internal model interface and a compile-time registry |
| 18 | Transport for the sensor API | See [API document §6](idea-driver-world-api.md#6-transport-options) | **Decided:** Zenoh with the custom serializer for every contract; shared memory behind a switch (row 35); no IDL |
| 19 | Order of work | Redesign first / build Driver then split (§13) | **Decided:** redesign first |
| 20 | CPU ray-casting core for `ground`, contacts and `ideal_objects` occlusion ([world doc §6.2](idea-world.md#62-where-sensor-simulation-runs); lidar is on the GPU, world doc §7.3 row 12) | Embree 4 (with its internal task system, no TBB) / an own BVH. Either way two levels (a BVH per tile, a top level over tiles and actor boxes) and a fixed tie-break for hits at equal distance | **Decided:** an own two-level BVH, no dependency: at thousands of rays per second Embree's speed isn't needed, and an own BVH builds in a fixed traversal order and the tie-break (lowest tile id, then lowest triangle index) |
| 21 | Which tiles are loaded at run time (§10.9) | The whole world at `load` / every tile within a fixed radius of every vehicle and sensor pose, loaded before phase 2 with the step waiting for them / background prefetch | **Decided:** an active set by rule (every tile within `R` of each vehicle and sensor pose, `R` from the sensors' ranges), background prefetch, and the step waiting only for a missing active tile; tiles outside the active set are ignored even if loaded; full-detail tiles only for sensors, `ground` and contacts, except the cameras' far ring (row 46) (§10.9) |
| 22 | Rule of the `ground` query (§8.2) | Cast down from a fixed height above the point / the nearest ground face up or down | **Decided:** cast down from `h_up` above the point (2 m) and take the first ground face, drivable or not, reporting its drivable flag; `no_ground` if nothing is hit within `h_down` below the point (5 m). Both values are reported in `world_info`, so a model probing the corridor ground mesh itself (row 26) can apply the same rule. Unambiguous under bridges and overpasses |
| 23 | What counts as a contact (§8.1) | The vehicle box against every triangle / against obstacle faces only; one report per step / start and end events | **Decided:** the vehicle's shape is a contact mesh supplied by the model (named in the host setup, pinned by hash); tested against obstacle faces, actor boxes and other vehicles' contact meshes, within a 2 cm tolerance; kerb contacts as their own type; leaving the drivable area is a separate event; start and end events per contact pair (§8.1) |
| 24 | What `ideal_gnss_imu` is computed from ([API §2.2](idea-driver-world-api.md#22-sensor-models)) | The velocity, angular velocity and acceleration the host reports / derived from successive poses | **Decided:** the reported values, with a consistency check against the pose sequence that raises a warning marker. The IMU part is specific force (acceleration minus gravity, so +9.81 m/s² up at rest) and angular rates in the body frame; GNSS heights are ellipsoidal (WGS84), converted with `avis::geo` |
| 25 | Recorded actors on the mesh (§7.2) | Height from the recorded box / snapped to the mesh | **Decided:** the recorded pose, never snapped; interpolated linearly for position and with slerp for orientation; stationary actors keep their one recorded pose. The conversion measures each actor's height offset against the mesh's ground below it, flags offsets over a threshold (for example 10 cm), including stationary actors on hole-filled road, and stores the offsets in the world asset pack for the Workbench to show |
| 26 | World queries during `advance` (§3.2, [API §4.4](idea-driver-world-api.md#44-world-information-for-driving-models)) | One request per point / one batched request per step, plus the corridor ground mesh / a local ground cache in the Driver Host | **Decided:** one batched `ground` request per step with all of a model's points (one round trip per host per step, about 0.1–0.3 ms on one machine and 1–3 ms on a LAN); models that need many dependent samples within a step (internal sub-steps, their own contact solving) fetch the corridor ground mesh once and probe it themselves. The ground rule runs only in the World; a local cache in the Driver Host could be added later without changing the model interface |
| 27 | Shape of a driving model (§11) | One model per host / a chain of models with defined handovers (perception, planning, control, as in [05 §3](design/05-driver.md#3-step-pipeline)) | **Decided:** one model per host, named by a single `model:` entry in the host setup and built from parts inside as its author likes; shared stages are shared C++ libraries, and debug layers show each stage |
| 28 | Scope of the next iteration ([00 §3](design/00-overview.md#3-scope-of-iteration-1)) | Up to the first end-to-end run / smaller / larger / everything | **Decided:** five milestones (§13): the first end-to-end run (M0–M7, R0–R3), cameras (R4), the compute path on raw data (R5), dynamic actors from removed objects (R6), fusing several drives (R7). Not in it: a second host with ghosts, and worlds from own recordings. Record the scope in 00 §3, and new D-entries in 99 for the decisions it supersedes (D-02, D-06, D-08, D-36, D-44 to D-49, D-51, D-52, D-54, A-01, A-11, A-12, A-28) |
| 29 | Perfect perception ([API §4.3](idea-driver-world-api.md#43-world-services-and-privileged-queries)) | A privileged `object_list` sensor / a privileged request | **Decided:** the `ideal_objects` request, not a sensor; it replaces both the oracle and the exact-actors view |
| 30 | Radar ([API §2.1](idea-driver-world-api.md#21-sensor-kinds-the-fixed-set)) | Specify the kind, no model / ship `box_radar` / drop the kind | **Decided:** no `radar` kind until a model needs it; adding it later is an append-only API change |
| 31 | Sensors on other vehicles ([API §3](idea-driver-world-api.md#3-sensor-models-and-pose-binding)) | `actor` binding for the Workbench only / for everyone, privileged / no `actor` binding | **Decided:** no `actor` binding, for hosts or the Workbench; chase views come from the Workbench's renderer, other viewpoints from a one-shot `capture` at a `world` pose |
| 32 | Subscription changes during a run ([API §4.2](idea-driver-world-api.md#42-subscription-lifecycle)) | Allowed and logged per step / fixed at load / allowed, not recorded | **Decided:** fixed at load for the whole run; observing a sensor key isn't a subscription and never affects the run |
| 33 | The Workbench's lidar view (§9.2) | Observe the lidar key, drop `lidar_sweep` / the World republishes samples as `lidar_sweep` / keep both | **Decided:** observe the lidar key and drop `lidar_sweep` now; the `lidar_points` component and its representation stay |
| 34 | Image encoding by default ([API §5](idea-driver-world-api.md#5-payload-sizes)) | Raw, lossless on the LAN, JPEG on request / always raw / encoded (PNG or JPEG) / defer | **Decided:** raw on one machine, QOI-class lossless across a LAN, recorded PNGs forwarded as stored, JPEG only on request; hashes over decoded pixels |
| 35 | When to verify Zenoh shared memory on Windows ([API §6.3](idea-driver-world-api.md#63-recommendation)) | Before the design / before the World is built, design for plain Zenoh with a switch / drop shared memory | **Decided:** design for plain Zenoh with shared memory behind a switch; the spike runs at the start of M6 |
| 36 | Who may use the non-sensor requests ([API §4.3](idea-driver-world-api.md#43-world-services-and-privileged-queries)) | All allowed and marked / all off unless enabled / two groups | **Decided:** two groups. World services (`ground`, `route`, `world_info`, later `map`) always available and not privileged; privileged requests (`world_geometry`, `tile`, `ideal_objects`) allowed by default, marked, switchable off per host |
| 37 | Textures in `tile` replies ([API §4.4](idea-driver-world-api.md#44-world-information-for-driving-models)) | None / on request / always | **Decided:** none; geometry and per-face attributes only |
| 38 | Sensor samples in the Workbench's commit (§9.2) | 3D samples wait, camera panels don't / nothing waits / everything waits | **Decided:** the Workbench waits for the lockstep samples it shows in 3D, listed per sensor key in `step_result`; camera panels show frames as they arrive |
| 39 | Vehicles per host (§10.3) | One, with a list field / one, a single field / several now | **Decided:** exactly one, with a single `vehicle_state` field; several would need a major protocol version |
| 40 | Compute latency (§10.4) | `actuation_delay` in whole steps / left to each model / real compute time | **Decided:** optional `actuation_delay` in the host setup, whole steps, default 0, passed to the model and applied by it through a library helper; shown in the host panel |
| 41 | Starting processes on one machine (§10.7) | Launcher script / the Workbench starts them / combined build | **Decided:** the Workbench starts a local World and Driver Host from the start, binds them, collects their logs and restarts the Driver Host after a rebuild; no launcher script, no combined build |
| 42 | One-shot `capture` ([API §4.1](idea-driver-world-api.md#41-options)) | None / anyone / Workbench and tools only | **Decided:** Workbench and offline tools only, refused for hosts; non-lockstep, never part of a commit |
| 43 | What sensors see of a hosted vehicle (§8.1) | The contact mesh for everything / a separate display model / boxes | **Decided:** lidar and `ideal_objects` occlusion use the contact mesh; cameras and the Workbench use an optional textured display model, with the contact mesh as fallback; a vehicle's own sensors skip their own vehicle unless `see_own_vehicle: true` |
| 44 | When the run frame is announced (§10.9) | In the `load` reply and `world_info` / a fixed run frame per world in `describe` | **Decided:** in the `load` reply and `world_info`; `describe` carries only what doesn't depend on a run |
| 45 | `ideal_objects` occlusion beyond the active set ([API §4.3](idea-driver-world-api.md#43-world-services-and-privileged-queries)) | Clamp the range to `R` and report it / load tiles along the rays / no occlusion beyond `R` | **Decided:** with `occlusion: mesh` the effective range is at most `R`, reported in the reply with a diagnostic; a world setup can raise `R`; `occlusion: none` stays unlimited |
| 46 | How far cameras see (§10.9) | A view distance feeding `R` / a far ring for cameras only / the backdrop beyond `R` | **Decided:** a far ring between `R` and `R_far` (from the cameras' `max_distance`, default 500 m) at coarse LODs by a fixed distance rule, used only by camera rendering; backdrop beyond `R_far` |

The decisions for the conversion and the world format (tile cutting, surface parameters, the class table, the trajectory pipeline, reflectivity, world versioning, and the questions settled after them) are in [world doc §7.3](idea-world.md#73-decisions).
