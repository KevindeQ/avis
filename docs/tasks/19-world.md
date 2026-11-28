# Task 19 — World application

| | |
|---|---|
| Milestone | **1** (the first end-to-end run): the World with GPU lidar (R2), `ideal_gnss_imu`, `ideal_objects`, `ground` and contacts (R3), `recorded_frames` for lidar, and `capture` for the sensor check. The rasterised camera and the far ring are milestone 2 ([task 22](22-milestone-2-cameras.md)). |
| Design | [05 — World Application](../design/05-world.md); [02 §5, §7, §8](../design/02-communication.md#5-message-catalogue) (the Workbench-facing side), [02a](../design/02a-world-host-protocol.md) (the host-facing side), [04 §2.3](../design/04-scenario-and-dataset.md#23-world-setup) (world setup), [04a](../design/04a-mesh-world.md), [19](../design/19-rhi-ray-tracing.md), [03 §6](../design/03-simulation-core.md#6-determinism-rules). Decisions D-201, D-210, D-212, D-215, D-220 to D-226, D-229, D-236, D-243 to D-246, D-262, A-87, A-88, A-91 to A-94 ([99](../design/99-decisions-and-open-questions.md)). |
| Namespace | `avis::world`, `avis::world::geometry`, `avis::world::sensors` |
| Targets | `AVIS_WORLD` (executable `avis_world.exe`) and `AVIS_WORLD_COMPONENTS` (an object library with everything but `main`, linked by the executable and `AVIS_TESTS`, 13 §2.1.1); `apps/CMakeLists.txt` adds `world` |
| New sources | `apps/world/` as in 05 §2: `main.cpp`, `world_configuration.*`, `world_root.*`, `world_service.*`, `step_executor.*`, `host_coordinator.*` (`host_channel.h`, `zenoh_host_channel.*`), `world_store.*`, `geometry/` (`bvh.*`, `two_level_bvh.*`, `ray_caster.*`, `ground_rule.*`), `actors.*`, `routes.*`, `contacts.*`, `sensors/` (`sensor_model.h`, `sensor_model_registry.*`, `acceleration_scene.*`, `raycast_mesh.*`, `ideal_gnss_imu.*`, `recorded_frames.*`, `sample_publisher.*`), `requests/` (`request_dispatcher.*`, `privilege_gate.*`, one handler per request), `world_state.*`, `scene_publisher.*` (`scene_sink.h`, `zenoh_scene_sink.*`), `record_hashes.*`, `crash_handler.*`<br>`data/shaders/world/lidar/` (HLSL), `data/world.yaml` |
| Tests | `tests/world/`: `test_world_configuration.cpp`, `test_world_service.cpp`, `test_world_store.cpp`, `test_world_bvh.cpp`, `test_world_ground.cpp`, `test_world_load.cpp`, `test_world_actors.cpp`, `test_host_coordinator.cpp`, `test_step_executor.cpp`, `test_world_contacts.cpp`, `test_sensor_conformance.cpp`, `test_ideal_gnss_imu.cpp`, `test_raycast_mesh.cpp` (`[gpu]`), `test_world_requests.cpp`, `test_ideal_objects.cpp`, `test_scene_publisher.cpp`; helpers `tests/world/fake_host_channel.*`, `recording_scene_sink.*` |
| Prerequisites | [Task 7](07-graphics-frames-and-transfers.md) (`gpu_completion_thread`, upload and readback queues), [Task 8](08-graphics-shaders-and-pipelines.md) (shader library, pipeline cache, `avis_add_shaders`), `AVIS_SHADER_LOADING` (task 11), [Task 13](13-network.md) (network, catalogues, fake host), [Task 14](14-simulation-core.md) (time helpers, seeds), [Task 15](15-scenario.md) (world setup, parameter schema), [Task 16](16-geo-and-world-assets.md) (geo, pack reader, tiles, actors, routes, dataset readers), [Task 17](17-rhi-ray-tracing.md) (ray tracing), and the synthetic test world of [task 18.9](18-world-builder.md) |

The World owns the simulation (05 §1): on each `step k` it moves the recorded actors to `t_k`, has every host `advance` its vehicle, validates and places the vehicles, checks contacts and the drivable area, composes state `k`, produces the subscribed sensor samples, has every host `observe`, publishes its scene stream and replies with one `step_result`. Between and during the phases it answers world services and privileged requests from immutable composed states. It's a headless console application that needs a GPU with DXR 1.1.

The design is a composition of small components behind interfaces they own (05 §2.2), so this task builds and tests each one against fakes before the executable puts them together: the step executor against `fake_host_channel` and `recording_scene_sink`, the request handlers against a composed state, the sensors through one conformance suite.

**Not in this task.**
- `rasterized_camera`, the far ring at coarse LODs, the renderer's sensor views, camera `capture` and camera recorded frames (task 22).
- The Driver Host (task 20) and the Workbench's side (task 12 Part B). The headless stepper and the cross-process determinism tests (task 21).

```mermaid
flowchart LR
    w1[19.1 Skeleton,<br/>configuration] --> w2[19.2 world_root,<br/>RHI, shaders]
    w1 --> w3[19.3 Service,<br/>state machine]
    w2 --> w4[19.4 World store]
    w4 --> w5[19.5 CPU BVH,<br/>ground rule]
    w3 --> w6[19.6 Load, register,<br/>subscribe]
    w5 --> w6
    w6 --> w7[19.7 Actors, routes,<br/>spawns]
    w3 --> w8[19.8 Host coordinator]
    w7 --> w9[19.9 Step executor]
    w8 --> w9
    w5 --> w10[19.10 Contacts,<br/>drivable area]
    w9 --> w11[19.11 Sensor interface,<br/>ideal_gnss_imu]
    w10 --> w9
    w11 --> w12[19.12 Acceleration scene,<br/>raycast_mesh]
    w11 --> w13[19.13 Sample publishing,<br/>recorded_frames]
    w5 --> w14[19.14 Requests]
    w9 --> w15[19.15 World state,<br/>scene publisher]
    w12 --> w16[19.16 Faults, hashes,<br/>logs, docs]
    w13 --> w16
    w14 --> w16
    w15 --> w16
```

**Order.** Three strands after 19.1: the GPU side (19.2, 19.12), the network side (19.3, 19.6, 19.8), and the CPU world (19.4, 19.5, 19.7, 19.10). The step executor (19.9) joins them; until 19.12 it runs with `ideal_gnss_imu` only. The shared-memory spike (task 13.6) comes before 19.13.

## Conventions for this task
- **Dependency direction** (05 §2.2). Components depend on interfaces they own or that sit below them, never on Zenoh, the RHI device or each other's internals; only `world_root` knows the concrete types. The step executor contains no sensor, contact or protocol logic. GPU components take only the RHI views they use.
- **Determinism** (03 §6, 05 §13): host replies in host-index order; actors, tiles and hosts in id order; the BVH tie-break; seeds from 14.7; no `unordered_map` iteration for logic; no wall clock except for pacing, heartbeats and timeouts.
- **Threads** (05 §2.1): main, Zenoh, service, step executor, two request threads, GPU completion, IO; all except main and Zenoh's are long-running pool threads. Every class documents its thread, checked with `AVIS_CHECK` on the `world` logger.
- **Tags.** `[world][unit]` for CPU components on fakes; `[world]` for tests with loopback sessions; `[world][gpu]` for lidar and acceleration structures (skipped without DXR 1.1, D-303).

## 19.1 Skeleton and configuration
05 §2, §10, §12, 01 §7.

- [x] `apps/world/CMakeLists.txt`: `AVIS_WORLD_COMPONENTS` (object library) and `AVIS_WORLD` (console executable `avis_world`), linking `AVIS_LIB`, `AVIS_SHADER_LOADING` and yaml-cpp; `avis_deploy_runtime_dependencies` (task 13.1); `avis_add_shaders` for `data/shaders/world/` into `<bin>/world/data/shaders/world/`.
  - *As implemented:* `AVIS_SHADER_LOADING` didn't exist yet: the manifest parser was still the Workbench's. It's now in `apps/shared/`, where 12 §10 and 13 §2 place it, next to a second small library the design didn't have, **`AVIS_YAML_READING`**. The Workbench's `yaml_reading` (typed reads with key paths and positions, task 12.1) moved there as `avis::yaml_reading`, so the World's configuration shares it instead of copying it. The parser moved as `avis::shader_loading::parse_shader_manifest`. Its "unsupported format" message now says "this build reads 1 to 2" instead of "this Workbench reads". The reader gained durations (`<integer><ms|s|min|h>`, as Zenoh's), sizes (`<integer>[B|KiB|MiB|GiB|TiB]`), path lists and `check_keys`.
  - *The executable* is `<bin>/world/avis_world.exe`, next to its own `world.yaml` and `zenohc.dll`, and later its shaders and `logs/`. Components include each other as `"world/<file>.h"` from `apps/`, so `command_line.h` can't collide with the Workbench's in `AVIS_TESTS`. `dbghelp` is linked for the minidumps.
  - *Shaders:* `data/shaders/world/` has no shaders until the lidar's (19.12), and `avis_add_shaders` refuses an empty list. So the call is made only when the glob finds a `.hlsl` (headers under `include/` excluded). 19.2's startup load therefore needs 19.12's first shader, or a test seam.
  - *Logging:* `world` is a component logger now (`log::component_loggers`), next to `driver`.
- [x] `world_configuration.*`: parse `world.yaml` (01 §7's example: `world_id`, `worlds.roots`, `datasets.roots`, `zenoh`, `lockstep.host_communication_timeout`, `lockstep.long_step_notice`, `world_store.memory_budget`, `world_store.prefetch_horizon`, `gpu.adapter`, `runtime`, `logging`, `debug`), with key paths and positions like `workbench.yaml` (task 12.1). `data/world.yaml` is the example.
  - *As implemented:* `runtime` and `logging` go through `runtime_configuration::parse`, and `zenoh` through `network::parse_session_configuration`. Their errors get the file name in front, like the World's own. The rest is read with `yaml_reading`. The Workbench rewrites `workbench.yaml`, so it keeps unknown sections. `world.yaml` is only read, so it's **strict**: an unknown key at the top or in a World section is an error with its key path.
  - *The World's defaults* differ from the library's where the file is silent. `scouting.multicast.autoconnect` is `[]` (02 §2: answer scouting, connect to nobody). `io_threads` is 2. `logging.console` is on. `logging.file` is `logs/world.log`.
  - *Paths:* relative roots and the log file are resolved against the configuration file's directory (`resolve_paths`). The Workbench resolves its log file against the executable's directory instead. For the deployed file the two are the same.
  - *Checks:* `world_id` must be a key-expression id (`network::keys::is_valid_id`), and durations and sizes must be positive. `gpu.adapter` stays a string until `world_root` resolves it (19.2). `effective_session_configuration` applies `debug.zenoh_lease` as the lease in debug mode, for 19.3.
  - *`data/world.yaml`:* 01 §7's example with this machine's roots (`D:/Data/avis/worlds`, `D:/Data/avis/packs`) and `console: true`.
- [x] `main.cpp`: the CLI of 05 §12 (`--configuration`, `--world-id`, `--log-level`, `--record-hashes`, `--debug`); debug mode also when `IsDebuggerPresent()` (05 §10); `avis::runtime` with `io_threads: 2`; console and file log sinks (13 §7); waits for Ctrl+C or a stop event; shuts down in 05 §2.1's order.
  - *As implemented:* the command line is parsed in `command_line.*`, a component, so the tests reach it. `--option value` and `--option=value` both work, and the last one wins. `--help` prints the usage. An unknown argument is an error (exit code 2). `apply_command_line` overrides `world_id`, sets the level of every logger (dropping `logging.levels`), and turns debug mode on. `--record-hashes` is parsed and logged as not recorded yet (19.16).
  - *Missing configuration:* without `--configuration`, a missing `world.yaml` next to the executable means the defaults, with a warning. A missing file named by `--configuration` is a startup error (exit code 1).
  - *The stop signal* is a manual-reset event. The console handler sets it on Ctrl+C, Ctrl+Break, closing the console, logoff and shutdown. A close waits up to 4.5 s for `main` to finish. The event is named `Local\avis_world_stop_<pid>`, so a launcher without a console (the Workbench's local processes, 12 §13) can stop the World cleanly.
  - *Threads:* `application_threads` is 5: the service, the step executor, two request threads and the GPU completion thread. `world_root` (19.2) and the service (19.3) are still to come, between the start and the wait.
- [x] `crash_handler.*`: an unhandled-exception filter that writes a minidump to `logs/` (05 §11).
  - *As implemented:* `install_crash_handler(directory)` sets the unhandled-exception filter and a `std::terminate` handler, so an uncaught C++ exception leaves a dump too. Both write `<log directory>/world_<yyyymmdd>_<hhmmss>_<pid>.dmp` (threads, stacks, data segments, handles, indirectly referenced memory) and print its path on stderr. The filter then ends the process with the exception's code; the terminate handler calls `abort`. `write_minidump` is callable on its own.

**Tests** (`test_world_configuration.cpp`, `[world][unit]`): the example parses; defaults; key-path errors; the CLI overrides the file.

*As implemented: 10 test cases.*
- *Examples:* 01 §7's example parses to its values. The checked-in `data/world.yaml` parses to the defaults apart from its roots, with its log file resolved next to it.
- *Defaults:* the defaults, partial sections, and explicit values winning over the World's own defaults.
- *Errors:* 15 bad values, each with its exact "world.yaml:line:column: key path: message". The library's sections get the file name in front.
- *Files:* relative paths are resolved; a missing file is `not_found`; a malformed one names its file.
- *Command line:* every option, both forms, the last one winning, a non-ASCII path, and six refusals. The overrides, including `--log-level` dropping the per-logger levels.
- *Debug mode and dumps:* debug mode from the file, the flag or a debugger, and the lease it gives Zenoh. A minidump written, starting with `MDMP`.

*After the move, the Workbench's tests pass: `[workbench][unit]`, the shader and manifest tests, and `avis_workbench_ui_tests`. A manual run of `avis_world.exe` started, logged, and stopped through its named stop event.*

## 19.2 `world_root`, RHI and shaders
05 §2.2, §12, 19 §1, 01 §6.3.

- [x] `world_root.*`: the composition root. Creates the RHI device on `gpu.adapter` (`auto` prefers a DXR 1.1 adapter, task 17.1), **without** `require_raytracing`, reads `raytracing_tier`, and keeps a `gpu_report { adapter_name; features_ok; missing[] }` for `describe` (02 §5.2). Creates the views each component takes, the `graphics::gpu_completion_thread`, and every component of 05 §2.2.
  - *As implemented:* `world_root::create(configuration, options)` creates the device, the completion thread and the shader library. The views and the components join it with the tasks that write them (19.3 on); nothing takes a view yet.
  - *`gpu_report`:* `{ adapter_name, features, missing[] }`, with `features_ok()` and `to_protocol()` giving the `gpu_info` that `describe` sends. `features` is the protocol's `gpu_features` (task 13), not a bool. `make_gpu_report(capabilities)` sets shader model 6.6, binding tier 3 and enhanced barriers, which the capability gate guarantees, plus DXR 1.1 when the tier is 1.1. Otherwise it names the tier the adapter has.
  - *No usable adapter:* when device creation fails with `unsupported_hardware` or `adapter_not_found` (no adapter passed the gate), the World still starts (01 §6.3). `make_gpu_report(error)` then reports no features and the RHI's reason, and the World runs with no device and no completion thread. Any other creation failure is a startup error.
  - *`gpu.adapter`:* `resolve_adapter` maps `auto` to `adapter_preference::prefer_raytracing`. A LUID is written `<high>:<low>` in hex, the way the RHI logs it (`00000000:00012BEA`). Anything else is a part of an adapter's name, ignoring case, and the first match wins. A named adapter may be WARP. A LUID or name that matches nothing is a startup error listing the adapters there are.
  - *RHI addition:* listing the adapters needed one: **`rhi::enumerate_adapters(include_software)`**, the candidates adapter selection would try, created without a device (09 §4.5).
  - *Options:* `world_root_options` carries the shader directory (`default_shader_directory`, `<exe>/data/shaders/world`), and for tests the debug layer and WARP as a fallback for `auto`.
- [x] Shader loading: the lidar shaders' library from `<exe>/data/shaders/world/` through `AVIS_SHADER_LOADING` (12 §10), at startup. A missing or broken manifest is a startup error that ends the process with the message (05 §12).
  - *As implemented:* 12 §10's `shader_directory_loading.*` now exists in `apps/shared/shader_loading/`: `load_shader_directory(context, directory, deployment_hint)` and `load_shader_directory_now(…, step)`. The Workbench's renderer shader loading was that code, so it now calls it with its own hint and step. `shader_manifest_file_name` lives there only.
  - *World errors:* a World failure reads "the World's shaders could not be loaded: manifest.yaml not found in <directory>; was the World built and deployed with its shaders? (…)". The shaders load even without a device, so a broken deployment shows on every machine.
  - *No shaders yet:* the World has none until 19.12. The build then writes an empty format-2 manifest into `<bin>/world/data/shaders/world/` (`file(GENERATE)`), so the startup load runs the same way and loads 0 shaders. With shaders, `avis_add_shaders` targets `AVIS_WORLD_COMPONENTS`, so the tests get them too. The directory is the target's `AVIS_SHADER_OUTPUT_DIRECTORY`, which the tests read as `AVIS_TEST_WORLD_SHADER_DIRECTORY`.
- [x] Shutdown: components stop their threads in 05 §2.1's order, then the GPU goes idle, then the completion thread stops, then the device.
  - *As implemented:* `~world_root` calls `wait_idle`, then destroys the completion thread, the library and the device, in that order. `main` destroys the root before the runtime. A failed `world_root::create` ends the process with exit code 1; the message is on the console log, or on stderr when console logging is off.

**Tests** (`test_world_service.cpp` start-up cases): `world_root` starts and stops cleanly on the development GPU and on WARP (where `gpu_report` says DXR 1.1 is missing), with no live GPU objects at exit. *From task 17:* the WARP of Windows 11 build 26300 reports tier 1.1, so the missing-DXR case needs an adapter without it, or a test seam.

*As implemented: 6 test cases.*
- *The seam:* `make_gpu_report` is pure, so the missing-DXR case is a unit test over capabilities with tier none and 1.0. It also covers the no-adapter report.
- *`gpu.adapter`:* `auto`, a LUID in either case, a name ignoring case, WARP by name, the first match, and the unknown-name and unknown-LUID messages.
- *`[world][gpu]`:* `enumerate_adapters` with and without WARP. `world_root` starts and stops on the development GPU (an AMD Radeon RX 7800 XT, tier 1.1) and on WARP named in `gpu.adapter`, with the debug layer on and no error on the `rhi` logger, and loads 0 shaders. An unknown adapter, a missing manifest and a broken one are refused with their messages.
- *Live objects:* the RHI reports them only to the debugger output (`ReportLiveDeviceObjects`), so "none at exit" is checked as no D3D12 error during the root's life and teardown.

*A manual run of `avis_world.exe` chose the RX 7800 XT, loaded 0 shaders, and stopped cleanly.*

## 19.3 Service and state machine
02 §2, §5.2, §5.4, §5.11, §7.1, 05 §2.1, §10.

- [x] `world_service.*` on the service thread: opens Zenoh with scouting replies and `autoconnect: []` (02 §2); declares `avis/world/{world_id}` liveliness and the `describe`, `connect` and `asset` queryables; answers `describe` in every state with the catalogue from `world_asset::scan_roots` (task 16.5: worlds with routes, spawns, recorded time, main drive, capabilities), the sensor-model catalogue (19.11), world services and privileged requests, `gpu_report` and `debug_mode`.
  - *As implemented:* `world_root` opens the session with `effective_session_configuration` (19.1: `autoconnect: []`, and the debug lease) and starts `world_service::start(session, executor, pool, description)`, the last component it creates and the first it stops. The service declares the liveliness token and the `describe` and `connect` queryables. Their handlers only post to the service thread.
  - *The service thread* is a `work_queue` (`work_queue.*`): a serial queue on one long-running pool thread, with timed work for the heartbeat. The step executor's and the request threads will use it too.
  - *`asset` isn't declared yet:* it comes with its handler in 19.14, which reads the tiles.
  - *`describe`* comes from a `world_description` that `world_root` builds once. `world_catalogue.*` turns `scan_roots`' usable packs into `world_entry`s: the manifest hash as 16 hex digits, the anchor cells and WGS84 box as the extent, and the capabilities. It logs every root and pack it can't use, with the reason.
  - *The rest of `describe`:* the GPU report, the debug mode with its lease, the build's version (`PACKAGE_VERSION`) and the machine's name. The datum is the default WGS84 one. The sensor models, world services and privileged requests are empty until their registries exist (19.11, 19.14). A world added to a root needs a restart.
- [x] `connect` with a session id → `ok` (declares the session-scoped queryables and publishers, watches `avis/{session}/workbench`), `busy` to another session, `version_mismatch` on a different major. `disconnect` and the Workbench's liveliness loss unbind (implicit unload).
  - *As implemented:* `ok` declares the `disconnect`, `load`, `step` and `unload` queryables and the `world_status` publisher (best effort, drop), and watches the Workbench's token. The World–host keys come with 19.6, and the scene publishers with 19.15.
  - *Reconnecting and stale notices:* a second `connect` from the bound session is `ok` again. A liveliness notice from an earlier session's watch is ignored.
  - *A garbled request:* a `connect` gets an error reply, a `load` gets `invalid_setup`, and a `step` gets `data_error`, as the fake World does (13.13).
- [x] 02 §7.1's state machine (`unbound`, `connected`, `loading`, `waiting_for_hosts`, `run { ready, stepping, faulted, ended }`) with **deferred** requests (queued and applied when the executor returns), held step retries (`incoming_query` moved into the service, task 13.4), the cached result of `next_step − 1`, and `out_of_order`, exactly per 02 §7.1's table.
  - *As implemented:* the service holds no run logic. It drives **`run_executor`** (`run_executor.h`), an interface it owns and the step executor will implement (19.6, 19.9):
    - `load`, `step`, `resume` (a `host_unresponsive` step's retry), and `replay` (a retry of the last committed step: the executor re-publishes, and the service answers with the cached result) are asynchronous, one at a time;
    - `unload` is synchronous;
    - `hosts_ready()` and `progress()` may be read from any thread.
  - *`waiting_for_hosts` → `ready`:* checked when the load ends (a run with no hosts is ready at once), and when the executor calls `world_service::hosts_changed()`.
  - *The table:* the deferred requests run in order when the operation ends, stopping at one that starts another. Held retries are answered with the step's result. A replay shows as `stepping`, then returns to `ready` or `ended`. In `faulted`, the step's own retry is the cached result, or a resume after `host_unresponsive`. In `ended`, the last step's retry is a replay, and every `k ≥ step_count` is `end_of_data`.
  - *Echo:* the service sets `step_index` in a result itself; it doesn't trust the executor's echo.
  - *A single completion:* a step's completion is its result. The executor publishes the step's messages before it completes, so "step `k + 1` while `k`'s result is out" (the fake's `publish_after_reply`) can't happen.
  - *Until 19.6:* `world_root` uses a `no_run_executor` that refuses every load with `load_failed` ("this World can't load runs yet (task 19.6)"). The state machine already runs as it will.
- [x] `world_status` every 500 ms while a `load` or `step` runs and once when it ends (02 §5.11), with the phase, elapsed time, `waiting_for[]` from the host coordinator (19.8) and the published counts. Debug mode opens Zenoh with `debug.zenoh_lease` and reports itself in `describe`.
  - *As implemented:* a beat at the start of an operation, then every `heartbeat_interval` (`world_service_options`, 500 ms), then once with the new state when it ends. Each beat is timed work on the service thread, so it never races the state. The phase, elapsed time, `waiting_for[]` and the published counts come from `run_executor::progress()`. `step_index` is the step in progress (0 during a load).

**Tests** (`test_world_service.cpp`, `[world]`, loopback, with the executor replaced by a scripted one): describe in every state; connect, `busy`, disconnect, the Workbench's liveliness loss; every row of 02 §7.1's table, including a held retry answered once, deferred `load` during `stepping`, `not_ready` in `waiting_for_hosts`, cached results in `faulted` and `ended`; heartbeats every 500 ms during a 3 s step.

*As implemented: 5 test cases, on `network_fixture`'s loopback sessions with a `scripted_executor` (per-step delays and statuses, a resume status, load delay and status, and counts of what it was asked).*
- *`describe`:* answered unbound, connected, loading, waiting for hosts and stepping, with the binding, catalogue, GPU and debug mode.
- *Binding:* `version_mismatch`, `busy` to another session, reconnecting, `disconnect` with its implicit unload, and the Workbench's liveliness loss.
- *The table, section by section:* `connected`; `not_ready` and a load restarting `waiting_for_hosts`; a failed load; `ready` with the cached retry (the replay's own result ignored) and `out_of_order`; a held retry answered once with one execution; `load`, `unload` and `disconnect` deferred during `stepping`, and requests deferred during `loading`; `faulted` with its cached result, and resumes after `host_unresponsive`; `ended` with `end_of_data` from `step_count` on; `unload`.
- *Heartbeats:* 6 to 8 beats 350–800 ms apart during a 3 s step, with the executor's phase and `waiting_for`, a last beat in `ready`, and none afterwards.
- *Discovery:* `world_root` makes the World discoverable on a loopback session (`[world][gpu]`).

*The service tests passed four runs in a row. A manual run of `avis_world.exe` listed the KITTI-360 world it found under `D:/Data/avis/worlds`, became discoverable, and stopped cleanly.*

## 19.4 World store
05 §5.1, §5.2, §3 (prefetch).

- [x] `world_store.*` implements `tile_source` (read a tile, loading a missing one for the read, used by `ground` outside the active set) and `tile_residency` (make the active set resident); consumers get only `tile_source` (05 §2.2).
  - *As implemented:* both interfaces are in `tile_source.h`.
    - `tile_source` has `active()` (the last active set, a snapshot sorted by tile id), `tiles_near(point, radius)` (where `ground` looks), `read(tile, done)` and `read_now`.
    - `tile_residency` has `open(pack, frame)`, `set_active_radius`, `ensure_active(centres, done)` and `close`.
    - A resident tile is an immutable `resident_tile` (the welded `run_tile` and its bytes) behind a `shared_ptr`, so a reader keeps it alive past its eviction.
  - *Callbacks, not senders:* the codebase has no type-erased sender (`sender_of.h`), so the interfaces complete through callbacks, as `run_executor` does.
  - *Not wired into `world_root` yet:* the step executor (19.6) is its first consumer and creates it there.
- [x] Residency: tiles loaded with task 16.6 (load, run-frame conversion, welding against resident neighbours), each with its CPU BVH (19.5) and, when a sensor needs it, its BLAS (19.12). LRU eviction over tiles outside every active set, within `world_store.memory_budget`.
  - *As implemented:* loads run on the store's loader threads (2 long-running pool threads, 05 §2.1's IO threads). Each one waits on `load_tile` through the store's asset cache, then runs `to_run_frame` and `weld_borders`. Active tiles and reads are queued before prefetch.
  - *Welding doesn't depend on residency:* "against resident neighbours" would make a tile's vertices depend on load order. Instead, a tile is welded against the borders of **every** neighbour the world has, as loaded. A neighbour that isn't resident is loaded for its borders only, and every tile's raw borders are kept for the world (they're small). Since `weld_borders` snaps to the lowest tile id's copy and its groups never reach beyond a tile's 8 neighbours, the result is the same bit for bit whatever is resident. 05 §5.1 says so now.
  - *Eviction:* least recently used over resident tiles outside the active set, whenever the resident bytes are over the budget. Active tiles stay even when they alone are over it; that's warned once per world.
  - *What's resident:* only full-detail tiles (`leaf_level`). The far ring's coarse LODs come with the cameras (task 22). The BVH (19.5) and BLAS (19.12) go into `resident_tile` with their tasks.
- [x] **Active set** (D-221): every tile within `R` of each hosted vehicle and of each `world`-bound sensor; `R` = the largest subscribed lidar range or camera `max_distance` capped at 200 m, plus 25 m, or the setup's `active_radius`; fixed once every host has subscribed. A world that lies within `R` everywhere is loaded whole. Only active tiles, at full detail, take part in lidar, contacts and occlusion.
  - *As implemented:* `active_radius(lidar_ranges, camera_max_distances, setup)` computes `R`. A setup's `active_radius` makes it larger, never smaller (05 §5.2's "or larger"). 19.6 calls it once every host has subscribed.
  - *The selection:* at `open`, the store computes each full-detail tile's run-frame box once, from the index entry's eight corners, as `tile_index::tiles_near` does. The set is every tile whose box meets a centre's circle of radius `R`, in x and y.
  - *"Within `R` everywhere":* the world's horizontal diagonal is at most `R`. Every tile is then active, wherever the centres are, and the set says `whole_world`.
- [x] **Prefetch** on IO threads and parallel workers: tiles around each vehicle's pose extrapolated by its velocity over `prefetch_horizon` (2 s); `ensure_active(poses) → sender` completes when every active tile is resident, so a step waits only for a missing active tile and results never depend on load timing. A restart of the same world keeps resident tiles (05 §4).
  - *As implemented:* `ensure_active` completes once every active tile is resident, then publishes the set. Then it queues the prefetch: the tiles within `R` of each centre's position extrapolated along its velocity, sampled at most every `R/2` up to `prefetch_horizon`. Prefetch never loads past the budget.
  - *On the loader threads only:* the conversion and the weld are short, so they don't go to the parallel workers. The BVH builds (19.5) will.
  - *A restart:* `open` with the same pack directory and manifest hash in the same run frame keeps every resident tile and starts with an empty active set. Another world or frame drops them.
- [x] Telemetry counters: resident tiles and bytes, prefetch hits and misses, waits.
  - *As implemented:* `world_store::telemetry()` also counts loads, border-only loads, load failures, evictions and the total wait time. Reporting them (the heartbeat's progress, the log) comes with the step executor (19.6, 19.9).

**Tests** (`test_world_store.cpp`, `[world]`, synthetic test world): the active set for a pose equals a brute-force selection; a step whose active tile isn't resident waits for it and the composed set is the same as with everything preloaded; eviction never evicts an active tile and keeps the budget; a restart keeps tiles.

*As implemented: 6 test cases on the synthetic world in its anchor's run frame, with a runtime that has room for the loader threads.*
- *`active_radius`* (`[world][unit]`): the margin, the camera cap, and a setup's radius.
- *Brute force:* a grid of poses at three radii against the test's own selection, with `tiles_near` too. Two centres select the union; a world within `R` is whole wherever the centre is.
- *Waiting and determinism:* a drive across the four tiles and over the corner where they meet, against a store that preloaded the whole world. Every active tile is bit-for-bit the same (positions, normals, indices, bounds, borders). The lazy store waited four times and loaded neighbours for their borders.
- *Eviction:* within a two-tile budget, each step's tile stays resident and the budget holds, over two laps. With a 1-byte budget, the two active tiles stay, and go once they leave the set.
- *Restart:* the same world in the same frame keeps its four tiles, with no loads and no waits. Another frame and `close` drop them.
- *Reads and prefetch:* a read loads a tile outside the active set without changing the set, and a second read finds it resident. A tile the world doesn't have is `tile_missing`. A moving vehicle's tile ahead is prefetched, and the next step there doesn't wait.

*The store tests passed six runs in a row.*

## 19.5 CPU two-level BVH and the `ground` rule
05 §5.3, 02a §6.2, D-220, D-222, A-88.

- [x] `geometry/bvh.*`: a per-tile BVH with an SAH build and a fixed traversal order (no dependency), over `f32` run-frame triangles with per-face flags (ground, drivable, obstacle, class).
  - *As implemented:* `bounding_hierarchy` is a binned SAH build (16 bins, leaves of up to 4, depth capped at 48) over primitive boxes, with a stack traversal that visits the nearer child first. The per-mesh BVH and the top level share it.
  - *`mesh_bvh`* keeps each face's `f32` triangle, flag byte and class. Rays and triangle tests run in `f64` (Möller–Trumbore, both sides, edges inside within 1e-9), so a ray along a shared edge hits both triangles and the tie-break decides.
  - *The face flags:* `face_flags_of(class, normal)` follows the class table. A ground class at or below the slope limit is ground (drivable when its class is). Anything else, including a ground class steeper than the limit or facing down, is an obstacle: kerb sides are obstacles, kerb tops ground. `unknown` takes ground or obstacle from the slope alone (04b §8.2).
  - *Built at load:* the world store builds each tile's BVH as it loads it, and counts its memory against the budget (`resident_tile::bvh`). A mesh without flags (an actor box, a contact mesh) has obstacle faces.
- [x] `geometry/two_level_bvh.*`: a top level over the active tiles, the actor boxes and the hosted vehicles' contact meshes, rebuilt each step for moving entries.
  - *As implemented:* `two_level_bvh::build(instances)` builds the top level over instances of mesh BVHs, each with a rigid transform into the run frame (identity for tiles), an entity id and a visibility group. The top level is small, so the step executor (19.9) rebuilds it whole each step rather than refitting the moving entries.
- [x] `geometry/ray_caster.*` (`ray_caster` interface, `bvh_ray_caster`): `cast(rays, filter) → hits` (nearest hit with tile id, triangle index, entity id, distance, normal) and `overlap(mesh, transform, filter, tolerance) → contacts`. **Tie-break** at equal distance: lowest tile id, then lowest triangle index; for entities, lowest entity id. Filters by face flags and by visibility group.
  - *As implemented:* a hit also carries its point, face flags and class.
  - *Tie-break between tiles and entities:* tiles win. The instances are sorted into the tie-break order at build, so the result depends neither on their order nor on the traversal. 05 §5.3 says so now.
  - *`ray_filter`:* a face mask, tiles and entities on or off, one excluded entity (the sensor's own vehicle), and `sees(group)` for the visibility groups (19.7 supplies the rule).
  - *`overlap`* gives one contact per tile or entity and class of its faces, with the closest pair's triangles, their distance (0 when they intersect) and the midpoint in the run frame. The distances are exact triangle–triangle distances in `f64` (edge-through-triangle tests, then closest points from Ericson). The contact types, depth and the vehicle frame are 19.10's.
- [x] `geometry/ground_rule.*` (D-222): cast down from `h_up` (2 m) above the point; the first **ground** face hit (drivable or not) answers height, normal, class, material and drivable; nothing within `h_down` (5 m) below → `no_ground`. It runs on the **whole world** through `tile_source`, loading a missing tile for the request (A-88).
  - *As implemented:* `ground_rule::answer(point | points)` returns the protocol's `ground_sample`s. It reads the tiles under the point (`tile_source::tiles_near` within 1 cm, then `read_now`), so it waits for a tile that isn't resident; it's for the request threads, never the parallel workers.
  - *Faces that aren't ground don't stop the ray:* a point between the road and a deck's underside answers the road.
  - *The answer:* the height is interpolated in `f64` on the face. Among tiles, the lowest tile id wins at equal distance.

**Tests** (`test_world_bvh.cpp`, `test_world_ground.cpp`, `[world][unit]`): BVH hits equal a brute-force loop over 10,000 random rays; equal-distance hits follow the tie-break; on the synthetic world, `ground` under the bridge deck answers the road below from below the deck and the deck from above it; a point over the hole is `no_ground`; a kerb top is ground and not drivable; a point outside the active set is answered the same as inside.

*As implemented: 5 test cases in `test_world_bvh.cpp` and 2 in `test_world_ground.cpp`.*
- *Brute force:* 10,000 random rays, a tenth straight down onto a grid's shared edges and vertices, against a mesh BVH (with and without the ground mask) and against a two-level BVH of transformed tiles and entities (with three filters). Hit, triangle and distance are the same bit for bit.
- *The tie-break:* duplicate triangles and a quad's shared diagonal, three identical tiles given out of order, two entities, and a tile against an entity. The filters too.
- *The face flags* of road, kerb top and side, a steep or upside-down road face, a wall, and `unknown`.
- *`overlap`:* a box 1.5 cm from a wall touches it, at 3 cm it doesn't; into the wall is distance 0; the road counts without the obstacle filter; a rotated entity, and excluding it.
- *The ground rule on the synthetic world:*
  - the road from above and from below it within `h_up`, and `no_ground` from further below;
  - under the deck, the road, also from inside the deck;
  - on the deck, the deck;
  - `no_ground` over the hole, outside the world and more than 5 m above the road;
  - the sidewalk at kerb height: ground, not drivable;
  - a batch answers in order.
- *Outside the active set:* eight points answer the same with nothing resident, with one corner tile active, and with the whole world active.
- *A kerb top:* the synthetic world's kerbs are only their vertical sides, so the sidewalk at kerb height stands in for a kerb top, and a kerb class's flat top is checked through `face_flags_of`.

## 19.6 Load, `register_vehicle`, `subscribe`
05 §4, 02 §5.5, §5.7, 02a §3.1, §4.5, 04 §2.3.

- [x] `load` (02 §5.5) on the executor, with `phase = loading` heartbeats: parse and validate the world setup (task 15) and check its pinned `manifest_hash` against the pack on disk (`world_not_found`, `invalid_setup`); check the GPU (`gpu_unsupported` for **every** load without DXR 1.1, A-87); build the **run frame** from the first spawn's anchor cell or `run_anchor` (warn beyond 10 km); load the kept actors and routes and the tiles under the spawns; resolve spawns into initial states (`at:` distances along a route, oriented along it, height and normal from the `ground` rule; zero velocity); assign vehicle entity ids (source 0); compute `step_count` from `duration` or the recorded window (14.1); reply with the effective setup, diagnostics, run frame, step count and per host its vehicle entity and initial state; enter `waiting_for_hosts`.
  - *As implemented:* **`step_executor.*`** now implements `run_executor`; `world_root` creates it on the world store, an asset cache and the sensor-model registry, in place of 19.3's `no_run_executor`. `run_executor::load` takes the bound session's id, for the sensor keys. The load itself is **`run_loader.*`** (`load_run`), on the executor's thread; `world_status` reports `loading` meanwhile.
  - *The world:* `world_catalogue` keeps each usable pack's directory (`world_location`) besides describe's entries. A load opens the pack again and compares the pinned hash with the manifest on disk then: an unknown id or another hash is `world_not_found`. The GPU check comes after the world is found.
  - *The setup's own checks* (the World is the final authority): unique route and spawn names, a spawn's route among the setup's, `at` ≥ 0; unique host ids, host indices equal to their positions; a host's spawn and route among the setup's (`spawn_not_found`, `route_not_found`). A pack route the world doesn't have is `route_not_found`. Every problem is a diagnostic with its path; the first sets the status and the message.
  - *The window:* time windows only, measured from the main drive's start, and within its recorded time. A window in frames is `invalid_setup`: it needs the main drive's reference timeline (`frames.avs` in the sequence pack), which no World component reads yet (19.13 reads sequence packs). `step_count` is `step_count_for(duration or window, Δt)`.
  - *The run frame:* `run_anchor`, or the anchor cell holding the first spawn of the setup. A first spawn given in the run frame (a pose, or on a drawn route) can't place the frame it's in, so the world's first anchor cell stands in; 05 §4 says so now.
  - *Spawns:* only the hosts' spawns are resolved. On a route: the route point, the ground under it from the ground rule, x along the route's tangent projected onto the ground plane, z along the ground normal. A pose with a height: the ground rule there. A pose without a height: the **topmost** ground, a cast from above the world through all of it, so a spawn on a bridge lands on the deck. No ground is `invalid_setup`; beyond 10 km from the run anchor is a warning. Velocities are zero (a setup spawn has no speed).
  - *Routes and actors:* the setup's routes go into the run frame (pack routes carried over, drawn routes on the topmost ground) and the actors file is read when the world has actors; 19.7 uses both. Then the pack goes to the store with `open`, in the run frame.
  - *Entity ids:* a vehicle is the World's entity `1 + host_index` (`vehicle_entity`); the World's other entities start at `first_world_entity_local` (257), past every host index.
  - *The reply* carries the effective setup with the manifest hash and the run anchor it used filled in, and the main drive's epoch as the run frame's.
- [x] `register_vehicle` (only during load, before step 0): check the World–host API major and that the host was listed (`not_expected`); import the contact mesh (glTF through the asset cache, in the vehicle frame), refuse it over `contact_mesh_budget` (2,000 triangles) or not closed (`invalid_mesh`); build its BVH; check the display model's bounds against it and warn beyond 5 cm (05 §7.1); store the privileged switches.
  - *As implemented:* the service declares `register_vehicle` and `subscribe` with the session's other queryables, and passes them to the executor **in `waiting_for_hosts` only**, synchronously on the service thread. In any other state it refuses them itself (`not_expected`, `refused`, "registration is closed" once every host has subscribed), so registration is always closed by step 0. The state changes before the host gets its reply. The executor refuses them too once a step has started.
  - *The meshes* (`vehicle_registration.*`): there's no glTF import from bytes, so the bytes are written once to `<mesh directory>/<xxh3>.glb` and loaded through the asset cache, which deduplicates a vehicle registered again. Every node's triangles are flattened into the vehicle frame. A mesh is **closed** when, after merging vertices at equal positions, every edge belongs to exactly two triangles running along it in opposite directions; the refusal says which edge and why (a hole, inconsistent orientation, more than two triangles, a repeated vertex). The display model's bounds more than 5 cm from the contact mesh's on any side is a warning. The mesh directory is under the system's temporary directory per process, removed at shutdown.
  - *A host may register again* before step 0; it then subscribes again too.
- [x] `subscribe` (only during load): per sensor, look the model up in the registry (19.11), check kind and pose binding, the world content it needs (02a §4.2), validate its parameters with the model's schema (task 15.7); compute the effective parameters, the calibration and the **rate** (captures on the steps nearest to `phase_ns + n / rate_hz`, ties to the earlier step; a rate above the step rate is clamped with a warning, A-91); assign `sensor_id` and the key (13.9); seed with `sensor_seed` (14.7). A refusal fails that host's load.
  - *As implemented:* `sensors/sensor_model_registry.*` exists ahead of 19.11 with what `subscribe` needs: each model's describe entry, its parsed schema, and a `tile_radius` function of its effective parameters (a lidar's range). 19.11 adds creating the models. describe's sensor models come from it (empty until 19.11 registers some).
  - *The checks* (`subscriptions.*`, `subscribe_sensors`): a unique, non-empty name; a known model of the sensor's kind serving its pose binding; the world content it needs (`mesh` always; `textures`, `semantics`, `reflectivity` from the pack's capabilities; `actors` from either actor capability); a finite mount with a unit quaternion; a positive rate (the model's default without one); a positive camera `max_distance`; the parameters against the schema. Any error refuses the whole subscription with every error's diagnostic. Subscribing before `register_vehicle` is refused.
  - *The schedule* (`sensors/capture_schedule.*`): step `k` owns the instants in ((k − ½)Δt, (k + ½)Δt], so a tie goes to the earlier step. The arithmetic is `f64` on integer nanoseconds. A rate above the step rate is clamped to it, with a warning.
  - *`effective_parameters`* reads `rate_hz`, `phase_ns`, then `parameters:` with the model's block and the schema's defaults filled in; 02a §4.5 says so now. A camera's calibration is the requested one until the camera model exists (task 22).
  - *Ids, keys and seeds:* `sensor_id` is the index in the request; the key is `keys::sensor`; the seed is `sensor_seed(host_seed(random_seed, host_id), name)`.
- [x] Once every host has subscribed: fix `R` and `R_far`, enter `run`, and start loading the first active sets; step 0 waits for them (05 §4 step 7).
  - *As implemented:* the last subscription computes `R` with 19.4's `active_radius` from the lidars' tile radii, the cameras' `max_distance` and the setup's `active_radius`, and `R_far` as the largest camera `max_distance` (none without cameras; nothing uses it before task 22). Then `set_active_radius` and `ensure_active` around the spawns and the `world`-bound sensors' positions, in the background. The service enters `ready` when `hosts_ready()` says so. `wait_first_active_set()` is where step 0 (19.9) will wait; a restart and `unload` wait there too, since the store can't be reopened while an `ensure_active` is pending.
- [x] `unload` (02 §5.7): drop the run's state, subscriptions, registrations and GPU resources; keep resident tiles of the same world; stay bound.
  - *As implemented:* `unload` drops the run; the store stays open, so a load of the same world in the same frame finds its tiles resident. There are no GPU resources of a run yet (19.12).
  - *Steps:* until 19.9, `step`, `resume` and `replay` close the registration and end with `world_fault` ("this World can't step yet").
  - *Threads:* `main` now leaves room for 7 application threads: the store's 2 loader threads are long-running too.

**Tests** (`test_world_load.cpp`, `[world]`, synthetic world, fake hosts): a valid load replies with the expected run frame, step count and initial states (a spawn at 20 m along the route lies on the route, on the ground, oriented along it); a wrong manifest hash, an unknown spawn or route, and a World without DXR 1.1 give their statuses; `register_vehicle` refuses an oversized and an open mesh and an unlisted host; `subscribe` clamps a 100 Hz sensor at 50 Hz steps with a warning and refuses an unknown model; registrations after step 0 are refused; `unload` then `load` of the same world reuses resident tiles.

*As implemented: 8 test cases in `test_world_load.cpp` and 1 in `test_world_service.cpp`. The hosts are their requests to the executor; the service's routing is tested over loopback with the scripted executor.*
- *Capture schedules* (`[world][unit]`): 10 Hz at 20 ms steps captures on every fifth step; 100 Hz is clamped to every step; 50 Hz isn't clamped; instants halfway between steps go to the earlier one; phases, negative ones too; 7 Hz over 7 s gives 50 captures, none doubled.
- *Closed meshes* (`[world][unit]`): a tetrahedron, two of them, split vertices; a hole, a flipped face, a repeated vertex, a doubled surface.
- *Subscriptions* (`[world][unit]`): the effective parameters, schedule, radius, id, key and seed of each sensor; 100 Hz at 50 Hz steps clamped with its warning; seeds independent of the order; every refusal with its path (unknown model, wrong kind, unserved binding, a parameter out of range, a duplicate name, no rate, a camera needing textures the world doesn't have); an empty subscription.
- *A valid load:* the run frame (the synthetic world's anchor, its origin, the main drive's epoch), 301 steps for 6 s at 20 ms and 101 for a 2 s duration, the effective setup, the vehicle entities. The spawn at 20 m along the recorded drive is on the route, at the ground rule's height, along it. A pose without a height lands on the bridge deck, one with a height on the road under it, with their yaws; a drawn route's spawn is on the road. A run without hosts is ready at once.
- *Failures:* a wrong manifest hash and an unknown world (`world_not_found`); an unknown spawn (`spawn_not_found`); an unknown host route, setup route and pack route (`route_not_found`); a window in frames, a window outside the recorded time, a spawn past its route's end, a spawn with no ground, a setup that doesn't parse, a duplicate host id, a zero timestep (`invalid_setup`). A World without DXR 1.1 refuses every load, one without hosts too (`gpu_unsupported`).
- *Registration:* an unlisted host, another API major, an oversized mesh (2,004 triangles), an open one and bytes that aren't glTF are refused; Khronos's Box registers; a display model 20 cm larger warns and one 4 cm larger doesn't; a refused subscription fails the host; the last subscription fixes `R` = 150 m + 25 m and loads the first active set; after a step, registering and subscribing are refused.
- *Restart:* unload, then load of the same world, registration and subscription: no tile loaded again.
- *The service:* registrations are refused without a run, go to the executor in `waiting_for_hosts` (the last subscription makes the run ready), and are refused once the run is ready and after step 0 without asking the executor.

*The `world_root` tests now run with room for 5 application threads (`root_fixture`); `runtime_fixture` and `network_fixture` take a runtime configuration. The `[world]` tests passed twice in a row. A manual run of `avis_world.exe` started with the store and the executor and stopped cleanly.*

## 19.7 Actors, routes, spawns, run length
05 §6, 04a §7.

- [x] `actors.*` (`actor_track_player`): recorded actors at `t_k` with `pose_at` (task 16.7: position `lerp`, orientation `slerp`), existing from their first to their last sample and absent after; never snapped to the mesh (D-225). Stationary actors kept, removed or replaced per the setup; the setup's `added` actors. Times are measured from the window's start (04 §2.3). Each actor gets an entity id under the World's `actors` group, a box display, its class and `actor.height_offset`.
  - *As implemented:* `actor_track_player` is built by the load and kept in `loaded_run::actors`. Each actor's track is carried into the run frame once and its times shifted by the window's start, so `at(t)` is `pose_at` on the run's clock; a track that began before the window is already under way at `t = 0`. `at(t)` gives the present actors in entity order; `present(i, t)` and `recorded_span()` answer the rest. `actors_group_operation` and `actor_operation` are the scene-tree entries for 19.15 (a pickable box, coloured by origin).
  - *The setup:* `recorded: false` leaves the recorded actors out; `stationary: remove` the stationary ones; "replaced" is `remove` plus `added`. An **added actor** stands upright at its yaw; its pose is the box's bottom centre (like a spawn), so the box's centre is half its height above it. Without a height it's on the topmost ground (no ground is `invalid_setup`); with one it's there, and the ground rule under it gives its height offset. A class the class table doesn't have, or an extent that isn't positive, is `invalid_setup`.
  - *Entity ids and names:* after the routes, the `actors` group, then the recorded actors by track id, the stationary ones by (track id, drive), the added ones in the setup's order. Names are "car 17", "car 17 (drive 1)" for a stationary actor of another drive, "car (added 0)".
- [x] `routes.*`: pack and drawn routes in the run frame (drawn points get heights from the `ground` rule), with length and speed hints; `recorded_drive`'s timed poses for the timed `route` reply.
  - *As implemented:* `run_route` is a route in the run frame with its entity id, length and whether it's drawn; 19.6's loader makes them with `make_run_route`. The routes are the World's first entities (`first_world_entity_local` onwards, in the setup's order). `answer_route` is the `route` service's answer for 19.14: the named route, or the one the scenario assigned (`loaded_run::assigned_route`); with `timed`, **every** recorded pose with `t = 0` at the window's start, so the poses before the window have negative times; `timed` on a route without timing gives no poses; an unknown route, or no name and none assigned, is `not_found` with a diagnostic at `name`. `route_operation` is its scene-tree entry.
- [x] Visibility groups (05 §6.3): each host's group from the `load` request; a helper `sees(group_a, group_b)` used by sensors, contacts and `ideal_objects`.
  - *As implemented:* `visibility.h`: a `visibility_group` is a group's index in the run (in the order the hosts first name them; an empty name is `shared`), or `every()` for the actors and the static world. `sees(a, b)` is true for the same group or when either is `every()`. Each `run_host` has its group.
- [x] Run length (05 §6.4): the last step returns `end_of_data`.
  - *As implemented:* `completed_step_status(k, step_count)`: `end_of_data` for `k = step_count − 1`, `ok` before; 19.9's step completes with it. The service already answers every `k ≥ step_count` with `end_of_data` (19.3). `duration: recorded` is the world setup's window, which a setup always gives (04 §2.3): the first-to-last-actor-sample default of 05 §6.4 would apply only to a setup without a window, which the format doesn't allow.

**Tests** (`test_world_actors.cpp`, `[world][unit]`): an actor at a sample time is exactly at the sample, halfway interpolated, absent after its last sample; `stationary: remove` removes them; the window shifts tracks so `t = 0` is the window's start; `step_count` for `duration: recorded` matches the window.

*As implemented: 8 test cases. On hand-made actors: a car at each of its samples exactly, halfway between two (position and slerp), absent before its first sample and after its last, a one-sample person present at that instant only, the entity order, the scene-tree entries; `stationary: remove`, `recorded: false`, added actors after the world's, a world without actors. On the synthetic world through `load_run`: with the window at 1 s the westbound car is under way at `t = 0` at the recording's pose for 1 s, the crossing person at its first sample, both at their track's height; the car leaves 4.3 s into the run and the parked car stays; with the window at 0 s the car appears at 0.5 s; `stationary: remove`; added actors on the road and at a given height with its offset; an unknown class and an actor with no ground (`invalid_setup`). `step_count` is 251 for a 5 s window, 301 for 6 s, 52 for 1.01 s, 101 for a 2 s duration; the last step is `end_of_data`. Visibility groups by hand and from the load's hosts. The route service: the assigned route, timed poses from the window's start (the first at −1 s), a drawn route on the ground with its speed hints, unknown and unassigned routes.*

## 19.8 Host coordinator
02a §3, §3.5, 02 §7.2 rule 5, §8, §8.1.

- [x] `host_channel.h`: `advance(k, t_k, Δt) → sender of advance_reply`, `observe(k, ranges, contacts, on_drivable) → sender of observe_reply`, `status()` (last heartbeat age, phase, debug mode), `retry_pending()`; retries and timeouts live behind it (05 §2.2).
  - *As implemented:* the phases complete through a `phase_completion` callback, not a sender: a virtual function can't return a pipeline's unnamed sender, and D-66 keeps type erasure out, so the polymorphism sits above the sender (07 §4.1); 05 §2.2 says so now. A `phase_outcome` is `replied` (the reply, whatever its status), `unresponsive`, `lost` or `failed` (a reply that doesn't decode, a query error). `retry_pending()` takes a completion too: after `unresponsive` it re-sends the pending phase, or gives its late reply if one came meanwhile. `status()` gives the silence since the last sign of life, the last `host_status`, debug mode, and *suspended?* or lost.
  - *The rule itself* is `host_activity`, on a clock the caller passes: every sign of life restarts the timer, a phase times out after the timeout's silence since the later of its start and the last sign, and debug mode never times out.
- [x] `zenoh_host_channel.*`: the `advance` and `observe` queries to `avis/{session}/host/{host_id}/rpc/*`, a `host_status` subscriber and the host's session liveliness token (`host_lost`). **Inactivity, not a step timeout**: the timer restarts on every `host_status`, phase reply or stream message from that host; silence for `host_communication_timeout` (5 s) is `host_unresponsive`; a host in debug mode never times out and a lost token reads *suspended?* while waiting (02 §8.1). The Zenoh query timeout (60 s) is only a backstop.
  - *As implemented:* `zenoh_host_channel::create(session, timers, options)` subscribes to the host's `host_status` and to its scene stream (`…/host/{host_id}/scene/*`, so stream messages count as activity) and watches its session token. Each phase's inactivity check is timed work on a `work_queue` the owner passes (19.9's executor); the check moves its own deadline when something has arrived. A reply after `unresponsive` is kept for `retry_pending`. A query that hits the 60 s backstop while the host is still active, or in debug mode, is sent again (the host answers a repeat of the phase in progress with the same result, 02a §3.5); in debug mode a query that finds no queryable is retried every second, so a suspended host completes its phase when it continues. Outside debug mode a lost token completes the phase with `lost`, and every later phase too. Queries run in the channel's `async_scope`; destruction cancels and waits for them, and no completion runs under the channel's lock.
- [x] `host_coordinator.*`: runs a phase for every host **concurrently** and processes the replies in **host-index order** (never arrival order); keeps each host's last phase result, so a retry after `host_unresponsive` re-sends the pending phase to the silent host only (02a §3.5); feeds `world_status.waiting_for`.
  - *As implemented:* `advance(request)` and `observe(requests[i] per host)` start every host's phase, then combine the outcomes in host-index order once the last is in (`judge`): `ok` when every host replied ok for the step; else the first host in index order that didn't sets the status: its `host_fault` (and `out_of_order`, a wrong step echo, or a failed phase, all `host_fault` with what happened), `host_unresponsive` or `host_lost`. `resume()` re-sends the pending phase to the unresponsive hosts only, the others keep their outcomes; a host still silent is unresponsive again. `pending()` says whether a phase may be resumed; `waiting_for()` lists the hosts in flight or silent with their phase, heartbeat age and debug mode.
  - *Fixed on the way:* `work_queue` (19.1) didn't wake for `post_after` while idle, nor for an earlier deadline while waiting for a later one; the service never noticed because it always had a heartbeat timed. It now counts timed posts in its wait.
- [x] `fake_host_channel` (tests): scripted replies, delays, silence and faults, with no network.
  - *As implemented:* `tests/world/fake_host_channel.*`: per phase and step a script (a delay, an outcome, what a retry gives); by default advance replies with the vehicle at `t_k` (its x the host's index) and observe with the stream range `[10·index, 10·index + 1)`. Each phase completes on a thread of its own, so phases overlap; every call is recorded with when it completed.

**Tests** (`test_host_coordinator.cpp`): with two fake hosts replying in reverse order, results are combined in host-index order; a host silent for 5 s gives `host_unresponsive` and a retry re-sends only its phase; heartbeats keep a 20 s phase alive; debug mode never times out; `[world]` with task 13.13's fake host over loopback: the same three cases.

*As implemented: 10 test cases. `[world][unit]` on fake channels: replies in reverse arrival order combined by host index, for advance and observe; a silent host among three, `waiting_for` and `pending`, a resume re-sending to it only; a fault before a silence, `out_of_order`, a reply for another step, a lost host, a failed query; no hosts; the inactivity rule on a set clock (5 s of silence times out, heartbeats every 500 ms keep 20 s alive, a touch before the phase doesn't count, debug mode never times out); a work queue's timed work on an idle queue, an earlier one first. `[world]` over loopback with 13.13's fake host and a 400 ms timeout (the test answers the hosts' register_vehicle, subscribe and world_info): reverse order; a host silent for 1.5 s unresponsive at once, unresponsive again on a resume while still silent, then complete from its late reply, each model run once; a 2 s phase with heartbeats every 100 ms; a host in debug mode silent for 1.5 s. The `[world]` tests passed three times in a row, and the `[network]` tests too.*

## 19.9 Step executor
05 §3, §3.1, 02a §3.2, 02 §7.2.

- [ ] `step_executor.*` on its long-running thread runs exactly one step at a time, in 05 §3's order, calling components and nothing else: (0) `ensure_active` for each vehicle's current pose (`phase = loading` while waiting), (1) actors to `t_k`, (2) `advance k` to every host, (3) **validate** each report (02a §3.2: finite numbers, unit quaternion within 1e-6, `time == t_k`, a jump only with `discontinuity`; a violation is `host_fault` with the violation, never a correction; step 0 returns the initial state), place the vehicles, run contacts (19.10), compose **state `k`**, (4) sensors (19.11–19.13), (5) `observe k`, (6) scene publishing (19.15), (7) `step_result` with `sources[]` (the World, then each host's range from its `observe` reply, in host-index order), `sensor_ranges[]` and `timings[]` per process and phase.
- [ ] **Composed states** (05 §3.1): immutable `composed_state` snapshots `k−1` and `k` (actors, vehicles' poses and shapes, the active tile set, contacts), swapped after step 3, read by the request threads without locks.
- [ ] **Retry cache**: the last step's `step_result`, its stream messages and lockstep samples, re-published with their original sequences on a retry of `next_step − 1` (02 §7.2 rule 2).
- [ ] Phases report to the service for `world_status` (`actors`, `advance`, `compose`, `contacts`, `sensors`, `observe`, `publishing`).

**Tests** (`test_step_executor.cpp`, `[world][unit]`, synthetic world, `fake_host_channel`, `recording_scene_sink`):
- [ ] 100 steps with one fake host driving along the route: the recorded scene stream and step results are identical over two runs.
- [ ] A NaN pose, a non-unit quaternion, a wrong time and an undeclared jump each give `host_fault` with the violation.
- [ ] Requests during `advance k` see state `k−1`, during `observe k` state `k`.
- [ ] A retry of the previous step re-publishes identical messages with the same sequences and doesn't call any component again.

## 19.10 Contacts and the drivable area
05 §7, D-223, D-258.

- [ ] `contacts.*` (`contact_checker`): each vehicle's contact mesh against the active **obstacle** faces, the actor boxes and other vehicles' contact meshes in its visibility group, within a 2 cm tolerance; obstacle faces of class kerb give type `kerb`, so climbing a kerb isn't a crash; contacts per pair with type, depth and point.
- [ ] **Drivable area**: the `ground` rule at the four corners of the contact mesh's footprint; any corner not drivable or `no_ground` → off the drivable area.
- [ ] **Events**: `contact_start` / `contact_end` per pair, `left_drivable` / `entered_drivable`, `no_ground`, as timeline events; `collision.state`, `collision.other`, `collision.type` properties on the vehicle; the current contacts and `on_drivable` for the host's `observe`. Contacts are reported, never resolved.

**Tests** (`test_world_contacts.cpp`, `[world][unit]`, synthetic world): a vehicle 1 cm from the wall is in contact, 3 cm isn't; a vehicle climbing the kerb gets `kerb`, not `obstacle`; a two-second scrape is one start and one end; driving onto the sidewalk gives `left_drivable` and back `entered_drivable`; a vehicle over the hole gives `no_ground`; a vehicle touching an actor box gives `actor`; a ghost host's vehicle in another group gives no contact.

## 19.11 Sensor-model interface, registry, `ideal_gnss_imu`
05 §8, §8.2, 02a §4, §5.

- [ ] `sensors/sensor_model.h`: created from a subscription and its validated parameters; declares its world-content needs (`mesh`, `textures`, `semantics`, `reflectivity`, `actors`) and its tile radius; `produce(pose, composed_state, step) → sample` on the CPU, or `record_gpu_work(…)` to join the step's one submission and `finish(…)` after it completes; reports effective parameters and calibration.
- [ ] `sensor_model_registry.*`: built-in models registered by name with their `sensor_model_info` (02a §4.2: kind, pose bindings, world content, schema text, privileged flag, default rate) for `describe`. A new model is a registration, never a change to the executor (open/closed).
- [ ] `ideal_gnss_imu.*` (D-224): from the reported vehicle state: pose to WGS84 with `avis::geo` (ellipsoidal heights), velocity, angular rates and acceleration as reported, checked against the pose sequence (a disagreement beyond a threshold raises a `warning` marker); the IMU part as a real IMU measures it (specific force: acceleration minus gravity, +9.81 m/s² up at rest; rates in the body frame); compass heading as a separate field; optional seeded noise and a fix type.
- [ ] **Conformance suite** (`test_sensor_conformance.cpp`): every registered model, on the synthetic world: the same inputs give the same bytes twice; effective parameters are reported for a request it can't honour, with a warning; `no_data` is still published when a capture was due; the schema parses.

**Tests** (`test_ideal_gnss_imu.cpp`, `[world][unit]`): at rest the specific force is +9.81 up; a constant-yaw-rate turn gives the right body rates; a reported velocity that contradicts the poses raises the warning; seeded noise is identical for the same seed and differs for another sensor name.

## 19.12 Acceleration scene and `raycast_mesh` lidar
05 §5.4, §8.1, 19 §4–§6, D-262, A-92, A-93.

- [ ] `sensors/acceleration_scene.*` (takes `resources`, `command_lists`, `queue<compute>` and `ray_tracing` only): a BLAS per resident active tile (built once at load, compacted), per actor box shape and per contact mesh; a TLAS **rebuilt each step** from the active tiles, the actors at `t_k` and the placed vehicles, in id order, with **instance masks**: bit 0 for tiles and actors, bits 1–7 one per hosted vehicle by host index; beyond seven hosts, shared bits and non-opaque vehicles rejected by instance id in the shader. Per-face attributes (class, reflectivity) of every active tile in one bindless buffer, indexed by instance id and primitive index.
- [ ] `sensors/raycast_mesh.*` and `data/shaders/world/lidar/raycast_mesh.cs.hlsl`: one thread per beam, `RayQuery` against the step's TLAS with the sensor's mask (bit 0, the vehicles in its visibility group, minus its own vehicle unless `see_own_vehicle`); parameters by schema: a beam table or a preset (`hdl64e`, `vlp16`, `os1_64`, `generic`), `min_range`, `max_range`, `rate_hz`, range noise σ, dropout probability (seeded per sensor, step and beam), the intensity model `gain(ring) × ρ × cos θ / r^p` quantised to `u8`; channels intensity, ring, label, `time_offset` (0 for now); output in the sensor frame, `quantized16` (5 mm) by default.
- [ ] All lidars of every host in **one submission per step**, waited on before `observe`; readback through the transfer queues.

**Tests** (`test_raycast_mesh.cpp`, `[world][gpu]`, synthetic world): hit positions within 1 mm of the CPU BVH's for the same rays, and the same face where no tie exists (19 §6); the own vehicle is masked out unless `see_own_vehicle`; a ghost's vehicle is invisible to another group; intensity follows the model on a face of known reflectivity; two runs give identical samples (A-93); a 64-beam sweep at 10 Hz fits the step budget on the development GPU (log the time).

## 19.13 Sample publishing and `recorded_frames`
02a §5, §5.4, 05 §3, §8.4.

- [ ] `sensors/sample_publisher.*`: one publisher per sensor key (reliable, blocking, `shared_memory` per `zenoh.shared_memory.enabled`), its **sample sequence** from 0 after each load, a range `[first, end)` per step (equal values for no sample), samples published **before** `observe k` is sent, `no_data` when a capture was due and nothing came, the last step's samples cached for the retry. Encoding per host (`raw` locally, `qoi` across a LAN for `rgb8`/`rgba8`) is in place for task 22's cameras; lidar is always its own encoding.
- [ ] `sensors/recorded_frames.*`: serves recorded lidar sweeps (and, from task 22, images) of the main drive's sequence pack (found by recording id under `datasets.roots`, task 16.8) at the recorded poses, for the `recorded_trajectory` model only (05a §7); a vehicle more than 5 cm from the recorded pose gets `degraded`.

**Tests** (`[world]`, loopback): a subscribed lidar at 10 Hz with 20 ms steps publishes on every fifth step and its ranges match the samples received; a retry re-publishes the same samples with the same sequences; `recorded_frames` on the fixture sequence returns the recorded sweep for the matching frame and `degraded` 10 cm off.

## 19.14 World services, privileged requests, `capture`, `asset`
02a §6, §7, §9, 02 §5.10, 05 §2.2, §3.1, §8.5.

- [ ] `requests/request_dispatcher.*` on the two request threads: one `request_handler` per request kind; static requests in parallel; `ideal_objects` serialised per host in request-index order; an exception in a handler is answered with `internal_error` and logged, and the run continues (05 §11).
- [ ] World services: `world_info` (02a §6.2: run frame, datum, quadtree levels, extent, class table, `h_up`, `h_down`, material table, per-tile accuracy), `ground` (points; corridor → ground-only tile handles), `route` (polyline, speed hints, length; `timed` in the bulk class). Logged at debug level, not marked.
- [ ] `privilege_gate`: a decorator around `world_geometry`, `tile` key hand-out and `ideal_objects` that refuses switched-off requests with a diagnostic and emits one `privileged_use` timeline event per host and step (D-236).
- [ ] `world_geometry` (tile handles not already held, `anchor_to_run` per anchor) and the session-independent `tile` queryable (payloads from task 16.6, bulk reply, shared memory when enabled).
- [ ] `ideal_objects` (D-229): from the composed state (`k−1` in phase 1, `k` in phase 2): actors and other hosts' vehicles in the visibility group, filtered by range and class; `occlusion: mesh` casts rays from the origin to sample points on each box on the CPU BVH (`min_visible`, default 0.1), with the effective range at most `R` and a diagnostic when more was asked (D-245); `frame` vehicle or run; seeded noise (`ideal_objects_seed`, 14.7); every request and answer published on `objects/{host_id}` with the World's stream sequence, inside the step's range.
- [ ] `capture` (02a §9; refused for hosts): a one-shot lidar sample at a `world` pose against the **committed** state, with `recorded_frame` returning the recorded sweep of that sensor at that time; payloads on `…/capture/{capture_id}/{sample,recorded}` until the next `capture` or `unload`. Logs simple numbers (missing-return rate, point-to-mesh distance) to point at bad tiles (05 §8.5).
- [ ] `asset` (02 §5.10): the stored tile glTF or a texture by hash, exactly as in the pack.

**Tests** (`test_world_requests.cpp`, `test_ideal_objects.cpp`): `ground` points match 19.5; a corridor returns only ground tiles; a timed route returns the recorded poses; a switched-off `ideal_objects` is refused with a diagnostic; using it gives one `privileged_use` per step; `ideal_objects` with occlusion hides an actor behind the wall, limits the range to `R` with a diagnostic, and gives identical noise for the same step and request index; requests in phase 1 don't see vehicles at `t_k`; a `capture` with `recorded_frame` returns both payloads; an exception in a handler gives `internal_error` and the next step runs.

## 19.15 World state and scene publisher
05 §9, 02 §6, 03 §6.

- [ ] `world_state.*`: the published entities per step: hosted vehicles with one `sensor` entity per subscription (mount as local pose, a frustum for cameras, axes otherwise; effective calibration as `sensor.*` properties), `world`-bound sensors as roots, actors under `actors`, routes as `route` geometry entities, world bounds, the tile list.
- [ ] `scene_publisher.*` behind `scene_sink` (`zenoh_scene_sink`; `recording_scene_sink` for tests): diffs the world state against the previous step and publishes in 02 §6's fixed order (`entity_update`, `world_tiles`, `transform_update`, `vehicle_state`, `entity_properties`, `geometry_update`, `timeline_event`), entities sorted by id, numbered with the World's stream sequence, followed by the step's `objects/{host_id}` records. Step 0 publishes `world_tiles` (anchors, tiles with LOD hashes, the run's sun), the world bounds, the vehicles with their sensors, the actors present at `t = 0` and the routes. `vehicle_state` every step for every hosted vehicle; discontinuities for jumps and appearing actors. The step's messages go into the retry cache. Large geometry is chunked under the stream limit.

**Tests** (`test_scene_publisher.cpp`, `[world][unit]`): step 0's messages create the expected entities; a step with no change publishes only `vehicle_state`; an actor appearing is created with a discontinuity, and its deletion after its track ends; the message order and id order hold; identical runs give identical bytes.

## 19.16 Faults, `--record-hashes`, logs and telemetry, docs
05 §11, §13, 02 §5.12, 03 §6.

- [ ] Faults (05 §11): invalid vehicle report → `host_fault`; corrupt tile or oversized message → `data_error`; device removed or out of GPU memory → `world_fault` with the RHI's error (the run pauses and needs a reload); an exception in the step executor → `world_fault`.
- [ ] `record_hashes.*`: with `--record-hashes <file>`, per step an xxh3 of every reply (without `timings`), stream message and sensor sample (decoded pixels for images), one line per item, for task 21's `avis-hashdiff`.
- [ ] `log_record`s of `info` and above on `…/log`, tagged with the step (13 §7), and `telemetry` (tile residency, prefetch, GPU memory, cumulative timings) on `…/telemetry`, best effort.
- [ ] Update [05](../design/05-world.md) wherever the implementation differs (the composed-state type, the acceleration scene's compaction, the stationary/recorded rule taken from the pack), add rows to the [README](README.md), and an **As implemented** section here.

**Tests:** a scripted executor exception gives `world_fault`; `--record-hashes` on two identical in-process runs gives identical files; `timings` are excluded.

## Acceptance criteria
- The World starts headless, reports its GPU and catalogue in `describe`, binds to one session, and follows 02 §7.1's state machine and rules exactly.
- It loads a world setup on the synthetic world and the first KITTI-360 world, registers and subscribes a host, and steps it in two phases with host replies in host-index order.
- The active-set rule, the CPU BVH with its tie-break, the `ground` rule (bridges, `no_ground`), contacts (tolerance, kerb, start and end, drivable area) and actor interpolation behave as 05 specifies.
- `raycast_mesh` matches the CPU BVH within 1 mm on the synthetic world, honours masks and visibility groups, and repeats bit for bit on the same GPU and driver; `ideal_gnss_imu` passes its checks; every model passes the conformance suite.
- World services, privileged requests (with the gate and its markers), `ideal_objects` with occlusion and published answers, the lidar `capture` and `asset` work.
- The scene stream follows the fixed order with per-source sequences, and retries re-publish identical messages.
- All tests pass in Debug, Release and ASan; `[gpu]` tests on the development machine.

## Open points
- **Composed-state snapshot cost.** Two immutable composed states per step (05 §3.1) can be shared-structure snapshots (actor and vehicle arrays copied, tiles by reference). Recommended: copy the small dynamic parts and reference the static tiles; measure with 37 actors and one host.
- **Contact-mesh "closed" check.** 05 §7.1 asks for a closed mesh; a strict manifold check may refuse slightly broken artist meshes. Recommended: refuse open boundaries larger than a few edges and warn on small ones.
- **`no_ground` as an event.** 05 §7.3 lists `no_ground` among the events and 02 §6.8 has a marker kind for it; whether it's per step or start/end is open. Recommended: start/end, like `left_drivable`.
- **Lidar `time_offset`.** Sweep duration and rolling shutter are ignored at first (05 §8.1); the channel is written as 0 so the payload shape is final.
