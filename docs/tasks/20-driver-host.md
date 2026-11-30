# Task 20 — Driver Host application and the example models

| | |
|---|---|
| Milestone | **1** (the first end-to-end run): the Driver Host with `example_lane_follower` driving the recorded route, `example_constant_speed`, and `recorded_trajectory` for the lidar check. Camera decoding for models is milestone 2 ([task 22](22-milestone-2-cameras.md)). |
| Design | [05a — Driver Host Application](../design/05a-driver-host.md); [02 §5.3, §5.4, §5.8, §5.9](../design/02-communication.md#53-host_describe) (the Workbench-facing side), [02a](../design/02a-world-host-protocol.md) (the World-facing side), [04 §2.4](../design/04-scenario-and-dataset.md#24-host-setup) (host setup), [03 §6](../design/03-simulation-core.md#6-determinism-rules). Decisions D-205, D-211, D-214, D-216, D-217, D-226, D-227, D-236, D-239, D-240, A-96 ([99](../design/99-decisions-and-open-questions.md)). |
| Namespace | `avis::driver_host`, `avis::driver_host::model`, `avis::driver_host::model_library`, `avis::driver_host::models::<name>`, `avis::driver_host::model_testing` (tests) |
| Targets | `AVIS_DRIVER_HOST` (executable `avis_driver_host.exe`) and `AVIS_DRIVER_HOST_COMPONENTS` (object library, linked by the executable and `AVIS_TESTS`); `apps/CMakeLists.txt` adds `driver_host` |
| New sources | `apps/driver_host/`: `main.cpp`, `driver_host_configuration.*`, `driver_host_root.*`, `host_service.*`, `run_executor.h`, `step_executor.*`, `run_load.*`, `model_conversions.*`, `world_connection.*`, `zenoh_world_client.*`, `tile_payload_cache.*`, `sample_receiver.*`, `step_output.h`, `scene_stream.*`, `belief_publisher.*`, `layer_drawing.*`, `fault_firewall.*` (with `fault_firewall_seh.cpp` as its own translation unit), `model_instance.*`, `watchdog.*`, `record_hashes.*`, `command_line.*`; `model/` (`model.h`, `context.h`, `world_services.h`, `privileged_world.h`, `belief_writer.h`, `debug_draw.h`, `signal_sink.h`, `event_sink.h`, `sensor_sample_view.h`, `registry.*`); `model_library/` (`kinematic_bicycle.*`, `delayed.h`, `pure_pursuit.*`, `pid.*`, `route_follower.*`, `ground_cache.*`); `models/example_lane_follower/`, `models/example_constant_speed/`, `models/recorded_trajectory/`; `data/driver_host.yaml`; `apps/shared/application/` (20.1, shared with the World: the crash handler among others) |
| Tests | `tests/driver_host/`: `test_driver_host_configuration.cpp`, `test_model_registry.cpp`, `test_host_service.cpp`, `test_host_load.cpp`, `test_world_client.cpp`, `test_host_step_executor.cpp`, `test_belief_publisher.cpp`, `test_fault_firewall.cpp`, `test_model_library.cpp`, `test_model_conformance.cpp`, `test_example_models.cpp`; `tests/driver_host/model_testing/` (`fake_world.*`, `recording_belief_writer.*`, recorders, the conformance suite) |
| Prerequisites | [Task 13](13-network.md) (network, catalogues, fake World), [Task 14](14-simulation-core.md) (time helpers, seeds), [Task 15](15-scenario.md) (host setup, parameter schema), [Task 16](16-geo-and-world-assets.md) (`avis::geo`, tile payloads, the synthetic world for `fake_world`). It needs no GPU, no dataset and no world asset pack. |

The Driver Host runs **one built-in driving model** and **owns the pose of its vehicle** (05a §1). Per step the World asks it to `advance` its vehicle to `t_k`, then hands it the samples taken at `t_k` in `observe`; the model moves its vehicle with its own motion code, perceives, plans and decides, and the host publishes what the model believes and draws straight to the Workbench. Models are C++ compiled into the host behind an internal interface, with no plug-in SDK, DLLs or C ABI (D-217).

**Not in this task.**
- Camera samples for models (QOI, PNG and JPEG decoding into `sensor_sample_view`; task 22). Milestone 1's sensors are lidar and GNSS/IMU.
- The World (task 19), the Workbench's side (task 12 Part B), the stepper and the cross-process tests (task 21).

```mermaid
flowchart LR
    h1[20.1 Skeleton,<br/>configuration] --> h3[20.3 Service,<br/>state machine]
    h2[20.2 Model interface,<br/>registry, schemas] --> h4[20.4 Load]
    h3 --> h4
    h4 --> h5[20.5 World client,<br/>tile cache]
    h5 --> h6[20.6 Step executor,<br/>samples]
    h7[20.7 Belief publisher] --> h6
    h6 --> h8[20.8 Fault firewall,<br/>watchdog]
    h2 --> h9[20.9 Model library]
    h2 --> h10[20.10 model_testing,<br/>conformance suite]
    h9 --> h11[20.11 Example models]
    h10 --> h11
    h8 --> h12[20.12 Hashes, docs]
    h11 --> h12
```

**Order.** The model side (20.2, 20.9, 20.10, 20.11) needs no network and can be built and tested against `fake_world` in parallel with the host side (20.1, 20.3–20.8). They meet in the executable.

## Conventions for this task
- **Narrow interfaces for models** (05a §2.1): a model's parts take only the interfaces they use; each has a host implementation and a fake in `model_testing`, so a model is unit-tested without a World, a network or a Workbench. `driver_host_root` is the only place that knows concrete types.
- **Every model call happens on the step executor** (05a §5.1), in the order `reset`, then per step `advance`, `observe`. Models don't use Avis's parallel workers (14 §2: no host-run parallelism).
- **Determinism** (03 §6): no wall clock in model logic, the context's seed for randomness, no global mutable state, fixed orders. Debug-layer settings change only what's published.
- **Tags.** `[driver_host][unit]` on fakes; `[driver_host]` with loopback sessions; `[driver_host][fault]` for the SEH tests (not under ASan; see Open points).

## 20.1 Skeleton and configuration
05a §10, 01 §7.

- [x] `apps/driver_host/CMakeLists.txt`: `AVIS_DRIVER_HOST_COMPONENTS` and `AVIS_DRIVER_HOST` (console executable `avis_driver_host`); models are source directories added to the components (13 §2.1.1); `avis_deploy_runtime_dependencies`.
  - *As implemented:* the executable is `<bin>/driver_host/avis_driver_host.exe`, next to its `driver_host.yaml`, `zenohc.dll` and `logs/`. No models yet (20.11).
  - *`AVIS_APPLICATION`* (`apps/shared/application/`, `avis::application`) is new. The World already had the crash handler, the stop signal, the command line and the configuration's common sections, so they moved there and both applications use them. Only the host's own sections, its id option and its usage text are in `apps/driver_host/`. `command_line_options::world_id` became `id`.
  - *Logging:* the component logger `driver` of iteration 1 became `driver_host` (13 §7).
- [x] `driver_host_configuration.*`: `driver_host.yaml` (01 §7: `host_id`, `zenoh`, `runtime`, `logging`, `tile_cache { path, size_limit }`, `debug { enabled, zenoh_lease }`, `watchdog { hang_dump_after }`) with key paths; `data/driver_host.yaml` as the example.
  - *As implemented:* strict like `world.yaml`. The defaults are the example's, with console output on. Paths are resolved against the file's directory. `tile_cache.path` can't be empty, and durations and sizes must be positive. `effective_session_configuration` applies `debug.zenoh_lease`, for 20.3.
- [x] `main.cpp`: the CLI of 05a §10 (`--configuration`, `--host-id`, `--log-level`, `--record-hashes`, `--debug`); debug mode also with `IsDebuggerPresent()`, with a warning at startup (05a §9); `avis::runtime` with `io_threads: 1`; console and file sinks; `crash_handler.*` writes a minidump on an unhandled exception (05a §8).
  - *As implemented:* 05a §10 has the details (defaults without a file, the stop event, the exit codes). `main` waits for the stop signal between starting and stopping the runtime; `driver_host_root` and the service come with 20.3. `--record-hashes` is parsed, with a warning that nothing is recorded until 20.12. `application_threads` is 2 (service and step executor): the tasks that add threads raise it. The crash handler is the shared one, with the prefix `driver_host`.

**Tests** (`test_driver_host_configuration.cpp`): the example parses; defaults; key-path errors; CLI overrides.

*As implemented: 8 cases here, and 3 in `test_application.cpp` (`[application][unit]`: the minidump, moved from the World's tests; the named stop event; the executable's directory). A manual run of both executables started, logged, and stopped through their named events. A real crash of the process isn't tested.*

## 20.2 Model interface, registry, parameter schemas
05a §2, §3, §4.

- [x] `model/model.h` and `context.h`: `advance_input`, `observation` (step, time, `samples` by sensor name, `contacts`, `on_drivable`), `model` (`reset`, `advance`, `observe`, each returning `result`), `model_info` (name, version, description, `parameters_schema` YAML text, `create(context&, const parameter_node&)`), and `context` as a facade over the narrow interfaces plus `seed()`, `timestep_ns()`, `actuation_delay_steps()`, `frame()`, `route()`, `sensors()`, `suggested_thread_count()`, `log()`.
  - *As implemented:* the abstract class is **`driving_model`**: a class `model` in a namespace `model` hides it, so `model::pose` no longer names a type there. `context` is concrete, over `context_interfaces` (references) and `run_facts`, so the host and the tests make one the same way. `sensors()` is filled by the host after `subscribe` (`set_sensors`): it's empty in the creation and `reset`, which come first (02a §3.1).
- [x] The narrow interfaces (05a §2.1): `world_services` (`world_info`, `ground(points)`, `ground_corridor(polyline, width)`, `route(name, timed)`), `privileged_world` (`world_geometry`, `tile`, `ideal_objects`; each may return `refused`), `belief_writer`, `debug_draw` (`line`, `polyline`, `points`, `box`, `arrow`, `text`, each with layer, colour and size; `enabled(layer)`), `signal_sink`, `event_sink`; value types in the model's own namespace, so models don't include protocol headers (see Open points).
  - *As implemented:* the value types are in `types.h` and next to their interfaces. Request errors are `request_error.h`'s (`error_domain::model`). `ground_corridor` returns placed meshes, since `tile` is privileged; `world_geometry` returns handles. `belief_writer` and `debug_draw` return nothing: mistakes become a `host_fault` (20.7). The conversions from and to the protocol come with their users (20.4–20.7).
  - *Checked:* a configure-time check refuses an `avis/network/` include under `model/`, `model_library/` and `models/`, and `test_model_headers.cpp` refuses the network and yaml-cpp in what the interface's headers include in turn.
- [x] `sensor_sample_view`: the header fields and a typed view of the payload (lidar points with channels, a GNSS/IMU record; cameras from task 22).
- [x] `parameter_node`: a read-only view over the merged YAML (from task 15.7's effective parameters) with typed getters, so models don't include yaml-cpp.
  - *As implemented:* an immutable copy of the YAML, so reading it is safe on any thread. A getter throws `parameter_error` with the path: the block is validated, so it's a mistake in the model (05a §4). Values the schema can't describe (unknown keys with nested lists, nulls) aren't readable.
- [x] `model/registry.*` and `AVIS_REGISTER_MODEL(info)`: a compile-time registry collected at static init (with a linker-safe pattern for the object library; see Open points); `find(name)` and `all()` for `describe`.
  - *As implemented:* `model_registry` keeps the infos sorted by name, duplicates included, so the test sees them; `built_in_models()` is the one the macro fills. `info` has to be `constexpr` (a `static_assert` checks it). Checked in Release with a temporary model in the object library: the linker kept it.

**Tests** (`test_model_registry.cpp`, `[driver_host][unit]`): every registered model's schema parses (task 15.7); two models with the same name fail the test; `all()` is in name order.

*As implemented: 8 cases, plus the header check. The test build registers one model, `test_parked`; the host has none until 20.11.*

## 20.3 Service and state machine
02 §2, §5.3, §5.4, §5.9, 02a §3.4, §3.6, 05a §9, §10.

- [x] `host_service.*` on the service thread: opens Zenoh with scouting replies and `autoconnect: []`; declares `avis/host/{host_id}` liveliness (the process's own id) and the `describe` and `connect` queryables; `describe` in every state (models from the registry, `build_id` from the build, `world_host_api` version, binding, `debug_mode`).
  - *As implemented:* modelled on `world_service`, and what they share moved to `AVIS_APPLICATION`: `work_queue.*` (it takes its logger's name now), `service_support.h` (decoding, answering, the completions' gate) and `computer_name`. `build_id` is new there: the PE header's time stamp and image size.
  - *`run_executor.h`* is what the service asks of the run, so the state machine is tested with a scripted executor. `advance` and `observe` are queryables of the service, which keeps the cached replies; 20.6's step executor only runs, publishes and re-publishes (`replay`).
  - *`driver_host_root.*`* opens the session and starts the service; `main` creates it. Until 20.4 its executor answered every load with `load_failed`.
- [x] `connect` with `as_host_id` (A-96): the host's identity in the session is the scenario's id; it declares its session-scoped queryables, publishers and its session liveliness token `avis/{session}/host/{as_host_id}` under it, and watches the Workbench's liveliness; `busy` to another session; `disconnect` and the Workbench's loss unbind. The slot is fixed while bound.
  - *As implemented:* another `as_host_id` from the same session is `busy` too, with the current id. An empty one means the process's own id; one that makes no key is answered with an error reply and binds nothing. The session token is declared last, when the session keys answer.
- [x] 02a §3.6's state machine (`unbound`, `connected`, `loading`, `run { ready, advancing, advanced, observing, faulted }`) with deferred requests while a phase runs; the World's liveliness is watched once loaded, and its loss unloads the run.
  - *As implemented:* the details are in 02a §3.6. The watch starts with the load, so a World lost meanwhile isn't missed. `unload` is asynchronous, unlike the World's: it destroys the model on the executor, so a hanging destructor never stops the service thread.
- [x] `host_status` every 500 ms while loading or in a phase and once when it ends (02a §3.4); `layers` in every bound state, taking effect from the next step (02 §5.9).
  - *As implemented:* `layers` isn't deferred; it applies from the executor's next step. A `set_layers` during a load overrides the load's `enabled_layers`.

**Tests** (`test_host_service.cpp`, `[driver_host]`, loopback): describe in every state; connect with `as_host_id: host-a` from a process started as `host-7` declares the session keys under `host-a`; `busy`; the Workbench's or the World's liveliness loss; heartbeats during a slow phase; every transition of 02a §3.6.

*As implemented: 12 cases, among them the root on a loopback session, and one in `test_application.cpp` for the machine's name and the build id.*

## 20.4 Load
02 §5.8, 02a §3.1, 05a §4, 04 §2.4.

- [x] `load` (on the executor, with `phase = loading` heartbeats): parse and validate the host setup (task 15), find the model (`model_not_found`), validate its parameters against the schema (`invalid_parameters` with paths such as `host.model.parameters.target_speed`; unknown keys warn and pass), create the model with the merged parameters, call `reset(initial_state)`, `register_vehicle` with the contact mesh, display model and privileged switches, `subscribe` every sensor of the setup (a World refusal is `world_refused` with its diagnostics), then reply with the effective parameters, the sensors with their keys and calibrations, and the privileged switches. A successful load starts an empty scene and resets the stream sequence.
  - *As implemented:* `step_executor.*` owns the thread and the run, and replaces 20.3's placeholder; its phases are a `host_fault` until 20.6. `run_load.*` is the load itself. The details (statuses, paths) are in 02a §3.1. The scene and the stream sequence come with 20.7.
  - `world_connection.*` asks the World synchronously, for 20.5's client too. Shutting down cancels the request in progress; there's only a 10 min backstop otherwise.
  - The host setup's checks moved into `simulation::validate_host_setup` (shared with `validate_local`), and `simulation::to_sensor_subscriptions` maps its sensors to the protocol, which 15.9 had left open: names, a camera's calibration (02a §4.3) and the mount's rotation (04 §2.4).
  - The model's context has `placeholder_interfaces.h` behind it: World requests fail and belief goes nowhere, until 20.5 and 20.7.
  - A C++ exception of `create` or `reset` is caught here; SEH faults and the watchdog are 20.8's.
- [x] `unload` destroys the model instance; the host stays bound.
  - *As implemented:* on the executor's thread, as does the process's end.
- [x] Any `load` while loaded restarts at step 0 (a fresh instance; an abandoned instance after an SEH fault is never reused, 20.8).
  - *As implemented:* the old instance is destroyed before the new one is made, so a load that fails leaves no run.

**Tests** (`test_host_load.cpp`, `[driver_host]`, against task 13.13's fake World): a valid load registers and subscribes in that order and replies with the World's effective sensors; an unknown model, an out-of-range parameter and a World refusal give their statuses and diagnostics; a reload creates a fresh model instance.

*As implemented: 10 cases, through the real service. The fake World got scripted refusals of `register_vehicle` and `subscribe`, a `subscribe` that's never answered, and a record of the registrations.*

## 20.5 World client and tile cache
05a §5.2, 02a §6, §7.

- [x] `zenoh_world_client.*` implements `world_services` and `privileged_world` with synchronous calls on the step executor; numbers requests per step (the request index, across both phases; `request_count` starts over at each phase); returns a `refused` reply as an error; never builds tile keys itself (02a §7.1).
  - *As implemented:* the details are in 05a §5.2. The request index was to start over at each phase here, but 02a §6.1 counts it across both, and two requests of one step would have shared a noise seed. 20.6 calls `begin_phase` before each phase.
  - One client per run, the `loaded_run`'s; `placeholder_world` is gone, and `run_interfaces` became `output_interfaces`.
  - No `known_keys`. A key is fetched only if the run's World handed it out.
  - *Open:* privileged requests in `create` and `reset` are declined, since the vehicle isn't registered yet, although 02a §6.1 speaks of a mesh fetched while loading. Registering before creating the model would allow them.
- [x] `tile_payload_cache.*`: tile payloads cached on disk by key (`tile_cache.path`, `size_limit`, LRU), across steps and runs; a payload is fetched only once per key.
  - *As implemented:* by the key without the World's and the tile's id, since the hash, LOD and filter say what the payload is. Also in memory (512 MiB, not configurable), so a model that asks for its corridor every step doesn't decode it every step. A corridor's missing tiles are fetched one after another.
- [x] `ground` is batched by the model (D-226); the client sends one request per call.

**Tests** (`test_world_client.cpp`, `[driver_host]`, fake World): request indices count from 0 per step; a refused `ideal_objects` is an error the model sees; a tile fetched twice comes from the cache the second time; a cache over its limit evicts the oldest.

*As implemented: 9 cases, two of them on the cache alone, and one more in `test_host_load.cpp` (a model that asks while it loads). The fake World answers `route`, `world_geometry` and `tile` too, and its answers can be scripted.*

## 20.6 Step executor and samples
05a §5.1, 02a §3.2, §3.3, §3.5, §5.2.

- [x] `sample_receiver.*`: a subscriber per subscribed sensor key that stages samples by sequence; `wait_for(ranges)` completes when every lockstep range of the step has arrived (duplicates from a retry are dropped by sequence); decoding on parallel workers, joined before the model is called.
  - *As implemented:* `sample_decoding.*` decodes and checks. 05a §5.1 has what is a fault. The wait also ends when the World's liveliness is gone, since the service defers unloading until the phase is done, and after 10 min at the latest. A camera's sample is decoded, but the model gets its header only, until task 22.
  - After declaring the subscribers the load asks the World for `world_info` once (02 §1), if there are sensors; it doesn't count as a request of the model's.
- [x] `step_executor.*`: the `advance` and `observe` queryables. `advance k`: call `model.advance`, **validate** the returned state (finite numbers, unit quaternion, `time == t_k`, the discontinuity rule of 02a §3.2), reply. `observe k`: wait for the sample ranges, build the `observation` (samples by sensor name, contacts, `on_drivable`), call `model.observe`, validate belief geometry indices, **publish the step's belief and debug stream before replying**, reply with the stream range. Step 0's `advance` returns the initial state.
  - *As implemented:* the queryables are the service's (20.3). The World's `check_vehicle_report` moved to `avis/network/protocol/world_host/vehicle_report.*`, so both sides apply the same rule. The model is called at step 0 too, and the check compares its report with the initial state.
  - `step_output.h` is what the executor asks of the belief publisher: start a run, set the layers, give the step's framed messages. `scene_stream.*` publishes them on the host's five scene channels. Until 20.7 `placeholder_output` gives none, so a run's stream is empty; 20.7 implements `step_output` and checks the geometry's indices in `finish_step`.
  - A model's errors and C++ exceptions are caught here and name the model and the call; SEH, and destroying the instance, are 20.8's.
- [x] **Caches** (02a §3.5): the last result of each phase with the stream messages it published; a repeated phase returns the cached reply and re-publishes with the original sequences; the model is never called twice for one phase; a request for the phase in progress is held; any other step is `out_of_order`.
  - *As implemented:* the replies, the held requests and `out_of_order` are the service's (20.3); the executor keeps the last observe's messages until the next `advance`, and `replay` publishes the same bytes.
- [x] Timings per phase in the replies (excluded from hashes).

**Tests** (`test_host_step_executor.cpp`, `[driver_host]`, fake World and a scripted test model): 100 steps in order; a repeated `observe` re-publishes identical messages without calling the model; an `observe` waits for a late lidar sample; a model that reports a NaN pose or the wrong time gives `host_fault` with the violation.

*As implemented: 8 cases. The fake World drives the 100 steps; elsewhere the test sends the phases as the World. The output is scripted too.*

## 20.7 Belief publisher
05a §6, 02 §6, §7.3.

- [x] `belief_publisher.*` implements `belief_writer`, `debug_draw`, `signal_sink` and `event_sink`: entities in the host's id space (`make_entity_id(1, host_index, local)`), children and properties on the World's vehicle entity (never its pose); debug primitives valid for one step, turned into `geometry_update` chunks on one geometry entity per layer, with `clear` each step; drawing into a disabled layer is a no-op and costs nothing on the wire; signals as numeric properties on the vehicle entity; events as `model_event` timeline markers.
  - *As implemented:* 05a §6 has the rules: publishing by difference, the mistakes, and what turning a layer on or off does to its entities. The ids a model gets aren't the published ones, so a model's ids don't depend on the layers: an entity whose layer comes back needs a new published id, since ids are never reused.
  - `layer_drawing.*` batches a layer's primitives into chunks. `step_output::start_run` got the host's id, for the events.
  - `placeholder_interfaces.h` is gone; `driver_host_root` makes the publisher.
- [x] Per step, the stream in 02 §6's fixed order, entities sorted by id, numbered with the host's stream sequence; geometry chunked under the stream limit; `known_layers` collected for the `layers` reply.
  - *As implemented:* a mistake, or a message over the limit, fails `finish_step`, so the step is a `host_fault` and publishes nothing. Numeric properties are published in every step that sets them.

**Tests** (`test_belief_publisher.cpp`, `[driver_host][unit]`): primitives in two layers become two geometry entities with `clear`; a disabled layer publishes nothing; a signal sets a property with its unit; the order and sequences hold; identical inputs give identical bytes.

*As implemented: 11 cases, and one in `test_host_step_executor.cpp` with the publisher behind a running host. The Workbench's side (how it shows the stream) isn't tested here.*

## 20.8 Fault firewall and watchdog
05a §8, §9.

- [x] `fault_firewall.*`: every model call runs through it. A returned error → `host_fault` with the message (the instance stays usable after a reload); an escaping C++ exception → `host_fault` with its text, the instance destroyed and recreated at the next load; an **SEH exception** (access violation, divide by zero) caught by a `__try/__except` thunk in `fault_firewall_seh.cpp` (its own translation unit, no C++ objects with destructors inside the `__try`) → `host_fault` with the exception code, the instance **abandoned** (never called again, its memory leaked deliberately).
  - *As implemented:* `fault_firewall.*` runs one call and says which of the three it was; `model_instance.*` (new) owns the instance with its context and client, makes every call through the firewall, and destroys or abandons it. It replaces `call_model` in the step executor and the `try` blocks of the load. 05a §8 has the rest (what's leaked, the message, what ends the process after all).
  - `zenoh_world_client` holds its own `world_connection`, so an abandoned one refers to nothing of the run.
- [x] `watchdog.*`: writes a minidump once a model call has run longer than `watchdog.hang_dump_after` (60 s); off in debug mode. A hung model isn't a fault: `host_status` keeps the World and the Workbench informed (05a §8).
  - *As implemented:* a third long-running thread of the host (`application_threads` is 3), none in debug mode. Starting and ending a call takes a lock and wakes nobody: the thread looks once per `hang_dump_after`, and when the call it saw running is due, which is never late. `driver_host_root_options::dump_directory` is the log's.

**Tests** (`test_fault_firewall.cpp`, `[driver_host][fault]`, with test models registered only in the test build): a model that returns an error, throws, dereferences null and divides by zero each gives `host_fault` with the right text; after the SEH fault the instance is never called again and a reload creates a fresh one; the watchdog writes a dump for a 2 s hang with a 1 s threshold and none in debug mode.

*As implemented: 11 cases, of which 4 with structured exceptions aren't compiled under ASan. The model sits behind the real step executor, which the test calls itself. The hang's times are shorter (0.3 s of about 1 s). A real stack overflow or heap corruption, which end the process, aren't tested.*

## 20.9 Model library
05a §5.3, §5.4, D-211, D-240.

- [x] `kinematic_bicycle`: a kinematic bicycle integrator over `(t_{k−1}, t_k]` (wheelbase, steering limits and rate, acceleration limits), with the wheel contact points for a batched `ground` per step; it returns a full `vehicle_state` (velocities and acceleration in the vehicle frame, speed, steering angle).
- [x] `delayed<T>`: a ring buffer that makes a decision at step `k` take effect at `k + d` (the actuation delay).
- [x] `pure_pursuit`, `pid`, `route_follower` (projection onto a route polyline with arc length, nearest segment search that's stable along the route), `ground_cache` (holds the corridor ground mesh from `ground_corridor` and applies the `ground` rule locally with the World's `h_up` and `h_down`).

**Tests** (`test_model_library.cpp`, `[driver_host][unit]`): a straight drive at constant speed covers `v × t`; a constant steering angle gives the expected turn radius; `delayed<T>` with `d = 2` returns the decision two steps late; pure pursuit converges onto a straight route from a 1 m offset; `route_follower` projects onto the right segment near a U-turn; `ground_cache` agrees with a fake World's `ground` on the synthetic world's tiles.

*As implemented: 18 cases; 05a §5.4 has the rules. `ground_cache` is compared with the World's own `ground_rule` on the synthetic world, at over 60 000 points, instead of a fake's; that world's tiles meet exactly, so the gaps the weld closes are tested on hand-made tiles. `route_follower::create` fails for a route without two points apart.*

## 20.10 `model_testing` and the conformance suite
05a §2.1, 13 §6.

- [x] `tests/driver_host/model_testing/`: `fake_world` (a flat plane, a straight route, or the synthetic test world's tiles through `avis::world_asset`; scripted `ideal_objects`; switchable refusals), `recording_belief_writer`, signal and event recorders, a scripted sample source.
- [x] The **model conformance suite** (`test_model_conformance.cpp`): every registered model, against `fake_world`, twice with the same seed: `advance` for step 0 returns the initial state; reported times equal `t_k`; outputs are bit-identical across the two runs; no wall-clock reads (a hook that fails if the model calls the host's clock functions; see Open points); its schema parses and its defaults validate. A model that fails it fails the tests.
  - *As implemented:* 05a §2.1 has the runs. `check_conformance` returns what's broken, so the suite itself is tested, with 19 flawed models.
  - *No hook:* as the open point proposes, the second run waits now and then.

*As implemented: 14 cases in `test_model_testing.cpp` (9) and `test_model_conformance.cpp` (5).*

- *`fake_world`* answers with the World's errors, orders and frames; the synthetic one is compared with the World's own request handlers (`world_info`, `ground`, corridors, `world_geometry` of two LODs with its tiles, the timed route). Objects move as scripted: nothing hides them, the range isn't limited, and noise only changes the confidence. Privileged requests are invalid before the registration, as in a load.
- *`model_output.*`* has the recorders. They pass everything on to a `belief_publisher`, so layers, ids and mistakes are the host's.
- *`model_bench.*`* loads and steps a model as the host does (parameters with defaults, create, reset, registration, sensors, the report's check, the frames).
- *`scripted_samples.*`*: each sensor's capture is a function of the step and the vehicle; a lidar over the plane and an exact GNSS/IMU are there.

## 20.11 Example models
05a §7.

- [x] `example_constant_speed`: holds its heading at a constant speed on the ground (a `kinematic_bicycle` with a batched `ground`); the smallest complete model.
- [x] `example_lane_follower` (the reference model): follows the assigned route with `route_follower`, `pure_pursuit` and a speed PID; slows for objects in its path corridor from `ideal_objects` (or ignores objects with `objects: none`); drives a `kinematic_bicycle` with one batched `ground` per step; honours `actuation_delay` with `delayed<T>`; draws its corridor (`planner/corridor`), look-ahead point (`planner/lookahead`) and candidates (`planner/candidates`) as debug layers; publishes `control.steering`, `control.speed_error`, `planner.cost` as signals; emits a `model_event` when it brakes for an object. Its parameters are 05a §4's example schema.
  - *As implemented:* 05a §7 has the rules. The candidates are speeds, since the path is the route; `planner.cost` is the chosen one's. `route_follower` gives out its arc lengths, which locating objects on the route needs.
- [x] `recorded_trajectory`: fetches the timed `recorded_drive` route at load and reports the recording's poses exactly at `t_k` (interpolated), with a discontinuity at step 0 only if the spawn differs; for the `recorded_frames` sensor model (05 §8.4) and the lidar check.
  - *Discontinuity at step 1, not 0:* step 0 has to return the spawn (02a §3.2), so a spawn that differs jumps to the recording at step 1.

**Tests** (`test_example_models.cpp`, `[driver_host][unit]`, on `fake_world` with the synthetic world): the lane follower stays within 0.3 m of the route over the whole route at 8 m/s and stops behind a scripted object in its corridor; with `objects: none` it doesn't; the constant-speed model's heading doesn't drift; `recorded_trajectory` reports the recorded poses within 1 mm; all three pass the conformance suite.

*As implemented: 17 cases. The synthetic world's route is straight and about 50 m long, so the 0.3 m are also checked on a flat world with two 90° bends of 30 m radius, at two timesteps and with actuation delays; stopping is tested on the flat world too. The conformance suite finds the models in the registry. A real run against a World is task 21's.*

## 20.12 `--record-hashes`, logs, docs
03 §6, 02 §5.12, 13 §7.

- [x] `record_hashes.*`: per step an xxh3 of every reply (without `timings`) and stream message, for task 21.
  - *As implemented:* 05a §11 has the lines. The observed samples are in it too (03 §6, and 22.15 expects them), hashed as the World does. The form moved out of the World's recorder into `hash_file.*` in `AVIS_APPLICATION`.
- [x] `log_record`s of `info` and above on `…/log` with the step, the `model.<name>` logger for model logs (13 §7), and `telemetry` (per-model memory, cumulative timings).
  - *As implemented:* the World's `diagnostics_publisher.*` moved to `AVIS_APPLICATION`, with `session_endpoints.h`: `bind` has the process's id in the session too, and `host_service` calls the endpoints around its phases. The per-model memory is the process's, since a host runs one model. `application_threads` is 4.
- [x] Update [05a](../design/05a-driver-host.md) wherever the implementation differs (the model value types, `parameter_node`, the registry mechanism, the conformance hook), add rows to the [README](README.md), and an **As implemented** section here.
  - *As implemented:* the notes are per item, like task 19's; 05a was kept up with each task. The README's rows were there, and those of the open points done are marked.

**Tests:** two identical runs record identical hashes and another doesn't; repeats aren't recorded; `timings` are excluded; a fault is; a model's log and the counters reach the Workbench.

*As implemented: 5 cases in `test_host_step_executor.cpp`, 1 in `test_host_service.cpp` (the endpoints), and the root's case records and publishes too. A manual run of the executable wrote its file and stopped through its event, and refused a file it can't create. Not covered: a failing write (a full disk), two processes' files (task 21.2 and its determinism tests), and a Workbench showing the logs (task 12, Part B).*

## Acceptance criteria
- The Driver Host starts headless with no dataset, pack or GPU, is found by scouting, binds under the scenario's id, and follows 02a §3.6's state machine.
- It loads a host setup against a World, registers its vehicle and subscribes its sensors, and runs `advance` and `observe` with validated outputs, per-phase caches and the belief stream published before each `observe` reply.
- Model errors, exceptions and SEH faults become `host_fault` without taking the process down; an abandoned instance is never called again; hangs produce a dump, not a fault.
- The model library and the three example models pass their tests and the conformance suite; the lane follower follows the route and draws its debug layers.
- All tests pass in Debug, Release and ASan (the SEH tests outside ASan).

## Open points
- **Model-facing types.** *(Done in 20.2, as proposed.)* 05a §2 names types (`contact`, `vehicle_state`, `run_frame`, `sensor_info`) without fixing where they live. Proposed: value types in `avis::driver_host::model`, converted from the protocol by the host, so models compile without network headers and the protocol can change without touching models.
- **Static-init registration in an object library.** *(Done in 20.2: the linker keeps it.)* `AVIS_REGISTER_MODEL` relies on static initialisers, which an object library keeps (unlike a static library). If a model's registration is dropped by the linker anyway, a generated list of model `info` objects replaces it.
- **Detecting wall-clock reads.** *(Done in 20.10, as proposed.)* The conformance suite can't intercept `std::chrono::steady_clock` in model code. Proposed: the suite checks bit-identical outputs under different wall-clock speeds (a model reading the clock for logic diverges), and code review covers the rest.
- **SEH tests under ASan.** *(Done in 20.8, as proposed.)* ASan intercepts access violations itself; the SEH tests are excluded from the ASan run and kept in Debug and Release.
