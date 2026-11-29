# 01 — System Architecture

## Code placement

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| Error type `avis::error`, `avis::result<T>` | `avis` | `AVIS_LIB` | `include/avis/error.h` |
| Logging facade | `avis::log` | `AVIS_LIB` | `include/avis/log.h` |
| Workbench process (controller, threads, configuration loading, scene stream receiver, local process launcher) | `avis::workbench` | `AVIS_WORKBENCH` | `apps/workbench/` |
| World process (service, step executor, host coordinator, world store, sensor models, scene publisher) | `avis::world` | `AVIS_WORLD` | `apps/world/` ([05](05-world.md)) |
| Driver Host process (service, step executor, World client, models, belief publisher) | `avis::driver_host` | `AVIS_DRIVER_HOST` | `apps/driver_host/` ([05a](05a-driver-host.md)) |
| World builder (offline conversion) | `avis_world` (Python) | — | `tools/world-builder/` ([04b](04b-world-conversion.md)) |

## 1. Context

```mermaid
flowchart LR
    user(["Developer<br/>(watches, pauses, steps)"]) --> workbench
    subgraph gpu["GPU workstation"]
        workbench["Workbench<br/>clock, run files, inspection<br/>Qt Quick + D3D12"]
    end
    subgraph sim["Simulation server with GPU (or same PC)"]
        world["World<br/>simulation owner, world state,<br/>actors, sensor models (GPU)"]
        pack[("World asset packs<br/>geo-referenced mesh tiles")]
    end
    subgraph compute["Model compute (or same PC)"]
        host_a["Driver Host<br/>one driving model, one vehicle"]
    end
    workbench -- "control + clock pulse (step k)" --> world
    world -- "world scene stream, step_result" --> workbench
    workbench -- "load, layers" --> host_a
    world -- "advance k, observe k, sensor samples" --> host_a
    host_a -- "vehicle state, world requests" --> world
    host_a -. "belief + debug stream (direct)" .-> workbench
    world --- pack
    tools["World builder (offline)<br/>recording → mesh world"] --> pack
    pack -. "tiles by hash, through the World" .-> workbench
```

The Workbench controls the run and time; the World owns the simulation; each Driver Host drives one vehicle. **Only the World reads world asset packs and recordings.** Everything the Workbench shows arrives on the scene streams, the sensor keys it observes, or as world tiles fetched through the World ([02 §6](02-communication.md#6-scene-stream)).

## 2. Responsibilities

### 2.1 Workbench: purpose and tasks
The Workbench is where a developer **works on a driving model**: edits the run, runs it, pauses and steps, reads sensor views, debug layers and plots, changes parameters and runs again. It's agnostic to the models: it doesn't interpret sensor data, and it reads no recordings.

| Task | How |
|---|---|
| Open, edit and save a run | A scenario and the world setup and host setups it references ([04 §2](04-scenario-and-dataset.md#2-run-files)), edited as tabs, with worlds, routes and spawns from the World's catalogue and models from each host's ([02 §5.2](02-communication.md#52-world_describe), [§5.3](02-communication.md#53-host_describe)). Only while the simulation isn't running. |
| Find and bind a World and hosts | Zenoh scouting, `describe`, `connect` for the World and each host; or start a local World and Driver Host ([12 §13](12-workbench.md#13-local-processes)) |
| Own the virtual clock and control the simulation | Start, pause, single step, stop, speed, pause on marker ([03](03-simulation-core.md)) |
| Keep the active scene | Empty at the start of a run; built from the World's and each host's scene streams, committed per step and source ([02 §7.3](02-communication.md#73-stream-sequencing-and-commit-per-source)) |
| Show the world | World tiles from a local cache, fetched once from the World ([12 §12](12-workbench.md#12-world-mesh-and-tile-cache)) |
| Render the scene | The scene-agnostic renderer ([11](11-renderer.md)) draws what the scene representation derives from the content ([12 §9](12-workbench.md#9-scene-representation)) |
| Inspect | Entity tree, inspector, free-fly and follow cameras, sensor views, debug layers, signal plots, timeline ([12 §11](12-workbench.md#11-inspection)) |

### 2.2 World: purpose and tasks
The owner of the simulation: it loads the mesh world, moves actors, drives the hosts through `advance` and `observe`, places their vehicles, checks contacts, produces sensor samples against the mesh, answers world services and privileged requests, and publishes the world state ([05](05-world.md)).

### 2.3 Driver Host: purpose and tasks
Runs one built-in driving model and owns its vehicle's pose: moves it in `advance`, hands the model its samples in `observe`, and publishes the model's belief, debug layers, signals and events ([05a](05a-driver-host.md)).

### 2.4 Split of concerns

| Concern | Workbench | World | Driver Host |
|---|---|---|---|
| Simulation clock, step authority, speed | **Owner** | Follower of the Workbench; **leader** of the hosts | Follower of the World |
| Run files | **Owner**: opens, edits, saves; sends each file's content to its application | Receives the world setup | Receives its host setup |
| Simulation state (mesh, actors, ground, time) | Shows it | **Owner** | Sees only its samples, world services and privileged requests |
| Pose of a hosted vehicle | Shows it | Stores the report, uses it for sensors and contacts, never moves it | **Owner** (the model computes it) |
| World and recordings | Loads world tiles by hash, through the World; never reads recordings or packs | **Owner** of the loaded world; reads sequence packs only for recorded frames and sensor checks | None |
| Sensor models | Shows what they delivered | **Runs** them at the vehicles' poses | Declares the sensors, consumes the samples |
| Perception, planning, control | Shows belief, plans, debug drawing, signals | Optional perfect perception on request (`ideal_objects`) | **Runs** them, inside the model |
| Vehicle motion | — | Geometric contact checks only, no physics | Inside the model |
| Time navigation (pause, step, resume; no rewinding) | **Owner** | Follows (restart) | Follows |
| Rendering | Yes | Headless, on a GPU: ray-traced lidar, rasterised cameras | No |

## 3. Deployment

Supported topologies:

1. **Single machine.** All three processes on one Windows 11 PC with a GPU. Zenoh runs in peer mode over loopback, with shared memory between World and host when enabled ([02 §2.1](02-communication.md#21-shared-memory)). The Workbench can start the World and Driver Host itself.
2. **Distributed.** The Workbench on a GPU workstation, the World on a simulation server **with a GPU** (DXR 1.1, §6.3), Driver Hosts on the same or other machines, in one LAN. Zenoh uses peer mode with multicast scouting, or client/router mode with explicit endpoints.

Only the World's machine needs the world asset packs (and the sequence packs, for recorded frames). Hosts and the Workbench need neither.

Multiple independent simulations can share a network. Each Workbench generates a **session id**, binds one World and its hosts, and every session-scoped key is prefixed with it ([02 §3](02-communication.md#3-key-expressions)).

> Iteration 2 runs **one host per session**. The protocol carries host ids, host indices and visibility groups, so a second host needs no redesign.

## 4. Process internals

### 4.1 Workbench

```mermaid
flowchart TB
    subgraph gui_thread["Qt GUI thread"]
        qml["QML UI<br/>menus, tree, inspector, panels, timeline, plots"]
        models["UI models<br/>QAbstractItemModel"]
        camera["Camera controller"]
    end
    subgraph qt_render_thread["Qt scene-graph render thread"]
        rhi_item["QQuickRhiItem renderer<br/>imports shared texture, waits fence, blits"]
    end
    subgraph simulation_thread["Simulation thread"]
        clock["Virtual clock + tick loop"]
        coordinator["Lockstep coordinator"]
        scene_stream["Scene stream receiver<br/>staging per source and step"]
        registry["Scene: EnTT registry + scene graph"]
        run_files["Run-file state"]
        history["Signal and marker history"]
    end
    subgraph frame_chain["Avis frame chain: sender-based, no dedicated thread"]
        extraction["Snapshot extraction + interpolation"]
        render_graph["Render graph build, compile, execute"]
    end
    subgraph thread_pool["Avis thread pool: long-running threads"]
        workers["Parallel workers<br/>recording, decode, tile loading"]
        io_threads["IO threads<br/>io_context.run"]
    end
    zenoh_threads["Zenoh session threads"]

    qml <--> models
    simulation_thread -. "queued signals" .-> models
    models -. "commands" .-> simulation_thread
    camera -- "latest-value camera state" --> frame_chain
    simulation_thread -- "double-buffered snapshot" --> frame_chain
    frame_chain -- "shared texture + fences" --> rhi_item
    coordinator <--> zenoh_threads
    zenoh_threads -- "scene streams, sensor samples" --> scene_stream
    scene_stream --> registry
    render_graph --> workers
    run_files --> io_threads
```

| Thread | Owner | Purpose |
|---|---|---|
| Qt GUI thread | Qt | QML, input events, UI models. It never blocks on simulation or GPU work. |
| Qt render thread | Qt | Renders the Qt Quick scene with Qt's own D3D12 device. The `QQuickRhiItem` renderer displays the latest Avis frame. |
| Simulation thread (pool) | Workbench | Owns the EnTT registry, run-file state, virtual clock and the signal and marker history. Runs the tick loop, talks to the World through the lockstep coordinator, and applies committed steps. |
| Avis frame chain (no thread of its own) | Workbench | A sender chain, re-armed every frame, that runs its stages on parallel workers and resumes on GPU completions, delivered from Qt's event loop through `rhi::completion_driver::poll_completions()` ([09 §5.2](09-rhi.md#52-driving-completions), [17](17-graphics-frames-and-transfers.md)). It extracts the latest snapshot, interpolates, builds and executes the render graph, and writes into the shared texture ring. |
| Parallel workers (`exec::static_thread_pool`, owned by the runtime) | Avis library | Command recording, PSO creation, asset decode, tile loading ([15](15-parallel-scheduler.md)) |
| IO threads (pool) | Avis library | Async IO completions, tile cache reads and writes ([07](07-io-layer.md)) |
| Zenoh threads | zenoh-c | Network IO. Callbacks only enqueue into lock-free queues that the simulation thread drains. |

Ownership rule: **only the simulation thread mutates the scene registry**. Every other thread sees scene data only through snapshots or queued messages.

### 4.2 World

```mermaid
flowchart TB
    zenoh["Zenoh session"] --> service["Service<br/>state machine, heartbeat"]
    service --> executor["Step executor<br/>one thread, deterministic"]
    executor --> actors["Actors"]
    executor --> coordinator["Host coordinator<br/>advance, observe"]
    executor --> contacts["Contacts<br/>CPU BVH"]
    executor --> sensors["Sensor models<br/>GPU lidar, cameras, GNSS/IMU"]
    zenoh --> requests["Request threads<br/>world services, privileged requests"]
    store["World store<br/>tiles, active set, far ring"] --> contacts
    store --> sensors
    store --> requests
    executor --> world_state["World state"]
    world_state --> publisher["Scene publisher<br/>diff, sequence, cache"]
```

The step executor runs on one long-running pool thread, so step semantics don't depend on thread timing; request threads answer from immutable composed states ([05 §3.1](05-world.md#31-which-state-answers-a-request)). GPU work is submitted by the executor and completed by the GPU completion thread.

### 4.3 Driver Host
A service thread (state machine, heartbeat), one step executor thread on which every model call happens, a World client used by the model synchronously, and the belief publisher ([05a §10.1](05a-driver-host.md#101-threads)). Models may create their own threads under the rules of [05a §5.1](05a-driver-host.md#51-calls).

### 4.4 World builder
An offline Python tool, run by hand or in CI, not part of a run ([04b](04b-world-conversion.md)).

## 5. End-to-end data flow for one step

```mermaid
sequenceDiagram
    participant clock as Clock (Workbench simulation thread)
    participant coordinator as Lockstep coordinator
    participant world as World step executor
    participant host as Driver Host step executor
    participant stream as Scene stream receiver
    participant renderer as Renderer (frame chain)
    clock->>coordinator: tick k due (target time ≥ t_k)
    coordinator->>world: step(k, t_k, Δt)
    world->>world: actors to t_k
    world->>host: advance k
    host-->>world: vehicle state at t_k
    world->>world: validate, place, contacts, compose state k, samples
    world->>host: observe k (sample ranges, contacts)
    host->>host: model perceives and decides
    host-->>stream: belief stream, sequences of host-a
    host-->>world: done k (host-a range)
    world-->>stream: world stream, sequences of world
    world-->>coordinator: step_result(k, ranges per source and sensor)
    coordinator->>stream: commit step k once every range is complete
    stream->>clock: apply sources in order, run the representation, record signals and markers
    clock->>renderer: publish snapshot k (with k − 1 transforms)
```

## 6. Error handling policy

The Workbench must **never crash** because of the World, a host or a driving model, and the World must never crash because of a host.

### 6.1 Rules

1. **`std::expected<T, avis::error>`** is the default return type for operations that can fail for expected reasons: IO, parsing, network, model errors, validation.
2. **Exceptions** are reserved for unrecoverable conditions: GPU device removal, out of memory, invariant violations, failed startup capability checks. They are caught at thread boundaries, logged and turned into a controlled shutdown or a fatal error dialog.
3. In **sender/receiver** pipelines, errors travel on the `set_error` channel ([07 §5](07-io-layer.md#5-error-propagation)).
4. **Model boundaries** are exception- and SEH-firewalled in the Driver Host ([05a §8](05a-driver-host.md#8-fault-isolation)).
5. **Process boundaries**: a crash shows up as lost liveliness or as silence. A slow World or host is never a failure: it slows the clock down silently. Faults pause the simulation ([02 §8](02-communication.md#8-failure-handling)).
6. **Programming errors** are checked with `AVIS_CHECK(logger, condition, message)` from the private header `lib/avis/detail/check.h`. Debug builds log at `critical` and call the assertion handler; release builds log at `error` and carry on where the design allows it. Tests install a recording handler with `avis::detail::set_assertion_handler`. Layers may wrap it, for example `AVIS_RHI_CHECK` ([09 §19.5](09-rhi.md#195-testing-hooks)).

### 6.2 Error type

```cpp
namespace avis
{
    enum class error_domain : std::uint16_t { generic, io, parse, network, rhi, graphics, scene, model, protocol, world };

    struct error
    {
        error_domain domain = error_domain::generic;
        std::int32_t code = 0;             // domain-specific code (e.g. generic_error_kind, io::error_kind, HRESULT, protocol status)
        std::string message;               // human-readable, already formatted
        std::source_location location = std::source_location::current();
    };

    template<typename T>
    using result = std::expected<T, error>;
}
```

`avis::error` is cheap to move and printable through `std::formatter`. Domain-specific helpers such as `avis::rhi::check(HRESULT)` convert native codes. The iteration-1 `plugin` domain becomes `model`.

### 6.3 Severity mapping

| Situation | Mechanism | Workbench reaction |
|---|---|---|
| Run file invalid, or a pinned hash differs | `expected` | Error panel with file, line and column; changed files shown for acceptance ([04 §2.6](04-scenario-and-dataset.md#26-hashes-and-changed-files)) |
| World, route, spawn or model not available | `load` status | Load refused, message and diagnostics shown |
| World or host silent, communication error | State change | **Simulation pauses**, status shown |
| Model throws, faults or reports an invalid state | `host_fault` | Simulation pauses on that step, fault text shown, timeline marker |
| World or host process dies | Liveliness lost | Simulation pauses, shown as disconnected |
| Shader file missing | `expected` at load | Startup error dialog, exit |
| Workbench GPU lacks SM 6.6 / bindless tier 3 / enhanced barriers | Startup check | Error dialog, **application does not start** |
| World GPU lacks those features or **DXR 1.1** (raytracing tier 1.1) | World startup check, `gpu_unsupported` at load | The World starts and reports it in `describe`, and refuses every load with `gpu_unsupported`; the connection dialog shows why |
| `DXGI_ERROR_DEVICE_REMOVED` | `set_error` in the frame chain (Workbench), `world_fault` (World) | Workbench: DRED report logged, fatal dialog, controlled exit. World: run paused; loads are refused until it's restarted ([05 §11](05-world.md#11-faults)). |

## 7. Configuration

Configuration is separate from run files. Run files are portable and shared between users. Application configuration is per machine, one independent file per application; none references another.

| File | Location | Contents |
|---|---|---|
| `workbench.yaml` | Next to the executable, deployed from `data/workbench.yaml` (or `--configuration`) | Zenoh configuration (including the scouting timeout), `lockstep: { communication_timeout: 5s, long_step_notice: 2s }`, render settings, runtime settings, `tile_cache: { path, size_limit }`, `local_processes: { world, driver_host }` ([12 §13](12-workbench.md#13-local-processes)), inspection settings (default pause-on-marker kinds, signal history limit), UI preferences, recent scenarios |
| `world.yaml` | Next to the executable or `--configuration` | `world_id`, world asset roots, dataset roots, Zenoh (including `shared_memory`), runtime, logging, `lockstep: { host_communication_timeout, long_step_notice }`, `world_store`, `gpu`, `debug` |
| `driver_host.yaml` | Next to the executable or `--configuration` | `host_id`, Zenoh (including `shared_memory`), runtime, logging, `debug`, `watchdog`, `tile_cache` |

Example `world.yaml`:

```yaml
world_id: world-0
worlds:
  roots: ["E:/avis/worlds"]                 # world asset packs (04a §6)
datasets:
  roots: ["E:/datasets/kitti360-avis"]     # sequence packs as <root>/<recording id>/ (04 §4.1), for recorded frames and sensor checks only
zenoh:
  mode: peer                                # peer | client
  connect: []
  listen: []
  scouting:
    multicast:
      enabled: true                         # answer scouting requests
      autoconnect: []                       # never initiate; the Workbench scouts and connects
  shared_memory:
    enabled: false                          # 02 §2.1; on once the World and the hosts run end to end (task 21)
    provider_size: 256MiB                   # the shared-memory pool; a full pool falls back to the heap
lockstep:
  host_communication_timeout: 5s
  long_step_notice: 2s
world_store:
  memory_budget: 8GiB
  prefetch_horizon: 2s
gpu:
  adapter: auto                             # or an adapter LUID or name
runtime:
  io_threads: 2
  parallel_workers: 0                       # 0 = max(1, hardware_concurrency - 2)
  thread_pool_capacity: 0
logging:
  level: info
  file: "./logs/world.log"
debug:
  enabled: false
  zenoh_lease: 1h
```

Example `driver_host.yaml`:

```yaml
host_id: host-a
zenoh:
  mode: peer
  scouting: { multicast: { enabled: true, autoconnect: [] } }
  shared_memory: { enabled: false }
runtime:
  io_threads: 1
  parallel_workers: 0
logging:
  level: info
  file: "./logs/driver_host.log"
tile_cache:
  path: "./cache/tiles"
  size_limit: 4GiB
debug:
  enabled: false                            # 05a §9; also on when started under a debugger
  zenoh_lease: 1h
watchdog:
  hang_dump_after: 60s                      # minidump when one model call runs this long; off in debug mode
```

Command-line flags override configuration values (`--configuration`, `--log-level` for all; `--world-id`, `--host-id`, `--record-hashes` and `--debug` for World and Driver Host; `--debug-layer`, `--gpu-validation` for the Workbench). World and hosts have no session flag: they wait to be discovered and connected ([02 §2](02-communication.md#2-zenoh-topology-discovery-and-binding)).

## 8. Startup and shutdown

**Workbench startup:**
1. Parse the command line and load `workbench.yaml`.
2. `avis::runtime` initialises logging, the default thread pool, the IO context and the parallel pool ([14](14-library-runtime.md), [06](06-thread-pool.md), [15](15-parallel-scheduler.md)).
3. Force Qt Quick onto the D3D12 backend and create the QML engine.
4. When the Qt scene graph is initialised, read Qt's adapter LUID and create the Avis RHI device **on the same adapter** ([12 §3](12-workbench.md#3-viewport-integration-qquickrhiitem--shared-handles)). Run the capability checks, and fail with a dialog if they don't pass.
5. Load shaders and create pipelines, then start the renderer's frame chain.
6. Start the simulation thread and open the Zenoh session, declaring the Workbench liveliness token. Discovery runs when the user opens *Connect*, or at startup to rebind the last used World; hosts are connected once a scenario is opened ([12 §6.2](12-workbench.md#62-connecting-a-world-and-hosts)); with `local_processes` configured, the Workbench starts them first.

**World startup**: configuration, `avis::runtime`, the RHI device on the configured adapter with the capability check (§6.3), its shaders ([12 §10](12-workbench.md#10-shader-loading)), asset-root scan, Zenoh with scouting replies, liveliness and the `describe`, `connect` and `asset` queryables; then `unbound` ([05 §12](05-world.md#12-configuration-and-cli)). **Driver Host startup** is the same without the RHI and asset roots ([05a §10](05a-driver-host.md#10-configuration-and-cli)).

**Shutdown** happens in reverse: the Workbench stops the simulation (sending `unload` and `disconnect` to the World and every host, and stopping local processes it started), stops the frame chain, waits for the GPU to idle, destroys the RHI, closes Zenoh, then destroys `avis::runtime`. Each component stops its own pool threads and async work first; the runtime then stops the parallel pool and IO, and runs the pool's backstop ([14 §4.2](14-library-runtime.md#42-destruction)).
