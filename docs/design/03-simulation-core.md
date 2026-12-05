# 03 — Simulation Core

Covers the virtual clock, the fixed-timestep tick loop in the Workbench, time scaling, silent slowdown, render interpolation, pausing (including pause on marker), and the determinism rules that apply to all three applications. The two-level lockstep that the tick loop drives is in [02 §7](02-communication.md#7-lockstep-protocol-workbench--world) and [02a §3](02a-world-host-protocol.md#3-lockstep-advance-and-observe).

## Code placement

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| Virtual clock facade (`basic_virtual_clock`, `virtual_clock_state`: the committed tick's time, §2) | `avis` | `AVIS_LIB` | `include/avis/virtual_clock*.h` (existing) |
| Finite state machine | `avis` | `AVIS_LIB` | `include/avis/finite_state_machine.h` (existing) |
| Simulation time types (`simulation_duration`, `step_index`), clock state machine | `avis::simulation` | `AVIS_LIB` | `include/avis/simulation/time.h`, `clock.h` |
| Step pacer and `time_scale` (§4.2), effective speed (§5.1), time anchors and `render_time` (§5.2), the pause set (§5.3), and `tick_controller`: the tick loop's decisions | `avis::simulation` | `AVIS_LIB` | `include/avis/simulation/step_pacer.h`, `effective_speed.h`, `time_anchor.h`, `pause_on_marker.h`, `tick_controller.h` |
| Seeded random streams and seed derivations (§6) | `avis::simulation` | `AVIS_LIB` | `include/avis/simulation/random.h` |
| Tick loop (the thread, its queue and waits, carrying out `tick_controller`'s actions), `apply_result`, mapping timeline events onto markers, the pause-on UI, interpolation anchor publishing | `avis::workbench` | `AVIS_WORKBENCH_SIMULATION` | `apps/workbench/simulation/simulation_thread.*` |

The tick loop's **decisions** live in the library as `tick_controller`, a pure, single-threaded component driven by explicit wall times, with no threads, network or scene. So all of this document can be tested with a fake wall clock and a fake World, and the headless stepper (task 21) can reuse them. The Workbench's simulation thread only wires the inputs and carries out the actions (§4.2).
| Render interpolation | `avis::workbench::rendering` | `AVIS_WORKBENCH_RENDERING` | `apps/workbench/rendering/` |

## 1. Requirements

- The Workbench main loop is based on a **virtual clock**, for determinism across runs.
- **Fixed timestep** with a configurable `delta_time`.
- Runs at wall-clock speed, or **slower/faster** on request. **No rewind** (D-213).
- Frame rendering and simulation ticks are **independent**. Poses are **interpolated** for frames between ticks.
- If the World or a host can't keep up, the clock **silently slows down** to stay deterministic.
- The Workbench can **start and pause** the simulation, single-step it, and **pause on marker**: stop as soon as a chosen kind of timeline marker occurs (D-213).
- Running again gives the same run: *"run it again and look at the same moment"* depends on determinism (§6).

## 2. Time representation

```cpp
namespace avis::simulation
{
    using simulation_duration   = std::chrono::nanoseconds;         // int64
    using simulation_time_point = std::chrono::time_point<simulation_clock, simulation_duration>;
    using step_index     = std::uint64_t;

    // t_k = k * delta_time, exactly; never accumulated
    constexpr simulation_duration time_of_step(step_index k, simulation_duration delta_time) { return delta_time * static_cast<std::int64_t>(k); }
}
```

- Simulation time is always derived from the **step index**: `t_k = k · delta_time`. Accumulating floating-point time is forbidden.
- `delta_time` must be a whole number of nanoseconds. It defaults to **20 ms (50 Hz)**, and the scenario may set any value from 1 ms to 100 ms. Sensors typically run at about 10 Hz, so 50 Hz leaves the models' motion finer resolution than the sensor rate.
- `validate_delta_time` checks the range; the scenario parser's `validate_parsed_delta_time` takes the parsed double and also rejects NaN and infinity.
- The existing `avis::basic_virtual_clock<StoragePolicy>` / `virtual_clock_state` stay as the **`std::chrono`-compatible clock facade** (`simulation_clock`, with `tls_state_policy`): `now()` returns the time of the current committed tick, bound to the simulation thread's state.
- `virtual_clock_state` holds **only** that time, in an atomic. The simulation thread sets it with `set_committed(t_k)` when step `k` commits, and `reset()`s it for a new run; it never advances by itself. Its iteration-1 wall-clock mode (resume, pause, scale, update from real time) is gone, since it read the wall clock for simulation time (§6). A free-running clock for tools would be a separate type.

## 3. Clock state machine

Implemented with the existing `avis::finite_state_machine`.

```mermaid
stateDiagram-v2
    [*] --> stopped
    stopped --> loading: start (run files valid)
    loading --> running: World and every host loaded, step 0 committed
    loading --> stopped: load failed
    running --> paused: pause / pause on marker / lockstep failure / fault
    paused --> running: resume / retry ok
    running --> stopped: stop / end of data
    paused --> stopped: stop
```

| State | Ticks? | Rendering? | Run-file editing? |
|---|---|---|---|
| `stopped` | No | Yes (the last run's scene until *Reset* or the next start, otherwise the world mesh or an empty scene with the grid) | **Yes** (only here) |
| `loading` | No | Yes | No |
| `running` | Yes | Yes | No |
| `paused` | No | Yes (shows the last committed step exactly, §5.2) | No |

There's also a **single step** command, available while paused, which issues exactly one tick.

A **fault** (a host's fault, or a `host_fault` marker) pauses too, but the run can then only be stopped or started again: *resume*, *single step* and *retry* are refused. After a **failure**, *Retry* ([02 §8](02-communication.md#8-failure-handling)) re-sends the failed step, and the clock runs again when it commits; if the step already committed late, the clock runs again at once.

`loading` covers the whole load order of [02 §7.2](02-communication.md#72-rules) rule 4: the World's `load`, then every host's, then step 0. Reaching the end of the run (`end_of_data`) moves the clock to `stopped`. The final state stays visible until *Reset*.

## 4. Tick loop

### 4.1 Variables

| Symbol | Meaning |
|---|---|
| `s` | Time scale: a **rational** from the fixed list of the simulation bar ([12 §6](12-workbench.md#6-panels-and-controls)): 0.1×, 0.25×, 0.5×, 1×, 2×, 4×, 10×, plus `max` (as fast as the World and hosts allow) |
| `k_c` | Last **committed** step (its result has been applied) |
| `T` | Virtual target time, advanced by wall time × `s` |
| `in_flight` | Whether a step request is outstanding |

### 4.2 Algorithm (simulation thread)

```text
loop:
    wall_now = steady_clock::now()
    if state == running:
        T += (wall_now - wall_previous) * s          # in simulation_duration, integer arithmetic via ratio
        # silent slowdown: never let T run past the next step not yet sent
        T = min(T, time_of_step(k_c + (2 if in_flight else 1), delta_time))
        if not in_flight and T >= time_of_step(k_c + 1, delta_time):
            send step_request(k_c + 1) to the World  # async; reply, streams and samples post to the simulation thread queue
            in_flight = true
    wall_previous = wall_now

    drain queue:
        on step k committed:          apply_result(k); k_c = k; in_flight = false
                                      update_commit_rate(wall_now)                     # §5.1
                                      if markers of step k match the pause set:        # §5.3
                                          transition(paused); anchor = { t_k, wall_now, 0 }
                                      else:
                                          anchor = { t_{k-1}, wall_now, s_effective }  # §5.2
                                      publish_snapshot(k)
        on failure or fault:          transition(paused); anchor = { t_k, wall_now, 0 }; republish_snapshot()
        on simulation command:        start / pause / resume / step / stop / set_scale (pause, step and resume set the anchor, §5.2)
        on presentation command:      apply it; re-run the representation for affected entities; snapshot_dirty = true   # §4.4

    if snapshot_dirty and wall_now - last_presentation_publish >= 16 ms:
        republish_snapshot()          # same step and times, §4.4
        snapshot_dirty = false

    wait until next event, next due tick or pending republish (condition variable with timeout)
```

- **Clamping `T`** is how silent slowdown works. `T` stops at the time of the next step not yet sent: `t_{k_c+1}`, or `t_{k_c+2}` while step `k_c+1` is in flight. So the time the World and the hosts spend on a step counts towards the next one: a step that commits within `Δt / s` of wall time keeps the full speed. A slower one leaves exactly one step due at its commit. Slowness is never a failure: only silence pauses ([02 §7.2](02-communication.md#72-rules)). Nothing accumulates, so there are no catch-up bursts. A failed step brings `T` back to `t_{k_c+1}`. (Clamping to `t_{k_c+1}` while a step is in flight, as iteration 2 first wrote it, would lose each step's round trip: a 10 ms round trip at 1× with `Δt` = 20 ms would give one step per 30 ms. Task 14.3 found this.)
- **Integer scaling.** `s` is a ratio `n / d`, so `T` advances by `elapsed × n / d` in integer nanoseconds, and the remainder of the division carries over to the next advance. So 0.25× and 0.1× are exact over any run, and no floating point touches simulation time. A free-form scale (a slider) would need a fixed denominator such as per-mille; the UI offers only the list.
- With `s = max`, the `T` check is skipped and the next step is sent the moment the previous one commits.
- The loop doesn't spin. It blocks on a condition variable until a result, a command or the next due time.
- **Effective speed** is `s_effective` (§5.1), published to the UI status bar for information only.
- **`tick_controller`** makes the loop's decisions. Its inputs are the commands (start with the validation outcome, pause, resume, single step, retry, stop, set scale, set the pause set), the lockstep coordinator's reports (load completed, step `k` committed with its markers, step failed as a failure or a fault, end of data), presentation changes, and the wall time. Each call returns the **actions**: send `load`, a step request or `unload`; publish or republish the snapshot with its anchor; the clock's new state; and `wake_at`, the next due wall time or republish time, which bounds the condition-variable wait. A command the state doesn't accept is an error and changes nothing. The simulation thread carries out the actions, and sets the clock facade's committed time (§2) at each commit.
- `unload` is sent after a failed load and on *stop*, but not at the end of data: the World is then `ended`, and the next load restarts it.

### 4.3 `apply_result(k)`
On the simulation thread, in a fixed order:
1. Apply the step's scene stream messages **source by source**, in the order of the `step_result`'s `sources[]` (the World first, then each host by host index), and within a source **in stream-sequence order** ([02 §7.3](02-communication.md#73-stream-sequencing-and-commit-per-source)): entity creations and deletions, world tiles, transforms and vehicle states, properties, geometry chunks, timeline events ([08 §3.1](08-scene-management.md#31-streamed-entities)). Streamed entity ids map to scene entities through the `streamed_entity` index.
2. Apply the lockstep sensor samples the 3D view shows (lidar points) to their sensor entities ([12 §11.1](12-workbench.md#111-sensor-views)).
3. Record the step's **signals** (numeric properties) and **markers** (timeline events, plus the Workbench's own `host_fault` and long-step markers) in the run's history ([12 §11.3](12-workbench.md#113-signal-plots), [§11.4](12-workbench.md#114-timeline)).
4. Run the scene representation, which updates the mesh and material components for display shapes, geometry, lidar points and world tiles ([12 §9](12-workbench.md#9-scene-representation)).
5. Update the scene graph's world transforms.
6. Publish the snapshot ([08 §6](08-scene-management.md#6-simulation--render-synchronisation-snapshots)).

The Workbench adds no simulation content of its own: everything in the scene except its helpers (grid, axes, sun) comes from the World and the hosts.

### 4.4 Presentation-only republish
Some UI commands change only what is shown, not the simulation: selection, visibility, helper toggles, representation settings, debug-layer toggles, `visualization` edits and *Reset* (the full list is in [12 §4.1](12-workbench.md#41-presentation-commands)). They work in **every** clock state, including `paused` and `stopped`, and must not wait for the next step.
- The simulation thread applies the command and re-runs the scene representation for the affected entities only. It then marks the snapshot dirty.
- After draining the queue, a dirty snapshot is rebuilt with `make_snapshot` and republished, **coalesced** to at most one presentation republish per 16 ms.
- A republish keeps the step fields **unchanged**: `step`, `time_previous`, `time_current`, the time anchor, and every `world_previous` / `world_current`. Interpolation is therefore unaffected.
- When a step commits while a presentation change is pending, the step's normal publish already includes it.
- Presentation commands never touch World or host state or the step sequence, so determinism is unaffected. A debug-layer toggle also sends `layers` to the host ([02 §5.9](02-communication.md#59-layers)), which changes what the host publishes from the next step, never what its model computes.

## 5. Render interpolation and pausing

The renderer runs at display rate, independently of ticks. Each snapshot `k` carries, for every renderable entity, `world(t_{k-1})` and `world(t_k)` plus the times `t_{k-1}` and `t_k`.

The simulation thread also publishes a **time anchor** with each snapshot: `{t_base, wall_base, rate}` (§5.2). The renderer's frame chain computes its presentation time as

```text
t_render = clamp(t_base + (wall_now - wall_base) * rate,  t_{k-1},  t_k)
alpha    = (t_render - t_{k-1}) / (t_k - t_{k-1})
```

Rendering lags simulation by one tick, the standard price for smooth interpolation. If a commit comes later than expected, `alpha` saturates at 1 and the image holds still instead of extrapolating. Interpolation and the anchor are presentation only.

### 5.1 Effective speed (`s_effective`)
The rendered time should advance as fast as steps **actually** commit, not as fast as the requested scale says.

- At every commit the simulation thread measures `r = Δt / (wall_commit_k − wall_commit_{k−1})` and keeps an exponential moving average over about the last 8 commits: `ema = ema + (r − ema) / 8`.
- `s_effective = min(s, ema)` for a finite scale, and `s_effective = ema` for `max`.
- Intervals that contain a pause aren't measured: the first commit after *start* or *resume* only records its wall time, and commits while paused (single steps) aren't measured at all. Until there's a sample, `ema` starts at `s` (or, for `max`, at `Δt` divided by that first step's round-trip time, from send to commit, which `tick_controller` measures).
- A commit several steps after the last measured one measures `(k − k_last) · Δt` over its interval.

### 5.2 Time anchor: commit, pause, single step, resume

| Event | Anchor `{t_base, wall_base, rate}` | What you see |
|---|---|---|
| Step `k` commits while running | `{t_{k−1}, commit time, s_effective}` | Motion from `t_{k−1}` towards `t_k` |
| *Pause*, pause on marker, or a pause caused by a failure | `{t_k, now, 0}` | The image **snaps to step `k`**, the committed state; it then matches the inspector, the sensor views, the plots and screenshot metadata, which all refer to step `k`. |
| *Single step* (while paused) commits step `k` | `{t_k, now, 0}` | The new step, at `t_k`, right away |
| *Resume* | stays `{t_k, …, 0}` until step `k + 1` commits | The image holds at `t_k`, then interpolates `t_k → t_{k+1}` normally |
| *Stop*, end of data | `{t_k, now, 0}` | The final committed state, until *Reset* |

Pause, single step, resume and stop republish the snapshot with only the anchor changed, through the presentation-republish path (§4.4).

Interpolation per entity:
- Position: `lerp`. Rotation: `slerp` on the shortest arc. Scale: `lerp`.
- Entities that appear in snapshot `k` but weren't in `k−1` are not interpolated; they pop in. A discontinuity ([02 §6.3](02-communication.md#63-transform_update)) shows the new pose directly.
- Interpolation lives purely in the renderer. Simulation state is never interpolated.

### 5.3 Pause on marker
The developer chooses **marker kinds** that pause the run as soon as they occur ([02 §6.8](02-communication.md#68-timeline_event)): for example `contact_start`, `left_drivable`, `host_fault`, `privileged_use`, or `model_event`s by name. The defaults come from `workbench.yaml` and the scenario's `visualization` section can override them ([04 §2.2](04-scenario-and-dataset.md#22-scenario)). A scenario's list replaces the configured one, even when it's empty. Each `pause_on` entry is a marker kind's name, or `model_event:<name>` for a model event by name; an unknown entry is a configuration error naming it. The Workbench's own `long_step` marker can be chosen too.

- The check runs at **commit**, on the committed step's markers, so the run stops with step `k` on screen, exactly the step in which the marker occurred (§4.2).
- A fault always pauses, whether or not `host_fault` is in the set.
- Because a run is deterministic (§6), running again from step 0 pauses at the same step, which is how a developer gets back to a moment without rewinding.

## 6. Determinism rules

"Deterministic" in iteration 2 means: **the same run files (by hash), the same world asset pack (by manifest hash) and sequence packs, the same World and Driver Host binaries (with their built-in models), on the same machine configuration, produce bit-identical step results, scene stream messages and sensor samples for every step index**, apart from the replies' wall-clock `timings`, which are diagnostics only (A-94). For camera and lidar samples, "the same machine configuration" includes **the same GPU and driver** (D-261, D-262).

| Rule | Applies to |
|---|---|
| Simulation time comes from `step_index · delta_time`, never from wall clock | All |
| No reading of wall-clock time in simulation logic (pacing only) | All |
| A single seeded PRNG per subsystem, seeded via SplitMix64: each host from `scenario.random_seed` and `xxh3(host_id)`, with the scenario's host id, never the process's ([02 §5.4](02-communication.md#54-connect--disconnect)); each sensor from the host's seed and `xxh3(sensor name)`; `ideal_objects` noise from the host's seed, the step index and the request index. PCG32 for the streams models and sensor noise use (small state, cheap to fork per object), `std::mt19937_64` only where a library API needs a standard engine, never `std::random_device` | World, models |
| The World processes host replies in **host-index order**, never arrival order, and iterates actors, tiles and hosts in id order | World |
| The set of tiles that take part in a step follows the active-set rule, never load timing; a step waits for missing active tiles ([05 §5.2](05-world.md#52-active-set-and-far-ring)) | World |
| CPU ray casts (`ground`, contacts, `ideal_objects` occlusion) use the fixed traversal order and tie-break of [05 §5.3](05-world.md#53-cpu-bvh) | World |
| Sensor views render with the deterministic render profile (no TAA, fixed exposure, no temporal effects) ([11 §16](11-renderer.md#16-sensor-views)) | World |
| A sample depends only on the state, its sensor's parameters and seed, never on subscription order or observers | World |
| Static world requests are pure; dynamic ones (`ideal_objects`) answer from the latest composed state and are published | World, models |
| Results must not depend on thread timing. Parallel work combines results in a fixed order, for example by index | All, models |
| Scene diffs are published in a stable order (entities sorted by `entity_id`), and the Workbench applies sources in `sources[]` order, each in stream-sequence order | World, Driver Host, Workbench |
| Debug-layer settings change only what a host publishes, never what its model computes | Driver Host, models |
| Floating-point environment: default rounding, `/fp:precise` | All |
| Containers iterated for simulation logic must have deterministic order (no iteration over `unordered_map` for logic) | All |

The seeds come from named functions in `avis/simulation/random.h`, which every process uses, so they can't drift apart. `mix_seed(seed, v)` is one SplitMix64 step over `seed XOR v · 0xD6E8FEB86659FD93`, and:

- `host_seed = mix_seed(scenario.random_seed, xxh3(host_id))`, which the Workbench sends in the host's `load`
- `sensor_seed = mix_seed(host_seed, xxh3(sensor name))`
- `ideal_objects_seed = mix_seed(mix_seed(host_seed, k), request index)`

where `xxh3` is the 64-bit XXH3 with seed 0. `pcg32` is the PCG-XSH-RR 64/32 reference algorithm with a stream selector. The `<random>` distributions' results differ between standard libraries, so values that must match across platforms come from an engine's raw output or `pcg32::bounded`.

**Rendering in the Workbench is not part of determinism.** TAA jitter, async compute timing and frame pacing are free to vary there. Rendering in the World for camera samples is: that's what the deterministic profile is for.

A **determinism check mode** (`--record-hashes` on the World and the Driver Host) writes per step an xxh3 hash of every reply (without its `timings`), scene stream message and sensor sample (decoded pixels for images, so raw and QOI deliveries hash the same) to a file per process ([05 §13](05-world.md#13-determinism), [05a §11](05a-driver-host.md#11-hashes-logs-and-telemetry)); `avis-hashdiff` compares two runs per process ([13 §6](13-build-and-quality.md#6-testing-strategy)).

> **As implemented** (task 21.1): the headless stepper writes one too, for the Workbench's side: per committed step, each applied stream message's whole frame as it arrived, each observed lidar sample, and the `step_result` without its timings, in the same `run step kind name sequence hash` format (process `stepper`, [13 §6](13-build-and-quality.md#6-testing-strategy)).

> **As implemented** (task 21.2): `avis-hashdiff` (a `data-trace` entry point, [13 §5](13-build-and-quality.md#5-python-tools)) compares two runs' files per process line by line, since each process writes a step's lines in a fixed order, and reports the first line whose item or hash differs. Sample hashes are compared by default, with a note on a mismatch; `--camera-and-lidar ignore` leaves them out for runs on different GPUs or drivers.

> **As implemented** (task 21.3): checked end to end with the World, a Driver Host and the stepper as processes: the lane follower with a noisy lidar, noisy GNSS/IMU and noisy `ideal_objects`, on the synthetic world (601 steps) and on the first KITTI-360 world (6251 steps). Every process's hash file is identical from run to run, samples included. That holds with the processes started in the other order and a host that sleeps before each observe, and between Debug and Release builds. The first per-GPU reference hashes (D-301) are in [task 21.3](../tasks/21-stepper-and-milestone-1.md#213-determinism-tests).
