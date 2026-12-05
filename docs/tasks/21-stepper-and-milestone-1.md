# Task 21 — Headless stepper, determinism, and the milestone-1 run

| | |
|---|---|
| Milestone | **1** (the first end-to-end run). This task closes the milestone: it checks determinism and faults across processes, and runs the lane follower through the first KITTI-360 world in the Workbench. |
| Design | [13 §6, §10](../design/13-build-and-quality.md#6-testing-strategy) (protocol, determinism and fault tests, the stepper, CI), [03 §6](../design/03-simulation-core.md#6-determinism-rules) (determinism, `--record-hashes`), [00 §3](../design/00-overview.md#3-scope-of-iteration-2) (milestone 1), [04b §12](../design/04b-world-conversion.md#12-stages-of-work) (R1–R3), [05 §8.5](../design/05-world.md#85-sensor-checks) (sensor checks). Decisions D-215, D-228, D-235, D-261, D-262, D-301, D-303, A-93, A-94 ([99](../design/99-decisions-and-open-questions.md)). |
| Namespace | `avis::stepper` |
| Targets | `AVIS_STEPPER` (executable `avis_stepper.exe`, 00 §4.3); `apps/CMakeLists.txt` adds `stepper` |
| New sources | `apps/stepper/main.cpp`, `stepper_session.*`; `tools/data-trace/src/data_trace/hashdiff/` (`avis-hashdiff` entry point); `tests/system/` (CTest scripts); `tests/driver_host/test_models/` (the fault test models, built only with `AVIS_BUILD_TEST_MODELS`) |
| Tests | CTest: `system_determinism_synthetic`, `system_determinism_kitti360` (local only), `system_model_faults`, `system_debug_mode`, `system_world_lost`, `system_host_lost` |
| Prerequisites | [Task 12 Part B](12-workbench.md) (the coordinator, scene stream and run history, in `AVIS_WORKBENCH_SIMULATION`), [Task 15](15-scenario.md), [Task 18](18-world-builder.md) (the synthetic and the first KITTI-360 world), [Task 19](19-world.md), [Task 20](20-driver-host.md) |

The stepper is the Workbench's side of the protocol without UI or rendering (13 §6): it binds a World and hosts, loads run files and steps them as fast as they go, for determinism tests and CI. With it, the cross-process tests of 13 §6 become CTest scripts: the same run twice, compared per process with `avis-hashdiff`; model faults; debug mode; lost processes. The task ends with the milestone-1 run in the Workbench, recorded as a checklist.

**Not in this task.**
- Anything from milestone 2 onwards (cameras, textures). The stepper gains camera samples with task 22 without changes: it hashes what the processes record.

```mermaid
flowchart LR
    s1[21.1 Stepper] --> s3[21.3 Determinism tests]
    s2[21.2 avis-hashdiff] --> s3
    s1 --> s4[21.4 Fault, debug-mode,<br/>lost-process tests]
    s3 --> s5[21.5 Shared memory,<br/>performance]
    s4 --> s6[21.6 Milestone-1 run<br/>in the Workbench]
    s5 --> s6
    s6 --> s7[21.7 Docs, milestone review]
```

## Conventions for this task
- **The stepper reuses the Workbench's coordinator and scene stream** (`AVIS_WORKBENCH_SIMULATION`, Qt-free), so what it tests is what the Workbench runs; it adds no protocol logic of its own (see Open points).
- **System tests start real processes** (World, Driver Host, stepper) on loopback with explicit endpoints and per-test ports, and fail with the processes' logs attached.
- **GPU-dependent tests** (`[gpu]`) need DXR 1.1 and run on the developer's machine (D-303); hosted CI runs the CPU-only parts and the stepper against a World on WARP refusing loads with `gpu_unsupported`. *From task 17:* a WARP with tier 1.1 (Windows 11 build 26300) doesn't refuse; on such a runner the World's GPU tests could run in CI instead.

## 21.1 Headless stepper
13 §6, 02 §7.

- [x] `apps/stepper/main.cpp`: `avis_stepper --scenario <file> [--world <id>] [--host <scenario id>=<process id>]… [--steps N | --until-marker <kinds>] [--configuration stepper.yaml] [--record-hashes <file>] [--log-level …]`. Scouts (or connects to explicit endpoints), binds the World and the hosts by id, loads the run (task 15's `load_run` and protocol mapping), steps at `max` speed (task 14.5's tick controller with `time_scale: max`, or a simple loop), and stops at the end of data, after `N` steps, or at the first matching marker (task 14.5's `pause_set`).
  *As implemented:* `avis_stepper.exe` in `<bin>/stepper/`, from the OBJECT library `AVIS_STEPPER_COMPONENTS` (`command_line`, `stepper_configuration`, `stepper_session`, `record_hashes`, `stepper_run`), which the tests link. `--connect <endpoint>` (repeatable) adds Zenoh endpoints to the configuration's, besides scouting; `--host` defaults each scenario host to the process of the same id, and `--world` to the only World found. `stepper.yaml` (optional; `--configuration` or next to the executable, defaults otherwise) holds `zenoh`, `runtime`, `logging` and `lockstep: { communication_timeout: 5s, bind_timeout: 30s, unload_timeout: 5s }`, strict like `world.yaml`. The run files must be free of local errors (`load_run` + `validate_local`, as *Start* requires), and the protocol mapping is `open_run_provider::make_settings`, so the stepper loads exactly what the Workbench would. It steps with the tick controller at `time_scale::max()` over `network_run` (coordinator, scene stream, sensor observer, watches) and applies each commit to a scene of its own with the scene applier. Only `--until-marker` stops it at a marker: the scenario's `pause_on` is ignored, since a headless run has no one to resume it. `--steps` and `--until-marker` together are a command-line error.
- [x] It records, per step, the committed `step_result` (without timings), the applied stream messages and the observed sensor samples into its own `--record-hashes` file, so the Workbench's view of a run can be compared too.
  *As implemented:* `record_hashes.h`, in the format of `application/hash_file.h` (`run step kind name sequence hash`, process `stepper`). A step's lines: `stream` lines in the order they're applied, named `{source}/{channel}` (`world/transform`, `host-a/event`; the World's `ideal_objects` records `world/objects/{host}`), with the stream sequence and the xxh3 of the whole frame as it arrived; `sample` lines `{host}/{sensor}` with the sample sequence; then `reply step_result` with the hash of the result without its timings, after which the step is flushed. Only committed steps are written. Every lidar the hosts load is observed (shown from step 0), so its samples hold each commit and are hashed; cameras come with milestone 2. For this the simulation library gained `stream_message::frame_hash` (computed in `scene_stream::drain`), and the sensor observer's `committed` callback (`committed_sample`, `network_run_settings::sample_committed`) reports each sample it applies.
- [x] Exit codes: 0 on end of data or the requested stop, distinct non-zero codes for load failures, faults (with the fault text printed) and lockstep failures.
  *As implemented:* `stepper_run.h`'s `exit_code`: 0 the end of data or the requested stop, 2 a command-line error (with the usage), 3 a configuration, run-file, hash-file or runtime error, 4 the World or a host not found or not bound, 5 a refused load (with each process's error diagnostics), 6 a fault (`kind_of(lockstep_failure)` is `fault`: host fault, lost process, data error), 7 a lockstep failure (silence, an incomplete stream, an unreadable reply). The text ("step k: process: failure: message") is logged, and also printed when the log has no console sink. The run is unloaded before the exit, within `unload_timeout`.
- [x] `stepper_session.*` is a thin wrapper over the coordinator's `world_endpoint` / `host_endpoint` interfaces (12 §6.2) with the Zenoh implementations.
  *As implemented:* over the Workbench's `connection_thread` (discovery, `describe`, `connect` and the bound endpoints, without binding at start): `bind()` sets the scenario's hosts, refreshes until the World and every host's process are found (every 500 ms, up to `bind_timeout`), connects them, and checks that the World and each slot are bound.

*As implemented — tests:* `tests/stepper/test_stepper.cpp` (`[stepper]`): the command line and `stepper.yaml`; `run_steps` against the fake World and a fake host over loopback sessions: 100 steps to the end of data with five hash lines per step, and a second run hashing the same; `--until-marker contact_start` stopping at the scripted contact's step with that marker; a host fault ending with exit code 6 after the steps before it.

**Tests:** `[stepper]` against task 13.13's fake World and fake host in-process: a 100-step run ends with exit code 0 and the expected hash lines; `--until-marker contact_start` stops at the scripted marker's step.

## 21.2 `avis-hashdiff`
03 §6, 13 §6.

- [x] `avis-hashdiff <run-a> <run-b>` (a data-trace entry point): compares two runs' hash files **per process** (World, each host, the stepper), and reports the first step and item where they differ, with both hashes and the item's kind (reply, stream message, sample). Timings are never in the files (A-94).
  *As implemented:* `tools/data-trace/src/data_trace/hashdiff/` (`hash_file.py` reads a file, `compare.py` compares, `main.py` is the entry point), as `[project.scripts] avis-hashdiff` (`uv run avis-hashdiff …` in `tools/data-trace`). A run is a hash file or a directory of them: two directories are paired by file name (a file whose first line isn't `# avis <process> record-hashes 1` is skipped, so logs can sit next to them), and a file in one run only is reported as such. The process is the header's (`world`, `driver host`, `stepper`), and two paired files naming different processes are an error. Files are compared line by line, since each process writes its lines in a fixed order: the first line where the item (run, step, kind, name, sequence) or the hash differs is reported with both lines, their hashes and line numbers, and the item's kind (reply, stream message, sample, request); a run that ends early is reported with the other run's next line. Every process gets a line (`identical (N lines over M steps)` or `differs at run r, step k`). Exit codes: 0 every process identical, 1 a difference or a file in one run only, 2 an error (a missing run, a file that isn't a hash file or format 1, a line that can't be read, with its file and line number). `HashFileError` joins `data_trace.exceptions`.
- [x] A `--camera-and-lidar` switch includes sample hashes, which are comparable only on the same GPU and driver (D-261, D-262); by default they're compared and a mismatch says so explicitly.
  *As implemented:* `--camera-and-lidar compare|ignore`, `compare` by default: a differing `sample` line adds the note that camera and lidar samples are comparable only on the same GPU and driver. `ignore` leaves every `sample` line out of both files before comparing, and the report says so; a line's name doesn't say its sensor's type, so GNSS/IMU samples are left out too, while what follows a sample (a host's `observe`, the World's `step_result`) is still compared.

**Tests:** pytest on hand-written hash files: identical runs pass; a single differing line is reported with its step and kind.

*As implemented — tests:* `tools/data-trace/tests/hashdiff/test_hashdiff.py` (21 cases): reading (escaped names, comments, a process name with a space, malformed lines with their line numbers, no header, another format version); identical runs as directories and as two files; a differing stream message (only the first difference is reported, with both hashes and line numbers); a differing sample with the GPU note, and the same runs identical with `ignore` while a later `observe` still differs; different items at the same place, another run number, a run that ends early; a process in one run only; paired files of different processes, a file against a directory, an empty directory and a missing run (exit 2).

## 21.3 Determinism tests
03 §6, 13 §6, A-93.

- [x] `system_determinism_synthetic` (`[gpu]`): the synthetic test world, `example_lane_follower` with a roof lidar (`raycast_mesh`), GNSS/IMU and `ideal_objects` with noise, 600 steps; run World + Driver Host + stepper twice with `--record-hashes` in each process; `avis-hashdiff` must report no difference for any process.
  *As implemented:* the system tests are Python scripts in `tests/system/`, registered by `tests/system/CMakeLists.txt` and run as `uv run --project tools/data-trace python tests/system/<script>.py …`, so they call `avis-hashdiff` (`data_trace.hashdiff.main.run`) directly; without `uv` they aren't added. `avis_system.py` starts the processes: each run has its own directory under `<build>/system_tests/<test>/` holding every process's configuration (written there: loopback `tcp/127.0.0.1` endpoints on ports picked for the run, multicast scouting off, the log file there), console output (`*.out`), log and hash file (`world.hashes`, `driver_host.hashes`, `stepper.hashes`). A process counts as started when it logs that it's running; it's stopped by its stop event (`Local\<program>_stop_<pid>`), and must then exit with 0. The processes are in a job object that ends with the script, so a test killed by its timeout leaves none behind. `determinism.py` runs the scenario twice (*first*, *second*) and compares each later run with the first per process. A failed run prints the tails of every process's output; a load refused with `gpu_unsupported` exits 77, CTest's `SKIP_RETURN_CODE`. The tests carry the labels `system` and `gpu` and run serially (`ctest --test-dir <build>/tests -L system`). The run is `tests/system/runs/synthetic_lane_follower.avis.yaml`: the synthetic drive is 6 s long, so a 10 ms timestep gives the 600 steps (601 with step 0). Its host has a VLP-16 `raycast_mesh` roof lidar with range noise and dropout, `ideal_gnss_imu` with noise on every value, and the lane follower asking for noisy `ideal_objects`. For that, `example_lane_follower` gained an `object_noise` parameter map (`position`, `yaw`, `size_bias`, `dropout`, all 0 by default for no noise), which it passes on in its `ideal_objects` requests. All three files are identical (World 4530 lines, host 2169, stepper 3631 over 601 steps). Debug and Release builds give the same hashes too.
- [x] A variant with the processes started in the other order and a deliberately slow host (a test-build option that sleeps in `observe`), so arrival order and timing differ: still identical.
  *As implemented:* `determinism.py --variant` adds a third run, *reordered*: the host is started first and the World second, and the World connects to the host rather than the other way round. The host also sleeps 20 ms on its step executor before each observe: its run takes 21 s against the others' 5.5 s, and is still identical. The sleep is `driver_host.yaml`'s `testing: { observe_delay: <duration> }` (`testing_settings`, passed to `step_executor_options::observe_delay`). That section exists only when the CMake option `AVIS_BUILD_TEST_MODELS` (ON, declared in `apps/driver_host/CMakeLists.txt`, a public compile definition of `AVIS_DRIVER_HOST_COMPONENTS`) is set; without the option the key is unknown, and CMake leaves out `--variant`. Task 21.4's fault test models come under the same option.
- [x] `system_determinism_kitti360` (local only, skipped without the world): the same on the first KITTI-360 world over its whole window.
  *As implemented:* `tests/system/runs/kitti360_lane_follower.avis.yaml`, with the example run's host (`data/runs/hosts/lane_follower.yaml`: an HDL-64E roof lidar, GNSS/IMU, `ideal_objects`) over the whole of the pack's main drive (`window: { start: 0s, end: 125s }`, 6251 steps at 20 ms). It doesn't use the example run's own world setup, whose window is in frames (250–1450), because the World doesn't read a window in frames yet ("a window in frames needs the main drive's reference timeline"). The world root is the cache variable `AVIS_SYSTEM_TEST_WORLDS_ROOT` (default `D:/Data/avis/worlds`, as `data/world.yaml`); the test exits 77 when `kitti360_2013_05_28_drive_0000` isn't there. It carries the label `local` and is **disabled in Debug builds**, where the World takes 20–30 s to load each tile. In Release each run takes about a minute (1 min 48 s for both). The two runs are identical (World 45464 lines, host 26256, stepper 32962).
- [x] Record the GPU, driver and per-process final hashes in **As implemented** as the first per-GPU reference (D-301).
  *As implemented:* `determinism.py` prints the World's `GPU:` line and each process's last line. The first reference, on an AMD Radeon RX 7800 XT, driver 32.0.32029.2010 (ray tracing tier 1.1), Windows 11 build 26300, in Debug and Release alike:

  | Run | World (`step_result`, last step) | Driver Host (`observe`, last step) | Stepper (`step_result`, last step) |
  |---|---|---|---|
  | `synthetic_lane_follower` (step 600) | `63763082fe812fc1` | `41a6235e9e48e906` | `63763082fe812fc1` |
  | `kitti360_lane_follower` (step 6250) | `8cb2bbd9e9b981c7` | `761492c7d7633a5c` | `8cb2bbd9e9b981c7` |

  The World's and the stepper's last lines are the same `step_result`, hashed by each.
  These are the final lines only. A hash also changes with the run files, the world packs or the built-in models, so they're a reference for this commit, not a fixed golden value; the open point on where per-GPU references are stored stands.

*As implemented — found in passing:* every subscriber sample asked zenoh-c whether its payload was in shared memory (`is_shared_memory_payload`, for the task 13.6 counters). zenoh-c logs the error "Failed to convert the payload" for every payload that isn't, so a run filled the logs: about 10 000 lines in the stepper's and 3 000 in the World's per synthetic run. A subscriber now asks only when its session has shared memory enabled, since only then can a sample arrive in it (02 §2.1).

*As implemented — tests:* `system_determinism_synthetic` (40 s in Debug) and `system_determinism_kitti360` (Release). In `AVIS_TESTS`: the lane follower's `object_noise` reaching its requests (`fake_world::last_ideal_objects_request`), and the `testing` section of `driver_host.yaml` in either build.

## 21.4 Fault, debug-mode and lost-process tests
13 §6, 02 §8, §8.1, 05a §8, §9.

- [x] `AVIS_BUILD_TEST_MODELS` (a CMake option, on in test builds): fault test models registered in the Driver Host: `test_throws`, `test_returns_error`, `test_null_dereference`, `test_nan_pose`, `test_wrong_time`, `test_sleeps` (configurable by parameter, at a configurable step).
  *As implemented:* `tests/driver_host/test_models/fault_test_models.cpp`, which `apps/driver_host/CMakeLists.txt` adds to `AVIS_DRIVER_HOST_COMPONENTS` when the option (ON, from task 21.3) is set; so they're in the deployed `avis_driver_host.exe`, and the Workbench can pick them (21.6). They're parked at the spawn (zero speed, the step's time), and fail once at `at_step` (integer, default 10) in `phase` (`advance` | `observe`, default `observe`):
  - `test_throws` throws a `std::runtime_error` ("test_throws: thrown at step k in observe");
  - `test_returns_error` returns an error;
  - `test_null_dereference` writes through a null pointer;
  - `test_nan_pose` reports a NaN x in advance;
  - `test_wrong_time` reports `t_k + 1 ns` in advance.

  `test_sleeps` doesn't fail: it sleeps `duration` seconds (default 10). With `freeze_process: true` it first suspends every other thread of the process (listed with a Toolhelp snapshot, all of them suspended, then resumed after the sleep), which is how a breakpoint freezes a host, heartbeats and Zenoh included. `fault_test_models.h` lists the names, and the conformance suite skips them.
- [x] `system_model_faults`: each test model through the stepper: the World reports `host_fault` with the fault text at the right step; the stepper's step result carries it; after `test_null_dereference` a reload creates a fresh instance and the run reaches the fault step again.
  *As implemented:* `tests/system/model_faults.py`. One World and one host serve every case, each a run file and host setup written into the test's directory (`avis_system.host_setup`, `avis_system.scenario`) on the synthetic world. For each fault model the stepper ends with exit code 6 and the line "step k: host-a: host_fault: …", and the World logs "step k faulted: host_fault, host host-a: …", both with the model's text. The texts are, for example, "the vehicle state's pose.position isn't finite", "the vehicle state is at 180000001 ns, not at t_9 = 180000000 ns" and "access violation (0xC0000005) writing 0x0 at avis_driver_host.exe+0x32b080". `test_null_dereference` runs twice: the second run loads a fresh instance and faults at the same step. `test_sleeps` (3 s at step 5) is a silent slowdown: 20 steps, no fault. At the end both processes stop with exit code 0, the host with its abandoned instance too. The stepper's failure line used to repeat the step and the status that the coordinator's message already starts with; it now drops them from the message.
- [x] `system_debug_mode`: a Driver Host with `--debug` whose model sleeps longer than the host timeout and Zenoh's default lease completes the step without a pause; the same without `--debug` gives `host_unresponsive`.
  *As implemented:* `tests/system/debug_mode.py`, with `test_sleeps` freezing the host (`freeze_process`) for 12 s at step 5. A model that only sleeps wouldn't do: the host's service thread keeps beating, so nobody would time out even without `--debug` (05a §8's hang). Without `--debug`, the World reports "step 5 faulted: host_unresponsive, host host-a: host-a silent for 5014 ms in observe 5", and the stepper ends with it (exit code 7). With `--debug`, the run first **hung**. The host's 1 h lease kept the others waiting, but on thawing, the host's own Zenoh found the World's and the stepper's links silent for longer than *their* 10 s leases and dropped them. Their tokens went with them, and the host unloaded and unbound at once, while the World waited for it forever. Fixed on both sides (02 §8.1):
  - The host, in debug mode, gives the World's and the Workbench's tokens `host_service_options::debug_peer_grace` (30 s) to come back. They were back 20 ms later.
  - The World re-sends the pending phase as soon as a suspended host's token reappears, instead of at the 60 s query backstop.

  Now the debug run completes its 10 steps in 12.4 s, without a fault.
- [x] `system_world_lost`, `system_host_lost`: killing the World mid-run makes the stepper report `disconnected` and the host unload; killing the host makes the World report `host_lost` and the stepper pause; a restart requires a reload (A-16).
  *As implemented:* `tests/system/lost_process.py --lost world|host`, on the determinism tests' synthetic run with the host's 20 ms observe delay, so the run is still going when the process is killed (`TerminateProcess`) after step 100 (from the stepper's flushed hash file).
  - World: the stepper ends with "world-system: world_lost: 'world-system' is gone: its liveliness token went" (the coordinator shows the World `disconnected`; exit code 6), and the host logs "the World is gone: unloading the run".
  - Host: the World logs "step k faulted: host_lost, host host-a", and the stepper pauses on `host_lost` and ends (exit code 6).
  - In both cases the killed process is started again and a new run, a new load from step 0, completes 50 steps.

  Two real races turned up, both now fixed (02 §8):
  - The World's phase query to the killed host ended with no reply before its token went, and was reported as `host_fault`. A query without any reply now means `host_lost`.
  - The stepper's step query to the killed World failed (`request_failed`, exit code 7) at the same moment as `world_lost`. A later fault now replaces a failure of the same step, as in the coordinator.

  The restarted World is configured to connect to the host itself (`world_restarted.yaml`), because with multicast scouting off nothing makes the host↔World link again soon. On a network with scouting, scouting does.

*As implemented — tests:* the four system tests above, in Debug and Release: `system_model_faults` takes 4–5 s, `system_debug_mode` 27 s, `system_world_lost` 14 s and `system_host_lost` 12 s; `system_determinism_synthetic` still passes with the same hashes. In `AVIS_TESTS`, `test_fault_test_models.cpp` (with the option) covers each fault model failing at its step with its text, `test_sleeps` sleeping only at its step, and `freeze_process` stopping another thread for the whole sleep. `test_host_service.cpp` checks that in debug mode the World and the Workbench may come back within the grace, and that the host unloads and unbinds when they don't. The stepper's fault message is checked to give the step and status once.

## 21.5 Shared memory and performance
02 §2.1, 02a §5.5, D-235, D-301.

- [ ] With task 13.6's outcome: if shared memory is supported, run `system_determinism_synthetic` with `zenoh.shared_memory.enabled: true` on World and host and compare against the run without it — identical hashes (D-235); then decide the default in `data/world.yaml` and `data/driver_host.yaml` and record it.
- [ ] Measure on the development machine (AMD RX 7800 XT, D-301), with the stepper at `max`: steps per second for the KITTI-360 run, the World's phase timings (actors, advance wait, compose, contacts, sensors, observe wait, publishing) and the host's, and the scene stream bytes per step. Record them; no target is set by the design for the step rate, so these are the baseline for later milestones.

## 21.6 The milestone-1 run in the Workbench
00 §3, 04b §12 (R1–R3), 12 §11.

A manual checklist, recorded in **As implemented** with screenshots:
- [ ] Start the Workbench with `local_processes` on; it starts the World and the Driver Host and binds them (12 §13). Open `data/runs/kitti360_0000_lane_follower.avis.yaml`, accept its pins, and *Start*.
- [ ] **R1:** the world mesh is shown from the tile cache, with LODs, placed by `anchor_to_run`; debug colouring shows `filled` faces and the actors' height offsets.
- [ ] **The run:** the lane follower drives the recorded route at its target speed; the follow camera tracks it; the vehicle's trail, its debug layers (corridor, look-ahead, candidates) toggle on and off and the host stops publishing the hidden ones; `control.*` and `planner.*` signals plot over time; the recorded actors move; the `ideal_objects` boxes show next to the actors.
- [ ] **R2:** the roof lidar's points show in 3D and hold the commit; *Check sensors at recorded frame* overlays synthetic and recorded sweeps in two colours (with the `recorded_trajectory` model for exact poses); the World logs its missing-return rate and point-to-mesh distance; bad tiles are noted.
- [ ] **R3:** a scenario variant that drives into the kerb and onto the sidewalk produces `contact_start` (`kerb`), `left_drivable` and `entered_drivable` markers; *Pause On* `left_drivable` stops the run with that step on screen; running again from step 0 stops at the same step.
- [ ] Pause, single step, resume, speed changes, *Stop*, *Reset*; editing a model parameter and starting again; rebuilding the Driver Host and starting again (the Workbench restarts it, 12 §13).
- [ ] A host fault (a test model) pauses with the banner and a timeline marker; *Reload run* restarts at step 0.
- [ ] Screenshots of the viewport and the window carry the scenario, step, World and host ids.

## 21.7 Docs and milestone review
- [ ] Update [13 §6, §10](../design/13-build-and-quality.md#6-testing-strategy) with the stepper's CLI, the system tests and what CI runs.
- [ ] Write a short **milestone-1 review** in **As implemented**: what the run taught (00 §3: "the order after milestone 1 may change with what that run teaches"), the open issues found, and whether milestones 2–5 (tasks 22–25) keep their order. Update the [README](README.md)'s milestone table accordingly.
- [ ] Add rows to the [README](README.md).

## Acceptance criteria
- The stepper binds a World and hosts, runs a scenario at `max` speed, stops at a marker, and records hashes.
- The same run twice gives identical hashes per process on the same GPU and driver, with different process start orders and timing.
- Model faults, debug mode and lost processes behave as 02 §8, §8.1 and 05a §8 describe, end to end.
- The milestone-1 checklist passes in the Workbench: the lane follower drives the recorded route through the first KITTI-360 mesh world with GPU lidar, `ideal_objects`, `ideal_gnss_imu`, `ground` and contacts, inspected with the world mesh, debug layers, signals, the timeline and pause on marker.

## Open points
- **Sharing the coordinator.** The stepper needs the Workbench's lockstep coordinator and scene stream. Proposed: they live in `AVIS_WORKBENCH_SIMULATION` (Qt-free, task 12), which the stepper links; if that library pulls in the representation or rendering, the coordinator and scene stream move to a smaller `AVIS_LOCKSTEP` library both link. *Settled (task 21.1):* the stepper links `AVIS_WORKBENCH_SIMULATION` directly. It does pull in the representation and rendering libraries, but they link and run without a GPU device (the stepper never creates a renderer), and the stepper uses the scene applier and sensor observer from them, so no `AVIS_LOCKSTEP` split was made.
- **Per-GPU reference hashes.** D-301 keeps lidar and camera reference hashes per GPU and driver. Where they're stored (a file in `tests/data/` keyed by adapter and driver version) is decided when a second GPU is available to compare.
