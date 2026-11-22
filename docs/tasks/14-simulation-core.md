# Task 14 — Simulation core

| | |
|---|---|
| Milestone | **1** (the first end-to-end run). Pause on marker (14.5) is part of milestone 1's scope (00 §3). |
| Design | [03 — Simulation Core](../design/03-simulation-core.md) (iteration 2). [02 §7.2, §7.4](../design/02-communication.md#72-rules) cover the lockstep rules the pacing respects; [08 §6.1](../design/08-scene-management.md#61-snapshot-contents) covers the anchor in the snapshot. Decisions D-42, D-56, D-213, D-215, A-15 ([99](../design/99-decisions-and-open-questions.md)). |
| Namespace | `avis::simulation`, plus `avis` for the existing clock facade |
| New public headers | `include/avis/simulation/`: `time.h` (extended; task 10.1 added the types), `clock.h`, `step_pacer.h`, `effective_speed.h`, `time_anchor.h`, `pause_on_marker.h`, `tick_controller.h`, `random.h` |
| New sources | `lib/avis/simulation/`: `time.cpp`, `clock.cpp`, `step_pacer.cpp`, `effective_speed.cpp`, `time_anchor.cpp`, `pause_on_marker.cpp`, `tick_controller.cpp`, `random.cpp` |
| Changed | `include/avis/virtual_clock_state.h` (reduced to the committed-tick facade and made header-only, §14.6; `lib/avis/virtual_clock_state.cpp` is removed), `include/avis/simulation/time.h`, `lib/avis/CMakeLists.txt`, `tests/CMakeLists.txt` |
| Tests | `tests/test_simulation_time.cpp`, `test_simulation_clock.cpp`, `test_step_pacer.cpp`, `test_effective_speed.cpp`, `test_time_anchor.cpp`, `test_pause_on_marker.cpp`, `test_tick_controller.cpp`, `test_simulation_random.cpp`, `test_virtual_clock.cpp` |
| Prerequisites | [Task 1](01-foundations.md) (`avis::error`, `AVIS_CHECK`), [Task 8.1](08-graphics-shaders-and-pipelines.md) (xxHash, for the seeds of 14.7), [Task 10.1](10-scene-management.md) (`simulation/time.h` with `simulation_duration`, `step_index`, `time_of_step`, `time_anchor`). The existing `avis::finite_state_machine` is used for the clock. |

The simulation core is the Workbench's virtual clock. It covers time from step indices, the clock state machine (`stopped`, `loading`, `running`, `paused`), the pacing of step requests with silent slowdown, the effective speed, the time anchor that the renderer interpolates with, and **pause on marker**. It also provides the seeded random number streams that the World and the Driver Host need for determinism (03 §6). Everything is a **pure, single-threaded component** driven by explicit wall times. There are no threads, no network and no sleeping, so all of 03 can be tested deterministically with a fake wall clock.

The loop that runs these components is the Workbench's simulation thread. It's assembled in task 12: the presentation path in 12.6, and the step path in Part B with the lockstep coordinator, which talks to the World (task 13's protocol). `tick_controller` (14.5) holds the decisions of 03 §4.2, so Part B only wires the inputs and carries out the actions.

**Not in this task.**
- The simulation thread, its command queue and condition-variable wait (task 12.6, Part B).
- The lockstep coordinator, scene stream and run history (task 12 Part B).
- The World's and the Driver Host's `--record-hashes` determinism check mode (03 §6, tasks 19–21); 14.7 only provides the seeding helpers.
- Render interpolation of transforms (task 11.5). This task provides the `alpha` calculation the renderer calls.

```mermaid
flowchart LR
    s1[14.1 Time helpers] --> s2[14.2 Clock state machine]
    s1 --> s3[14.3 Step pacer]
    s1 --> s4[14.4 Effective speed,<br/>time anchor]
    s2 --> s5[14.5 Pause on marker,<br/>tick controller]
    s3 --> s5
    s4 --> s5
    s1 --> s6[14.6 Virtual clock facade]
    s1 --> s7[14.7 Seeded random streams]
    s5 --> s8[14.8 Docs]
    s6 --> s8
    s7 --> s8
```

## Conventions for this task
- **Integer simulation time.** Simulation time is always `step_index × delta_time` in `simulation_duration` (nanoseconds). Nothing accumulates floating-point time (03 §2). Scales and rates that touch simulation time are applied with integer ratio arithmetic (14.3). Floating point is allowed only in the presentation values: `s_effective`, the anchor's `rate`, and `alpha`.
- **Wall time is an input.** Every function takes `std::chrono::steady_clock::time_point wall_now` as a parameter and never reads the clock itself, so tests drive time explicitly.
- **Tags.** `[simulation][unit]` for everything. There's no device and no runtime.
- **Errors.** A command that isn't allowed in the current state (for example `single_step` while running) returns `result<void>` with `generic_error_kind::logic_error` and a message naming the state. It's not a debug check, since the UI can race with state changes.

## 14.1 Time helpers
03 §2.

- [x] Extend `simulation/time.h` (task 10.1 added `simulation_clock`, `simulation_duration`, `simulation_time_point`, `step_index`, `time_of_step` and `time_anchor`) with:
  - `inline constexpr simulation_duration minimum_delta_time = 1ms;`, `maximum_delta_time = 100ms;` and `default_delta_time = 20ms;`
  - `result<simulation_duration> validate_delta_time(simulation_duration)`: between the minimum and maximum, and a whole number of nanoseconds (always true for `nanoseconds`; the check is for the scenario parser's input)
  - `constexpr step_index step_at_or_before(simulation_duration t, simulation_duration delta_time)`: the largest `k` with `t_k ≤ t`, for `t ≥ 0`
  - `constexpr step_index step_count_for(simulation_duration duration, simulation_duration delta_time) = ceil(duration / Δt) + 1` (02 §5.5), used by the World, the fake World and tests
  - `std::string format_simulation_time(simulation_duration)` as `12.340 s` for the simulation bar

  *As implemented:* the scenario parser's check is a separate function, `validate_parsed_delta_time(std::chrono::duration<double, std::nano>)`, since an overload would make a call with `500us` ambiguous. It also rejects NaN and infinity. Both functions fail with `generic_error_kind::invalid_configuration`, and the message names the value and the range. `step_at_or_before` of a negative `t` is 0, and `step_count_for` of a zero duration is 1 (step 0 only). `format_simulation_time` truncates to milliseconds toward zero.
- [x] `time_of_step` has an overflow debug check: `k × Δt` must fit in `int64` nanoseconds, which allows about 292 years. That's never reached, but the check documents the limit.

  *As implemented:* `time_of_step` stays `constexpr`. The check is `detail::time_of_step_fits`, and its failure path is `detail::time_of_step_overflowed`, defined in `time.cpp` (the `simulation` logger, through `check_failed`) and isn't `constexpr`, so an overflow in constant evaluation is a compile error. In release, an overflow returns `simulation_duration::max()`.

**Tests** (`test_simulation_time.cpp`):
- [x] `time_of_step(617, 20ms) == 12.34s` exactly. `step_count_for(1200 × 100ms, 20ms) == 6001`. `step_count_for` of a `t_end` that isn't a multiple rounds up.
- [x] `validate_delta_time` rejects 0.5 ms, 101 ms and negative values.
- [x] `format_simulation_time(12'340ms) == "12.340 s"`.

## 14.2 Clock state machine
03 §3.

- [x] `simulation/clock.h`: `simulation_clock_state` with the states `stopped`, `loading`, `running` and `paused`, built on `avis::finite_state_machine`, with the transitions of 03 §3's diagram. The events are:
  - `start` (`stopped` → `loading`; the guard is the caller's validation result)
  - `run_ready` (`loading` → `running`, once the World and every host are loaded and step 0 is committed, 03 §3)
  - `load_failed` (`loading` → `stopped`)
  - `pause`, `marker`, `failure` and `fault` (`running` → `paused`)
  - `resume` and `retry_succeeded` (`paused` → `running`)
  - `stop` (`running` or `paused` → `stopped`)
  - `end_of_data` (`running` → `stopped`)

  *As implemented:* the class is `simulation_clock_state` in `simulation/clock.h`, with `clock_state` as the state enum (`simulation_clock` is already the `std::chrono` facade in `time.h`). The `avis::state_machine` is private to `clock.cpp`, behind a pointer, so the class is movable and keeps its listeners when moved. Each arrow of 03 §3's diagram is one transition. `marker`, `failure` and `fault` are the same pause event with a different pause reason, and `retry_succeeded` is the resume event. `start(const result<void>& validation)` returns a failed validation's error unchanged and stays in `stopped`. In any other state, `start` is a `logic_error` whatever the validation says.
- [x] `single_step` is allowed only in `paused`. It leaves the state unchanged but records "one tick requested", which the tick controller consumes (14.5).
- [x] Queries:
  - `state()`
  - `ticks()`: true only in `running`, or while a single step is pending
  - `editing_allowed()`: only `stopped`
  - `pause_reason()`: user, marker (with the marker's kind and step), failure or fault, with the message, for the UI banner

  *As implemented:* `pause_reason()` returns `optional<pause_reason>`. It's set only in `paused` and cleared on leaving it. `pause_reason` holds a `pause_cause` (`user`, `marker`, `failure` or `fault`), the marker's kind as its `pause_on` name (a string, so the clock doesn't depend on 14.5's marker type), the step and a message (a marker's detail, such as a model event's name). There's also `single_step_pending()`. The single step is consumed with `consume_single_step()`, which returns false when none is pending. A second `single_step` while one is pending is a `logic_error`. Leaving `paused` (resume, retry or stop) drops a pending single step.

  **A note for 14.5:** the diagram has no transitions out of `paused` except resume, retry and stop. So when a single step's commit carries a marker, fails or is the last step, the clock doesn't change state. The tick controller decides: it keeps the clock `paused`, or calls `stop()` for `end_of_data`.
- [x] Each event returns `result<void>`, with a `logic_error` for an event the state doesn't accept. The current state is unchanged in that case.
- [x] State-change listeners: `on_state_changed(std::move_only_function<void(clock_state previous, clock_state next)>)`, called synchronously inside the event call. The tick controller uses it for the anchors.

  *As implemented:* listeners run after the state has changed, in the order they were added. A listener that sends an event or adds a listener trips a debug check: the event returns a `logic_error`, and the listener isn't added. `to_string` names the states and the pause causes. The error message is `<event> isn't allowed while <state>`.

**Tests** (`test_simulation_clock.cpp`):
- [x] Every transition of 03 §3's diagram is accepted, and every other `(state, event)` pair is rejected and leaves the state unchanged (an exhaustive table test).
- [x] `single_step` is accepted only in `paused`, and `ticks()` is true until it's consumed.
- [x] `editing_allowed()` is true only in `stopped`.
- [x] `pause_reason()` keeps the failure message until `resume`.
- [x] Listeners see every change once, in order.

## 14.3 Step pacer
03 §4.1, §4.2, 02 §6.2 rule 1, §6.4.

- [x] `simulation/step_pacer.h`, the virtual target time `T` of 03 §4.2 as a pure state.
  - `time_scale`: a rational `{ numerator, denominator }` for the finite scales of 12 §6 (0.1×, 0.25×, 0.5×, 1×, 2×, 4× and 10×), plus `max`. `from_double(s)` maps a double to the nearest scale in the list, and rejects values outside it.
  - `step_pacer::advance(wall_now)`: `T += (wall_now − wall_previous) × numerator / denominator`, computed in integer nanoseconds with 128-bit intermediates (or splitting) so it can't overflow, then clamped to `time_of_step(k_c + 1, Δt)`. At `max`, `T` isn't used.
  - `due()`: a step should be sent when `!in_flight` and either `T ≥ t_{k_c+1}` or the scale is `max`. It also returns true once for a pending single step.
  - `on_step_sent()`, `on_step_committed(k)` (sets `k_c`, clears `in_flight`) and `on_step_failed()` (clears `in_flight`; `T` stays clamped).
  - `next_due_wall_time(wall_now) → optional<time_point>`: when `T` will reach `t_{k_c+1}` at the current scale, so the simulation thread knows how long to wait. It's `nullopt` while a step is in flight or the clock is paused.
  - `resume(wall_now)` and `pause()`: `wall_previous` resets on resume, so a pause doesn't advance `T`.

  *As implemented:* `simulation/step_pacer.h`.
  - **`time_scale`:** `{ numerator, denominator, unlimited }`, built with `time_scale::ratio(n, d)` or `time_scale::max()`. The 12 §6 list is `finite_time_scales`.
    - `from_double` picks the nearest listed scale by ratio (log distance, so 0.3 maps to 0.25). It maps +∞ to `max`, and rejects NaN and anything outside 0.1–10 with `invalid_configuration`.
    - `to_double()` gives the double for `s_effective`, and ∞ for `max`.
  - **Exact advance:** `advance` keeps the remainder of the integer division (`elapsed × numerator mod denominator`) for the next call, so `T` advances exactly at 0.25× and 0.1×. To avoid overflow, it splits `elapsed` by the denominator and clamps before it forms a product larger than the gap. A ratio's terms must stay below 2³¹, which is a debug check.
  - **Before any commit:** the pacer starts paused with no committed step, so `next_step()` is 0. The tick controller sends step 0 itself after the load and calls `resume` at `run_ready`.
  - **Single step:** `request_single_step()` makes one step due while paused, and `on_step_sent` consumes it.
  - **On commit:** `on_step_committed(k)` raises `T` to `t_k` when it's behind, so after a single step `T` never trails the committed time, and `max` hands over cleanly to a finite scale.
  - **On failure:** `on_step_failed` brings `T` back to `t_{k_c+1}`.
  - **`next_due_wall_time`:** counts from the last `advance`, as `ceil((gap × denominator − remainder) / numerator)` nanoseconds. It returns `wall_now` when the step is due already, at `max`, or for a pending single step.
- [x] Silent slowdown is the clamp: a slow World or host leaves `T` at `t_{k_c+1}`, so nothing accumulates and there's no catch-up burst (03 §4.2).

  *As implemented:* **the clamp is the time of the next step not yet sent:** `t_{k_c+1}`, or `t_{k_c+2}` while step `k_c+1` is in flight. Clamping to `t_{k_c+1}` while a step is in flight, as 03 §4.2 first wrote it, loses each step's round trip. Then commits taking 100 ms give one step per 120 ms, not the 100 ms this task's test expects, and even a 10 ms round trip at 1× gives one step per 30 ms. With the clamp one step further, a slow commit leaves exactly one step due, which isn't a burst. 03 §4.2 has been corrected.

**Tests** (`test_step_pacer.cpp`, with a fake wall clock):
- [x] At 1× with Δt = 20 ms and instant commits, steps are due every 20 ms of wall time over 10 s: 500 steps ± 1.
- [x] At 0.5×, due every 40 ms; at 10×, every 2 ms. At `max`, a step is due right after each commit.
- [x] A slow World (commits take 100 ms at 1×) gives one step per 100 ms. When commits become instant again, the next step is due 20 ms after the last commit, with no burst.
  *As implemented:* when commits become instant again, the step that waited goes out at once (it was due at the slow commit), and the one after it is due 20 ms after that step's commit. There's also a test where commits take 15 ms at Δt = 20 ms, which keeps one step per 20 ms.
- [x] A pause of 5 s followed by a resume doesn't advance `T` by 5 s.
- [x] A single step is due once while paused and doesn't change `T`'s clamp.
- [x] `next_due_wall_time` is exact at 1× and 0.25×.
- [x] 10× for a simulated hour: `T` never exceeds `t_{k_c+1}`, and there's no integer overflow.
  *As implemented:* `T` never exceeds the clamp, which is `t_{k_c+1}`, or `t_{k_c+2}` while a step is in flight. The test also crosses a 100-year gap in wall time with a step in flight, without overflow.

## 14.4 Effective speed and time anchor
03 §5, §5.1, §5.2, D-56.

- [x] `simulation/effective_speed.h`: `effective_speed` with `on_commit(k, wall_now)`, `on_pause()`, `on_resume()` and `value(scale)`:
  - The sample is `r = Δt / (wall_k − wall_{k−1})`, and the average is `ema += (r − ema) / 8`.
  - The first commit after start or resume only records its wall time.
  - Until there's a sample, the value is `s` (finite), or `Δt / round_trip` for `max`, given by the caller through `on_first_commit_round_trip`.
  - `value(s) = min(s, ema)` for a finite scale, and `ema` for `max`.

  *As implemented:*
  - **The scale at commit:** `on_commit(k, wall_now, scale)` also takes the scale, since the first sample starts the average at the scale's value: `s`, or `Δt / round_trip` for `max`. For `max` without a round trip, the first sample itself is the start. Before that, `value(max)` is 1.
  - **Steps between commits:** the sample is `(k − k_last) × Δt / (wall_k − wall_last)`, so a commit that skips steps still measures the right rate. A commit that isn't after the last one, or has no positive wall interval, only records.
  - **While paused:** commits (single steps) are neither sampled nor recorded. After `on_resume()`, the next commit only records its wall time.
  - **A new start:** `reset()` clears the average, the round trip and the recorded commit. `average()` gives the average itself once there's a sample.
- [x] `simulation/time_anchor.h` (the `time_anchor` struct is in `time.h`):
  - `anchor_on_commit(k, Δt, wall_now, s_effective) = { t_{k−1}, wall_now, s_effective }`
  - `anchor_hold(k, Δt, wall_now) = { t_k, wall_now, 0 }`, for pause, failure, single step, stop and end of data
  - resume keeps the current anchor (03 §5.2's table)
  - `render_time(anchor, wall_now, t_previous, t_current) → { t_render, alpha }`:
    - `t_render = clamp(t_base + (wall_now − wall_base) × rate, t_previous, t_current)`
    - `alpha = (t_render − t_previous) / (t_current − t_previous)`
    - `alpha = 1` when `t_current == t_previous` or `rate == 0`

  The renderer (task 11.5) calls `render_time`. It uses doubles freely, since it's presentation only.

  *As implemented:*
  - **Step 0:** `anchor_on_commit(0, …)` has no previous step, so `t_base` is `t_0`.
  - **Resume:** there's no function for it. The caller keeps the current anchor.
  - **`render_time`:** it returns `render_time_result { t_render, alpha }`. It clamps in double before converting to integer nanoseconds, so an infinite rate or a huge wall time can't overflow. A rate that is 0, negative or NaN shows `t_current` with `alpha = 1`, as does `t_current ≤ t_previous`. An infinite rate reaches `t_current` as soon as any wall time has passed. A wall time before `wall_base` stays at `t_previous`.

**Tests** (`test_effective_speed.cpp`, `test_time_anchor.cpp`):
- [x] At 1× with commits every 20 ms, `s_effective` converges to 1 within 1% after 40 commits. With commits every 40 ms, it converges to 0.5. It never exceeds `s` for a finite scale.
- [x] The interval spanning a pause isn't sampled: a 10 s pause doesn't drop the EMA.
- [x] `max` with commits every 5 ms at Δt = 20 ms converges to 4.
- [x] `render_time`:
  - halfway between commits at rate 1 gives `alpha = 0.5`
  - rate 0 gives `alpha = 1`, and the image shows `t_k`
  - a late commit saturates at 1 instead of extrapolating
  - resume holds at `t_k` until the next commit's anchor
  - the 03 §5.2 table, row by row: each event's anchor gives the "what you see" column

## 14.5 Pause on marker and the tick controller
03 §4.2, §4.4, §5.2, §5.3, 02 §7.2, §7.4.

- [x] `simulation/pause_on_marker.h`: `pause_set { kinds; model_event_names; }` over the marker kinds of 02 §6.8 (`contact_start`, `contact_end`, `left_drivable`, `entered_drivable`, `no_ground`, `host_fault`, `warning`, `sensor_degraded`, `sensor_no_data`, `privileged_use`, `model_event`, plus the Workbench's own `long_step`), with `from_strings` (the `pause_on` lists of `workbench.yaml` and the scenario's `visualization`, 04 §2.2; a scenario list replaces the configured one) and `matches(span<const marker>) → optional<marker>`, which returns the first matching marker in the order given. A `model_event` matches by name when names are listed, otherwise any. The marker type here is a small protocol-independent struct (kind, host id, name, step); task 12 maps `timeline_event` onto it. Faults always pause, whether listed or not (03 §5.3), so the controller handles them separately.

  *As implemented:*
  - **Model events by name:** a `pause_on` entry is a kind's name, or `model_event:<name>`, which lists the name and also adds `model_event`. 04 §2.2 doesn't give a syntax for names, so this one is new.
  - **The marker:** it also carries the timeline event's `message`, which the pause banner uses.
  - **The other functions:**
    - `pauses(marker)` checks one marker.
    - `resolve(configured, optional scenario)` gives the scenario's list when there is one, even an empty one.
    - `add` and `add_model_event` build a set in code.
  - **Errors:** an unknown kind, or `model_event:` with no name, fails with `invalid_configuration`, naming the entry.
- [x] `simulation/tick_controller.h` combines the clock (14.2), the pacer (14.3), the effective speed and the anchors (14.4) into the decisions of 03 §4.2's loop. It has no threads, network or scene.
  - **Inputs:**
    - `command(simulation_command_kind, wall_now)`: start (with the validation outcome), pause, resume, single step, stop, set scale, set pause set
    - `load_completed(ok, step_count)`: the coordinator reports it after the World's and every host's `load` (02 §7.2 rule 4)
    - `step_committed(k, wall_now, std::span<const marker> markers)`, `step_failed(reason, message, wall_now)` and `end_of_data(k, wall_now)`
    - `presentation_changed()`
    - `update(wall_now)`
  - **Outputs:** a small `tick_actions` value returned from each call:
    - `send_step { k, simulation_time_ns, delta_time_ns }`
    - `send_load` and `send_unload`
    - `publish_snapshot { anchor }` after a commit
    - `republish { anchor }`
    - `wake_at` (the next due wall time or republish time)
    - `state_changed`

  It never decides on its own to talk to the World except through these actions.

  *As implemented:* `simulation/tick_controller.h`.
  - **Commands:** one method per command instead of `command(kind, wall_now)`, since each carries different data:
    - `start(validation, delta_time, wall_now)` also validates the timestep.
    - `pause`, `resume`, `single_step`, `stop`, `set_scale(scale, wall_now)` and `set_pause_set(set)`.
    - **`retry(wall_now)`** is the *Retry* command of 02 §8, for a clock paused by a failure. It re-sends the failed step, and the clock runs again when that step commits. If the step already committed late, it runs again at once, without re-sending.
  - **Return values:** commands and reports return `result<tick_actions>`. A call the state doesn't accept returns a `logic_error` and changes nothing. `presentation_changed` and `update` can't fail.
  - **Failures:** `step_failed` takes a `step_failure_kind`. A `failure` can be retried. A `fault` (also a `host_fault` marker) leaves only stop or a new start, so `resume`, `single_step` and `retry` are refused after one.
  - **`tick_actions` fields:**
    - `send_step { step, simulation_time, delta_time }`
    - `publish_snapshot { step, anchor }`
    - `republish` (the anchor)
    - `send_load` and `send_unload`
    - `wake_at`
    - `state_changed` (the new state)
  - **When unload is sent:** after a failed load (or a failed step 0) and on stop, but not at the end of data. The World is then `ended`, and the next load restarts it.
- [x] Rules carried over from 03 and 02:
  - **One step in flight** (02 §7.2 rule 1): `send_step` only when the pacer is due and nothing is in flight.
  - **Step 0** is sent right after a successful load of the World and every host (02 §7.2 rule 4). The clock moves to `running` once step 0 commits.
  - **Pause on marker** (03 §5.3): at commit, when the step's markers match the pause set, the clock moves to `paused` with `pause_reason = marker` and `anchor_hold` at `t_k`, so step `k` is on screen. A `host_fault` marker always pauses.
  - `end_of_data` commits the last step, then stops the clock with the anchor held at `t_k` (02 §7.2 rule 6, 03 §3).
  - Failures pause with `anchor_hold` and a republish (03 §4.2: "on failure").
  - Pause, single step, resume and stop set their anchors and republish through the presentation path (03 §5.2).
  - **Presentation republish coalescing:** at most one republish per 16 ms (03 §4.4). A commit clears the dirty flag, since its publish includes the change.
  - `set_scale` takes effect at the next `update` without resetting `T`.

  *As implemented:*
  - **Pause:**
    - `pause` advances `T` to the pause time first, so the wall time up to the pause still counts.
    - A step that was in flight when the clock paused still commits, held at its `t_k`.
    - **Commits while paused:** a single step, a late commit or a step that was in flight at the pause is held at its `t_k`. These commits don't change the pause reason, since the clock has no transition for that.
  - **Resume** keeps the anchor and doesn't republish. Leaving paused also drops a single step still waiting in the pacer, through the pacer's new `cancel_single_step()`.
  - **Single step:**
    - A second `single_step` is refused while the first is still in flight.
    - A `single_step` requested while another step is in flight follows that step.
    - When a single step reaches the end of data, the clock stops through `stop()` (the note for 14.5 in 14.2).
  - **`set_scale`** advances `T` at the old scale first, then takes effect at once.
  - **Republishes:**
    - A pause, a failure or a stop republishes at once, and starts the 16 ms window.
    - A presentation change republishes at once when the window is over. Otherwise it waits, and `wake_at` is the end of the window.
  - **No step beyond the last:** the controller never sends step `step_count` or later.
- [x] `step_index` and `simulation_time` queries for the simulation bar: `k_c`, `t_{k_c}`, `step_count`, `s_effective`.

  *As implemented:* the queries are `committed_step()`, `committed_time()`, `step_count()` and `effective_speed()`. There are also `state()`, `pause_reason()`, `in_flight_step()`, `failed_step()`, `faulted()`, `scale()`, `delta_time()`, `anchor()`, `pauses()`, `clock()` and `pacer()`. `time_anchor` gained a defaulted `operator==`.

**Tests** (`test_pause_on_marker.cpp`, `test_tick_controller.cpp`, scripted scenarios with a fake wall clock and a fake World that answers through the inputs):
- [x] `pause_set`: each kind matches; model events by name and by kind only; a scenario list replaces the configured one; an unknown kind name is an error with the name.
- [x] **Pause on marker:** a commit whose markers match pauses with the anchor at `t_k`, and running again from step 0 with the same commits pauses at the same step. Markers that don't match change nothing.
- [x] **Start to end:** start, then a successful load and step 0 committed puts the clock in `running`. Steps follow at Δt. `end_of_data` at `step_count − 1` stops the clock with the anchor held.
- [x] **One in flight:** a slow commit never produces a second `send_step` (silent slowdown).
- [x] **Pause and resume** follow the 03 §5.2 anchors, and resume doesn't send a step until it's due.
- [x] **Single step** while paused sends exactly one step, and the anchor holds at the new `t_k`.
- [x] **Failure** pauses with a republish. `retry_succeeded` resumes, and a late commit of the in-flight step is accepted (02 §7).
- [x] **Presentation:** 50 changes within 16 ms give one `republish`, and a commit within the window gives none.
- [x] **Commands in the wrong state** (resume while running, start while loading) return errors and produce no actions.
- [x] **Determinism:** the sequence of `send_step` values (k, times) is identical across two runs with different wall-time jitter and the same commits. Only the timing of `send_step` changes.

## 14.6 Virtual clock facade
03 §2.

- [x] Reduce `virtual_clock_state` to what 03 §2 describes: `now()` returns the time of the current **committed** tick, set by `set_committed(simulation_duration)`. Remove the wall-clock advancing (`resume`, `pause`, `set_scale`, `update_from_real_time`), which conflicts with determinism (03 §6: no wall clock in simulation logic). `reset()` stays. The mutex becomes an atomic, since one writer (the simulation thread) and possible readers suffice.

  *As implemented:* `virtual_clock_state` is header-only now, so `lib/avis/virtual_clock_state.cpp` is gone.
  - **What's left:** `now()`, `set_committed(t)`, `reset(t = 0)` and a constructor taking a start time.
  - **What's removed:** `advance` and `set_time`, which `set_committed` replaces, as well as the wall-clock mode.
  - **Threading:** the time is an `atomic<int64_t>`, stored with release and loaded with acquire. The state can't be copied.
- [x] `basic_virtual_clock<tls_state_policy>` stays the `std::chrono`-compatible facade. Add `using simulation_now_clock = basic_virtual_clock<tls_state_policy>` in `simulation/time.h`. The tick controller's owner binds the state on the simulation thread. The Workbench's `simulator_clock.h` and its `static_state_policy` alias go (task 12.1 removes them).

  *As implemented:* `time.h` already has this alias from task 10.1, named `simulation_clock`, which is the name 03 §2 uses. So there's no second `simulation_now_clock` alias. `simulator_clock.h` is already gone. `static_state_policy` stays in `virtual_clock.h`, since 14 §2 refers to it as the binding pattern of the library runtime.
- [x] The iteration-1 Driver prototype that used the wall-clock mode is removed by task 13.14. Run `grep -rn "set_scale\|resume()\|pause()" apps` to check no other caller is left.

  *As implemented:* the grep finds only `render_debug_model::set_scale`, which is unrelated. Nothing outside `time.h` uses `virtual_clock_state`.

**Tests** (`test_virtual_clock.cpp`):
- [x] `now()` returns what `set_committed` set, and doesn't move with wall time (sleep 50 ms and check).
- [x] A state bound with `tls_state_policy` on one thread isn't visible on another.
- [x] `basic_virtual_clock::time_point` arithmetic works with `std::chrono` durations.

  *As implemented:* there's also a test where a reader thread sees the committed times in order while the simulation thread writes them. `simulation_clock` is checked with `std::chrono::is_clock_v`.

## 14.7 Seeded random streams
03 §6.

- [x] `simulation/random.h`:
  - `constexpr std::uint64_t splitmix64(std::uint64_t&)`
  - `constexpr std::uint64_t mix_seed(std::uint64_t seed, std::uint64_t value)`: SplitMix64 over the seed XOR a fixed odd multiple of the value
  - the seed derivations of 03 §6 and 02a §4.5, §6.3, each a named function so the World, the Driver Host and the Workbench can't drift apart:
    - `host_seed(scenario_seed, host_id) = mix_seed(scenario_seed, xxh3(host_id))`, with the **scenario's** host id (02 §5.4); the Workbench sends it in the host's `load` (02 §5.8)
    - `sensor_seed(host_seed, sensor_name) = mix_seed(host_seed, xxh3(sensor_name))`
    - `ideal_objects_seed(host_seed, step_index, request_index)`
  - `std::mt19937_64 make_engine(seed)` and a `pcg32` (the PCG-XSH-RR 64/32 reference algorithm, a small header implementation with a stream selector)

  *As implemented:*
  - **The mixing constant** is `0xD6E8FEB86659FD93`, not SplitMix64's own increment, so `mix_seed(s, v)` doesn't line up with the output after `s`. `mix_seed(0, 0)` is SplitMix64's first output for seed 0.
  - **`ideal_objects_seed`** is `mix_seed(mix_seed(host_seed, step), request_index)`, and is `constexpr`. The other two hash names, so they're in `random.cpp`, which keeps xxHash private to the library.
  - **`name_hash(name)`** is the XXH3-64 (seed 0) the derivations use, public so a tool can print it.
  - **`pcg32`** is a `std::uniform_random_bit_generator`, `constexpr` throughout, with `seed(state, stream)` and the reference unbiased `bounded(n)`. The default constructor uses the reference's default state and stream. The `<random>` distributions' results are implementation-defined, so the header says to use `bounded()` or the raw output where values must match across platforms.
- [x] A static analysis note in the header: never `std::random_device` in simulation logic (03 §6).

**Tests** (`test_simulation_random.cpp`):
- [x] `splitmix64` matches the reference outputs for seed 0 (the first five values from the published reference implementation).
- [x] `pcg32` matches its reference sequence for seed 42 and stream 54.
- [x] Different host ids, sensor names, steps and request indices with the same scenario seed produce different seeds. The same inputs produce identical seeds and sequences across runs and builds (golden values in the test).

  *As implemented:* the golden values cover `name_hash`, `host_seed`, `sensor_seed`, `mix_seed`, `ideal_objects_seed`, and the first output of `pcg32` and `make_engine` from a derived seed. `name_hash("")` is XXH3-64's published value for the empty input. There's also a test that `bounded` stays in range and hits every value.

## 14.8 Docs and cleanup
- [x] Update [03](../design/03-simulation-core.md) wherever the implementation differs:
  - the rational `time_scale`
  - `tick_controller` placed in the library rather than only in the Workbench's simulation thread (code placement table)
  - the reduced `virtual_clock_state`
  - the PRNG choice

  *As implemented:* 03's code placement has rows for the library's components and puts the simulation thread in `AVIS_WORKBENCH_SIMULATION`. §2 describes the reduced `virtual_clock_state`, §3 faults and *Retry*, §4.1–§4.2 the rational scales and `tick_controller`'s inputs and actions, §5.1 the round trip and commits while paused, §5.3 the `pause_on` syntax, and §6 the PRNG choice and the seed derivations. 04 §2.2's example names the `model_event:<name>` syntax.
- [x] Check task 12 Part B's tick-loop step against what was built: it wires `tick_controller`'s actions to the coordinator and the simulation thread.

  *As implemented:* 12.21 has a note mapping each command, report and action onto `tick_controller`'s methods. What the controller doesn't do is listed there too: binding the clock facade on the simulation thread and calling `set_committed` at each commit.
- [x] Add rows to the [README](README.md), and an **As implemented** section here.

  *As implemented:* the README's row for 14 names the rational scales and `pcg32`. Its three open points for 14 are marked resolved, and five rows record what 14 found and settled.
- [x] Run the `[simulation]` tests 20 times in random order, in Debug and ASan.

  *As implemented:* 78 test cases, 40 runs, all passed, with no AddressSanitizer reports.

## As implemented
Each step's differences from the plan are recorded in its own section, and 03 was updated to match in 14.8, so those notes are the history and 03 the reference. Across the steps:
- **Done:** 14.1–14.8.
- **The components** (`AVIS_LIB`, `avis::simulation`): the time helpers, `simulation_clock_state`, `step_pacer` with rational `time_scale`s, `effective_speed`, the anchors and `render_time`, `pause_set`, `tick_controller`, and the seeded random streams. The `virtual_clock_state` is reduced to the committed tick's time.
- **Found on the way:**
  - The silent-slowdown clamp of 03 §4.2 lost each step's round trip; it's now the next step not yet sent (14.3).
  - `pause_on` needed a syntax for model events by name: `model_event:<name>` (14.5).
  - Faults leave only stop or a new start, and *Retry* re-sends the failed step (14.5).
  - The pacer needed `cancel_single_step()`, since resume or stop dropped a single step only in the clock (14.5).
- **Tests:** the `[simulation]` tests (78 test cases) passed 20 random-order runs in Debug and in ASan, and the whole Debug suite passed (894 test cases) in 14.5. The Release run is left to you, as for the earlier tasks.
- **Open for later tasks:** the simulation thread's loop and the coordinator (12.21, Part B), the determinism check mode (tasks 19–21), the renderer's interpolation with `render_time` (11.5).

## Acceptance criteria
- Simulation time comes only from `k × Δt` in integer nanoseconds, and pacing uses integer ratio arithmetic.
- The clock state machine accepts exactly 03 §3's transitions.
- The pacer implements silent slowdown with no catch-up and one step in flight, and computes the next wake-up time.
- `s_effective` and the anchors match 03 §5.1–§5.2 row by row, and `render_time` never extrapolates.
- The tick controller produces 03 §4.2's actions from scripted inputs, and its step sequence doesn't depend on wall-time jitter.
- `virtual_clock_state` no longer reads wall time.
- All tests pass in Debug, Release and ASan.

## Open points
- **Where the tick logic lives.** 03's code placement puts the tick loop in `apps/workbench/simulation/simulation_thread.*`. This task puts the pure decision logic (`tick_controller`) in `AVIS_LIB` so it's testable without the Workbench, and leaves the loop (threads, queues, waits) in the Workbench. The alternative is putting the controller in task 12's `AVIS_WORKBENCH_SIMULATION` library. *Settled:* in `AVIS_LIB`; 03's code placement updated (14.8).
- **Rational scales.** 03 §4.2 asks for "integer arithmetic via ratio". A rational per listed scale does that exactly. A free-form scale from a slider would need a denominator such as 1000 (per-mille). Recommended: the fixed list of 12 §6, since the UI only offers those. *Settled in 14.3:* the fixed list; 03 §4.1–§4.2 updated (14.8).
- **`max` speed's first sample.** 03 §5.1 seeds the EMA with `Δt` over the first step's round-trip time at `max`. The round trip is measured by the coordinator (send to commit), so the tick controller takes it as an input. *Settled in 14.5:* the tick controller measures it itself, from its `send_step` to the commit, so the coordinator needn't report it; recorded in 03 §5.1 (14.8).
- **Removing `virtual_clock_state`'s wall-clock mode.** Its only user, the iteration-1 Driver prototype, is removed by task 13.14. A free-running clock for tools would be a separate type, not a mode of the simulation clock. *Settled in 14.6:* removed; recorded in 03 §2 (14.8).
- **PRNG choice per subsystem.** 03 §6 allows `std::mt19937_64` or PCG32. Recommended: PCG32 for the streams models and sensor noise use (small state, cheap to fork per object) and `mt19937_64` only where a standard engine is required by a library API. *Settled in 14.7:* both are in `simulation/random.h`; recorded in 03 §6 (14.8).
- **Where the pause set lives.** 03's code placement puts pause on marker in `apps/workbench/simulation/marker_pause.*`. This task puts the matching (`pause_set`) in `AVIS_LIB` next to the tick controller, since the controller acts on it, and leaves the marker mapping and the UI in the Workbench. The headless stepper (task 21) reuses it to stop at a marker. *Settled:* in `AVIS_LIB`; 03's code placement updated (14.8).
