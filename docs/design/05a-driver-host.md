# 05a — Driver Host Application

> The Driver Host runs **one driving model** and **owns the pose of its vehicle**. Per step the World asks it to advance its vehicle to `t_k` and then hands it the samples taken at `t_k`; the model moves its vehicle by its own motion code, perceives, plans and decides, and the host publishes what the model believes and draws straight to the Workbench. It replaces, with the World ([05](05-world.md)), the iteration-1 Driver. In the protocol it's a **host** ([02](02-communication.md), [02a](02a-world-host-protocol.md)). Sources: [`idea-driver-elaborated.md`](../idea-driver-elaborated.md) §2.3, §3.2, §7.4, §9.4, §10.4, §11; decisions D-205, D-211, D-214, D-217, D-227, D-240 ([99](99-decisions-and-open-questions.md)).

## Code placement

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| Driver Host application (service, step executor, World client) | `avis::driver_host` | `AVIS_DRIVER_HOST` | `apps/driver_host/` |
| Model interface, model context, registry | `avis::driver_host::model` | `AVIS_DRIVER_HOST` | `apps/driver_host/model/` |
| Model test fakes and the conformance suite | `avis::driver_host::model_testing` | `AVIS_TESTS` | `tests/driver_host/model_testing/` |
| Model library (motion helper, actuation-delay buffer, pure pursuit, PID) | `avis::driver_host::model_library` | `AVIS_DRIVER_HOST` | `apps/driver_host/model_library/` |
| Built-in models | `avis::driver_host::models::<name>` | `AVIS_DRIVER_HOST` | `apps/driver_host/models/<name>/` |
| Belief and debug publisher | `avis::driver_host` | `AVIS_DRIVER_HOST` | `apps/driver_host/belief_publisher.*` |
| Fault firewall (SEH thunk) | `avis::driver_host` | `AVIS_DRIVER_HOST` | `apps/driver_host/fault_firewall.*` |
| Command line, the configuration's common sections, crash handler, stop signal, hash file, logs and telemetry (shared with the World) | `avis::application` | `AVIS_APPLICATION` | `apps/shared/application/` |

The executable is `driver_host` (`avis_driver_host.exe`). There's no plug-in SDK, no DLL loading and no C ABI: models are C++ code compiled into the Driver Host (D-217).

## 1. Purpose

- **One host, one model, one vehicle** (D-227, D-239). A host setup names one model with its parameters ([04 §2.4](04-scenario-and-dataset.md#24-host-setup)); the model splits perception, planning and control internally as its author likes, shares stages with other models as C++ libraries, and shows each stage through debug layers.
- **The model owns the motion** (D-211). How a vehicle moves is an implementation detail of the model: a kinematic bicycle in its own code, a physics engine it links itself, a learned model, or a trajectory it follows exactly. Avis ships no physics engine and no vehicle-dynamics module; the host relays the state the model reports.
- **Iteration**: changing a model means rebuilding and restarting the Driver Host between runs; the World and the Workbench stay up, and the Workbench rebinds the host at the next load ([12 §13](12-workbench.md#13-local-processes)).
- It's headless, starts as a console application, and runs locally or on another machine. It needs no dataset and no world asset pack.

## 2. Model interface

```cpp
namespace avis::driver_host::model
{
    struct advance_input { std::uint64_t step_index; std::int64_t time_ns; std::int64_t delta_time_ns; };

    struct observation
    {
        std::uint64_t step_index; std::int64_t time_ns;
        std::span<const sensor_sample_view> samples;     // this step's samples; sample(name) finds one (02a §5)
        std::span<const contact> contacts;               // the vehicle's current contacts (02a §3.3)
        bool on_drivable;
    };

    class context                                        // handed to the model at creation, valid for the run
    {
    public:
        world_services&   world();                       // always available (§2.1, §5.2)
        privileged_world& privileged();                  // privileged requests, marked when used
        belief_writer& belief();                         // entities, transforms, properties, geometry (§6.1)
        debug_draw&    debug();                          // immediate-mode drawing, per layer (§6.2)
        signal_sink&   signals();                        // §6.3
        event_sink&    events();                         // §6.4
        spdlog::logger& log();                           // model.<name>

        std::uint64_t  seed() const;                     // SplitMix64(scenario seed, xxh3(host_id))
        std::int64_t   timestep_ns() const;
        std::uint32_t  actuation_delay_steps() const;    // from the host setup, default 0 (§5.3)
        const run_frame& frame() const;
        std::optional<std::string_view> route() const;  // the route the scenario assigned
        std::span<const sensor_info> sensors() const;    // effective subscriptions; empty before the first advance
        unsigned suggested_thread_count() const;
    };

    class driving_model
    {
    public:
        virtual ~driving_model() = default;
        virtual result<void>          reset(const vehicle_state& initial) = 0;        // at load (step 0's state)
        virtual result<vehicle_state> advance(const advance_input& input) = 0;        // phase 1: move over (t_{k−1}, t_k]
        virtual result<void>          observe(const observation& input) = 0;          // phase 2: perceive and decide
    };

    struct model_info
    {
        std::string_view name, version, description;
        std::string_view parameters_schema;              // YAML text (§4)
        std::unique_ptr<driving_model> (*create)(context& context, const parameter_node& parameters);
    };
}
```

- **`reset(initial)`** is called at load with the spawn's state. `advance` for step 0 returns that state unchanged.
- **`advance`** moves the vehicle by the model's own motion code over the interval and returns its state at `t_k` (pose, velocities, acceleration, speed, steering, discontinuity, [02a §3.2](02a-world-host-protocol.md#32-advance)). It may use the static world services (`ground`, the corridor mesh) and objects it got earlier, but never sees the others at `t_k` ([02a §6.1](02a-world-host-protocol.md#61-two-groups)).
- **`observe`** gets the samples at `t_k`, perceives, plans and decides for `(t_k, t_{k+1}]`, and publishes belief, debug drawing, signals and events. There's no required control command; a model may publish its commands as `control.*` signals.
- **Value types.** The types of the interface (`vehicle_state`, `contact`, `sensor_info`, `ideal_object`, …) are its own, in `avis::driver_host::model` (`model/types.h` and the headers of §2.1). The host converts them from and to the protocol, so models include no network header (checked by the build) and the protocol can change without touching models. Poses are in double precision; the host sends orientations in single precision. `run_frame` is `geo::run_frame`.
- **Sensors** are subscribed after `reset` ([02a §3.1](02a-world-host-protocol.md#31-load-sequence)), so `sensors()` is empty in the creation and in `reset`.
- **Samples** are views into the host's buffers, valid during the `observe` call only. Lidar positions are decoded whatever encoding they travelled in.
- The interface is internal C++: no ABI to keep stable, models share Avis's toolchain, flags and dependencies.

### 2.1 Narrow interfaces for models

`context` is a facade over small interfaces, and a model's parts take only the ones they use (interface segregation). Each is implemented by the host and by a fake in `model_testing` (dependency inversion), so a model is unit-tested without a World, a network or a Workbench:

| Interface | Members | Host implementation | Test implementation |
|---|---|---|---|
| `world_services` | `world_info`, `ground`, `ground_corridor`, `route` | `zenoh_world_client` | `fake_world` (a flat plane, a straight route, or the tiles of the synthetic test world, [13 §6](13-build-and-quality.md#6-testing-strategy)) |
| `privileged_world` | `world_geometry`, `tile`, `ideal_objects`; each may return `refused` | `zenoh_world_client`, behind the host setup's switches | `fake_world` with scripted objects |
| `belief_writer` | Entities, transforms, properties, geometry chunks | `belief_publisher` | `recording_belief_writer` |
| `debug_draw` | Immediate-mode drawing per layer, `enabled(layer)` | `belief_publisher` | `recording_belief_writer` |
| `signal_sink`, `event_sink` | `signal(name, value, unit)`, `event(name, message)` | `belief_publisher` | Recorders |

**World requests** return `result`s; their errors are of `error_domain::model` with a `request_error_kind` (`refused`, `not_found`, `invalid_request`, `failed`, `unreachable`), so a model can tell a switched-off request from a failure. `ground` gives an `optional` per point. `ground_corridor` gives the tiles' meshes with their placements, already fetched: a model without `privileged_world` has no `tile` call. Writing belief or drawing never fails at the call; a mistake (an unknown entity, the vehicle's pose, a bad index) makes the step a `host_fault` (§5.1).

`context::world()` returns the `world_services` part and `context::privileged()` the `privileged_world` part, so a model's use of privileged knowledge is visible in its code as well as on the timeline.

- **Substitutability**: every registered model honours the same contract: `advance` for step 0 returns the initial state, reported times equal `t_k`, no wall-clock reads, identical outputs for identical inputs and seed. A **model conformance suite** runs every registered model against `fake_world` twice with the same seed and checks the contract and bit-identical outputs; a model that fails it fails the tests.
  - *The runs:* on a flat plane with a straight route, on the same at another timestep and with an actuation delay, there with every privileged request refused (a model may then fail with an error, never with an exception), and on the synthetic test world. Each is run three times: as it is; at another speed of the wall clock, which must give the same states, requests, signals, events and published frames bit by bit; and with every debug layer the model knows enabled, which must give the same but for the frames. A report is checked as the host checks it, and the output goes through the host's own `belief_publisher`, so a mistake there fails the suite too.
  - *Wall-clock reads* can't be intercepted in model code; a model that uses one for its logic differs between the runs. A clock too coarse to change within the suite's waits (seconds) isn't found: reviews cover that.
- **Shared stages**: perception, planning and control parts that several models share are C++ libraries with their own interfaces, owned by the models' code, not by the host. The host defines no stage interfaces, so a model's internal structure can change without touching the host.
- **Composition**: `driver_host_root` creates the service, the step executor, the World client and the belief publisher, and the model through the registry; nothing else knows concrete types.

## 3. Model registry

A compile-time registry lists every built-in model:

```cpp
AVIS_REGISTER_MODEL(info);   // a constexpr model_info in the model's .cpp; collected by the registry at static init
```

The components are an object library, whose objects the linker keeps whether or not anything refers to them. `info` has to be `constexpr`, so it's there whatever the order of static initialisation.

The host's `describe` reports the registry as `models[] {name, version, description, parameters_schema}` ([02 §5.3](02-communication.md#53-host_describe)); the scenario editor uses it. Two models with the same name fail a unit test over the registry.

## 4. Parameter schemas

Each model describes its parameters with a YAML schema in a small subset; the same rules serve sensor-model parameters ([02a §4.2](02a-world-host-protocol.md#42-sensor-models), D-49):

```yaml
avis_parameters: 1
fields:
  target_speed: { type: number, default: 8.0, minimum: 0.0, maximum: 40.0, unit: m/s, description: "Cruise speed" }
  lookahead:    { type: number, default: 6.0, minimum: 1.0, unit: m, description: "Pure-pursuit look-ahead distance" }
  objects:      { type: enum, values: [ideal_objects, none], default: ideal_objects }
  pid:
    type: map
    fields:
      kp: { type: number, default: 0.5 }
      ki: { type: number, default: 0.05 }
  ignored_classes: { type: list, items: text, default: [] }
```

- **Types:** `number`, `integer`, `boolean`, `text`, `enum` (with `values`), `vector3`, `map` (nested `fields`), `list` (of one scalar type). **Attributes:** `default` (required for every non-map field), `minimum` / `maximum`, `unit`, `description`.
- **Validation at `load`**: wrong type, out of range or an unknown enum value → an **error** diagnostic with its path (`host.model.parameters.pid.kp`) and `invalid_parameters`; unknown keys → a **warning**, and the key is passed on untouched.
- **Defaults** fill missing fields; the model gets the merged YAML as a `parameter_node`, a read-only view with typed getters by dotted path (`parameters.number("pid.kp")`) that keeps yaml-cpp out of models. The block was validated against the model's own schema, so a getter that doesn't find its value is a mistake in the model: it throws `parameter_error`, which is reported like any exception of a model (§8). The Workbench gets it as `effective_parameters`.
- A malformed schema is a build-time test failure (every registered schema is parsed in a unit test).

## 5. Step execution

### 5.1 Calls
- All model calls happen on the **step executor** thread, in the order `reset` (load), then per step `advance`, `observe`.
- In `observe k` the host first waits until every lockstep sample range of the step has arrived ([02a §3.3](02a-world-host-protocol.md#33-observe)), then calls the model, then publishes the step's belief and debug stream, then replies with its range.
- The host validates every output before it leaves the process: finite numbers, a unit quaternion, `time == t_k`, and the discontinuity rule; belief geometry indices in range. A violation is a `host_fault` with a description. The report's check is the World's own (`check_vehicle_report` in `avis::network`), on the report as it's sent: a steering angle that's finite in double precision only is a violation. The model is called at step 0 too, and must return the initial state.
- **Samples.** A subscriber per sensor key, from the load on, stages samples by sequence; duplicates are dropped. They're decoded on parallel workers before the model is called, and the model gets them in the order of the host setup's sensors. A sensor without a range has no sample. These are a `host_fault`: a range of an unknown or repeated sensor, or of samples already taken; a frame that can't be read; a sample of another sensor, kind, step or time than it should be. So is a wait that the World's end, or 10 min without the samples, cuts short.
- **Output.** What the model writes belongs to the step whose `observe` comes next; `step_output` (the belief publisher, §6) turns it into the step's framed messages, which the executor publishes, and keeps until the next `advance` for a repeat. A faulted step publishes nothing.
- **Timings**: `advance`; `samples` (the wait and the decoding), `observe` and `publishing`.
- **Models must** not keep global mutable state, must not read the wall clock for logic, and must use the context's seed for randomness ([03 §6](03-simulation-core.md#6-determinism-rules)).
- **Parallel work** inside a model is its own business, under the iteration-1 rules: threads created at creation and joined at destruction, no work running after a call returns, results combined in a fixed order, sized by `suggested_thread_count`; threads a model creates are outside the fault firewall (§8).

### 5.2 World requests from a model
`context.world()` offers `world_info()`, `ground(points)`, `ground_corridor(polyline, width)` and `route(name, timed)`; `context.privileged()` offers `world_geometry(region, filter, lod)`, `tile(handle)` and `ideal_objects(request)` ([02a §6](02a-world-host-protocol.md#6-world-services-and-privileged-requests), [§7](02a-world-host-protocol.md#7-world-information-and-tiles)). Calls are synchronous on the step executor; the client numbers them per step (the request index), caches tile payloads across steps and runs (`tile_cache` in `driver_host.yaml`), and returns a refusal as an error when the host setup switched a privileged request off. A batched `ground` per step is the norm (D-226): one round trip, about 0.1 to 0.3 ms on one machine and 1 to 3 ms on a LAN.

- **Client.** There's one per run. The request index goes on from `advance` to `observe` of a step, and the load's requests are the first of step 0; `request_count` is each phase's. A tile fetch isn't counted: whether one happens depends on the cache, and the index seeds an answer's noise.
- **Errors.** A reply's `refused`, `not_found`, `invalid_request` and `failed` are the error of that kind, with the World's diagnostics as the message. No answer (the World is gone, or the host stops) is `unreachable`; an error reply, and an answer that doesn't decode or whose parts don't fit together, is `failed`.
- **Before the registration.** `create` and `reset` come before `register_vehicle` ([02a §3.1](02a-world-host-protocol.md#31-load-sequence)), so the World knows no privileged switches yet and declines a privileged request there as `invalid_request`. The world services work.
- **Tiles.** The client sends no `known_keys`: a model wants every tile's handle, and the mark of `world_geometry` (02a §6.1) must not depend on the cache. It fetches only keys that this run's World handed out, after checking that each names the handle's tile, hash and filter; a model that changes a handle's key gets `invalid_request`.
- **Tile cache.** A payload is cached by the stored tile's hash, the LOD and the filter, without the World's id, so it's valid for every World: decoded in memory (up to 512 MiB), and on disk as `<hash>-<lod>-<filter>.tile`, the frame behind its xxh3. Both evict the least recently used payload first; on disk, the file's time keeps the order across processes. A damaged file or one of another protocol version is fetched again, and a directory that can't be used is a warning. Several hosts may share a directory.

### 5.3 Actuation delay
Host compute takes zero simulated time in lockstep. An optional `actuation_delay` in the host setup, in whole steps (default 0), makes a decision taken in `observe` at `t_k` take effect in the model's motion from `t_{k+d}` (D-240). The model owns its motion, so the host only passes the delay in the context; the model applies it, typically with the library's `delayed<T>` buffer (§5.4). A delay other than 0 is shown in the host panel. Delays from real compute time are ruled out.

### 5.4 Model library
Small, optional helpers that models choose to use; none is a host stage:
- `kinematic_bicycle`: a kinematic bicycle integrator (no physics engine), with the wheel points for `ground` (D-211, option B as a helper).
- `delayed<T>`: a ring buffer of decisions for the actuation delay.
- `pure_pursuit`, `pid`, `route_follower` (projection onto a route polyline with arc length).
- `ground_cache`: holds the corridor ground mesh and applies the `ground` rule locally, for models that need many dependent samples within a step.

They're plain classes in `avis::driver_host::model_library`, over the model interface's types only:

- **`kinematic_bicycle`** moves along arcs of at most 5 ms with the steering at its rate limit; it stops at standstill unless `reverse` is set. `settle` puts it on the ground's answers: its height is the rear wheels', pitch and roll follow the axles' and sides' mean heights, a wheel without ground keeps its height. The heading is the bicycle's own, so the ground doesn't turn it. It reports the rear axle's velocity and the yaw rate; pitch and roll rates aren't reported. A kerb tilts it at once: there's no suspension.
- **`delayed<T>`** with `d` steps: a decision pushed in `observe k` is `current()` in `advance k+d+1`, the motion from `t_{k+d}`.
- **`pid`** limits its output and doesn't integrate past a limit. **`pure_pursuit`** is a function: vehicle pose, target point and wheelbase to a steering angle.
- **`route_follower`** measures horizontally, with 3D arc lengths. After the first projection it searches 5 m back to 20 m ahead of the last one, and among those the nearest segment within 90° of the vehicle's heading, so neither a U-turn's other leg nor a crossing catches it. After a jump the model resets it. Beyond the route's ends, `point_at` goes on straight.
  > **As implemented** (task 21.6): for routes that reverse, as a recorded three-point turn does. `route_follower::cusps()` gives the arc lengths where the route turns back by more than 120° between a segment and the next; they split it into legs, driven forwards and backwards in turn. `project()` takes a window, a leg's arc lengths, and whether the vehicle drives it backwards (it then prefers the segments that point against its heading). `bicycle_command::reverse_gear` lets the speed go below standstill and no further than it, so a positive acceleration brakes to standstill in reverse; the acceleration limits apply along the direction of travel.
- **`ground_cache`** answers like the World to within the weld's millimetre ([04a §3.5](04a-mesh-world.md)): the payloads aren't welded, so a point that meets no face is looked up again within 2 mm of one. `drivable` comes from the class table.

## 6. Debug drawing, signals and events

What a model believes and intends is published on the host's own scene stream ([02 §6](02-communication.md#6-scene-stream)), straight to the Workbench (D-216). Everything belongs to step `k` and is committed with it.

### 6.1 Belief
`belief_writer` creates and deletes entities (perceived objects, belief geometry, trajectories) under the host's id space ([02 §6.1](02-communication.md#61-common-types)), sets their transforms and properties, and writes geometry chunks. A host may add children and properties to its vehicle entity (the World's), but never sets its pose.

- **By difference.** The publisher keeps the model's entities as they should be, and a step's messages bring the Workbench from the last step's there: an entity created and removed within a step never appears, a pose set to what it is isn't published, and a subtree goes with one removal. `set_pose`, `set_extent` and the properties count by their last value of the step.
- **Published ids.** An entity gets its published id when it's created on the stream, which depends on the layers (§6.2), so the ids a model works with are its own. A published id is never reused, and a parent's is below its children's, so a message in id order has parents first.
- **Mistakes** are a `host_fault` of the next `observe`, which names the first one: an unknown entity or parent, the vehicle's pose, extent, removal or geometry, geometry on an entity that's neither `geometry` nor `route`, numbers that aren't finite, orientations that aren't unit quaternions, an empty property or signal name, and chunks the Workbench couldn't draw (indices out of range or on points, incomplete triangles or lines, other numbers of normals or colours than positions). So is a message over the stream's limit: a `geometry_update` holds about 8 MiB of chunks, and a larger chunk of a model's goes alone.

### 6.2 Named layers and immediate-mode drawing (D-214)
- Every entity and debug primitive belongs to a **layer** chosen by the model (`planner/candidates`, `perception/clusters`); the Workbench lists them as toggles per host ([12 §11.2](12-workbench.md#112-debug-layers)).
- `debug_draw` offers `line`, `polyline`, `points`, `box`, `arrow`, `text`, each with a layer, colour and size, **valid for one step**. The host turns them into `geometry_update` chunks on one geometry entity per layer, with `clear` each step.
- `debug().enabled(layer)` tells the model whether a layer is on ([02 §5.9](02-communication.md#59-layers)); drawing into a disabled layer is a no-op. Disabled layers cost nothing on the wire, and nothing a model computes for its decisions may depend on them.
- **Turning a layer off** removes its entities, with their subtrees, and the drawing's entity from the stream; turning it on creates them as they are by then, with their properties and geometry, under new published ids. Layer names are compared whole.
- **Drawing** is a root entity per layer, named after it, created when something is drawn. Primitives are batched: lines by width and alpha, points by size and alpha, with vertex colours; texts by colour. Boxes are wireframes, arrows a shaft and a four-barbed head. A step that draws nothing clears the last one's drawing, then nothing is published.
- **Mistakes in drawing** (numbers that aren't finite in single precision) are faults too, in enabled layers only: drawing into a disabled one isn't looked at. Mistakes in belief are found whatever the layers.
- **Known layers** are those the model has created an entity in, drawn into or asked about, in the run. An empty name is no layer.

### 6.3 Signals
`signals().signal(name, value, unit)` sets a numeric property on the vehicle entity (`planner.cost`, `control.lateral_error`), which the Workbench plots over time ([02 §6.5](02-communication.md#65-entity_properties)). Numeric properties of any entity are published in every step that sets them, so a constant signal has a value per step; other properties only when they change.

### 6.4 Events
`events().event(name, message)` publishes a `model_event` timeline marker ([02 §6.8](02-communication.md#68-timeline_event)); the developer can make chosen events pause the run ([03 §5.3](03-simulation-core.md#53-pause-on-marker)).

## 7. Example models

Built in like any model, and written against the debug API so they double as examples of it:

| Model | What it does |
|---|---|
| `example_lane_follower` | The reference model. Follows the assigned route with pure pursuit and a speed PID, slows down for objects in its path corridor from `ideal_objects` (or none), drives a `kinematic_bicycle` with a batched `ground` per step, and draws its corridor, look-ahead point and candidates. |
| `example_constant_speed` | Holds its heading at a constant speed on the ground: the smallest complete model. |
| `recorded_trajectory` | Reports the recording's poses exactly, from the timed `recorded_drive` route ([02a §6.2](02a-world-host-protocol.md#62-world-services)), so the World may serve recorded frames (`recorded_frames`, [05 §8.4](05-world.md#84-recorded_frames)); for checking the world, the sensor models and a perception stage on real data. |

- **`example_lane_follower`** has §4's example schema, and the vehicle of `compact_car_contact.glb`. A model isn't told its setup's contact mesh, so with another one its gaps are off.
  - *Steering:* pure pursuit to the route's point `lookahead` ahead of the vehicle's projection.
  - *Speed:* the candidates are 17 speeds from `target_speed` to 0. A speed needs the distance to hold it for 1 s and then brake at 2 m/s²; the route's end and each object in the corridor leave so much distance, with 3 m kept to an object. The cost is how much slower than the target it is, and 100 for every metre that's missing. The PID controls to the cheapest one. While an obstacle limits the speed, the command is at least the deceleration that uses up the gap: the PID sees only the speed's error and would come too late.
  - *Objects* count when their box reaches into the corridor (half the vehicle's width, 0.88 m, plus `corridor_margin`, by default 0.2 m, to each side of the route; one that reaches only into the margin slows it to 2 m/s instead, as it passes) and isn't behind the vehicle or 3 m above or below the route. An oncoming one counts as standing. A refused `ideal_objects` is a `host_fault`, not blind driving: `objects: none` asks for that. A class in `ignored_classes` that the world doesn't have fails the load.
  - *Shown:* layers `planner/corridor`, `planner/lookahead`, `planner/candidates` (a line per candidate as long as it needs: white the chosen one, green the ones that fit); signals `control.steering`, `control.speed_error`, `planner.cost`; the event `brakes_for_object`, once per object it brakes for.
  - The default gains overshoot: from standstill to 8 m/s by about 0.7 m/s, which takes tens of seconds to go.
  - > **As implemented** (task 21.6): the margin was a fixed 0.4 m. On the KITTI-360 drive that stopped the lane follower for good behind parked cars that the recording car had passed: six of them reach 1.18–1.26 m from the route, since KITTI-360's car boxes are 1.9–2.5 m wide. `corridor_margin` now sets it, 0.2 m by default.
  - > **As implemented** (task 21.6), for the drive's three-point turn:
    - *Legs:* it drives the route leg by leg (`route_follower::cusps`), projecting itself within the leg. A leg's end is like the route's end: it stops there. Standing within 1 m of a cusp, it takes the next leg, the other way: in reverse, at 2 m/s at most, with 0.7 m from the rear axle to its back in place of 3.5 m to the bumper. It first steers standing, until its steering is within 0.05 rad of what pure pursuit asks for, or its full lock. Its look-ahead, corridor and objects stop at the leg's end; pure pursuit's target goes on along the leg's last segment.
    - *Look-ahead:* `lookahead` is the most; slower, it's 0.75 s of driving, but at least 2.5 m. With 6 m at 3 to 5 m/s it cut the turn's corners by 0.6 m into parked cars.
    - *Margin:* an object that reaches only into the corridor's margin no longer stops it; it passes at 2 m/s. Car 316 after the turn is 0.91 m from the route, 3 cm from the compact car's side.
    - *A fix:* while an obstacle limited the speed, the command was always at least the deceleration that uses up the gap, even when slower than the planned speed; from standstill short of an obstacle it never drove off. That now holds only while it's faster than the planned speed.
- **`example_constant_speed`** steers straight from the start, whatever the spawn's steering angle. Its parameter is `speed` (8 m/s).
- **`recorded_trajectory`** has no parameters and always uses `recorded_drive`, whatever route the scenario assigned; without recorded poses its load fails. Step 0 is the spawn, as the contract demands, so a spawn that isn't the recorded pose (1 mm, 1 mrad) makes step 1 a discontinuity, where the recording begins. It interpolates like the World (position linear, rotation by slerp). Velocities are the poses' differences over the step, the acceleration theirs, and the steering angle is 0. Outside the recording it stands at its first or last pose.

## 8. Fault isolation

| Fault | Handling |
|---|---|
| A model call returns an error | `host_fault` with the message; the instance stays usable after a reload |
| Invalid output | `host_fault` with the violation (§5.1) |
| A C++ exception escapes a model call | Caught by the firewall → `host_fault` with the exception text; the instance is destroyed and recreated at the next load |
| SEH exception (access violation, divide by zero) | Every model call runs inside a `__try/__except` thunk (a separate translation unit) → `host_fault` with the exception code; the instance is **abandoned**: never called again, its memory leaked deliberately; a reload creates a fresh instance |
| A model hangs | The service thread keeps sending `host_status`, so nobody pauses: the Workbench shows *"Waiting for host-a: observe, 95 s"*, and the user can press *Stop*. A watchdog writes a minidump once a call has run for `watchdog.hang_dump_after` (default 60 s); off in debug mode. |
| Stack overflow, heap corruption, a fault on a thread the model created | Process dies → liveliness lost → the run pauses. An unhandled-exception filter writes a minidump first. |

A crash takes the Driver Host down, never the World or the Workbench.

- **Which calls.** The model's creation, `reset`, `advance`, `observe` and destruction, all through one `model_instance`. A fault in the load is `load_failed`. One in the destructor has no step to report it and is logged.
- **Destroyed at once.** After a C++ exception the instance is destroyed before the reply, and after either kind nothing calls it again: the calls there would be fail without one.
- **What's abandoned** is the instance with its context and World client, since threads of its own may still use them. The run's subscribers and publishers aren't: they go with the run.
- **SEH destructors.** A structured exception runs no destructors on its way out, so locks held in the model's frames stay held. A bad pointer handed to the host's interfaces faults in the host's code and counts as the model's fault; the host reads what a model hands it before it takes its own locks. The belief written so far is dropped with the next load.
- **The message** has the exception's name and code, an access violation's address, and where it happened as module and offset: *"access violation (0xC0000005) reading 0x0 at avis_driver_host.exe+0x1a2b"*. Any code counts, except a stack overflow and a heap corruption. `std::abort`, a failed assertion and a throwing destructor end the process too.
- **The watchdog** has its own thread, so a dump doesn't hold up the heartbeat's timing more than the moment in which the process stands still. It writes one dump per call, `driver_host_hang_<yyyymmdd>_<hhmmss>_<pid>.dmp` next to the log, with a warning that names the model and the call. A World request counts as part of the call that waits for it; the wait for samples doesn't.

> **As implemented** (task 21.4): with the CMake option `AVIS_BUILD_TEST_MODELS` (ON), the host also registers the fault test models from `tests/driver_host/test_models/fault_test_models.cpp`: `test_throws`, `test_returns_error`, `test_null_dereference`, `test_nan_pose`, `test_wrong_time` and `test_sleeps`. Each stays parked at its spawn and fails once, at the step `at_step` (default 10), in the call `phase` (`advance` or `observe`; the NaN pose and the wrong time are advance's). `test_sleeps` doesn't fail: it sleeps `duration` seconds, and with `freeze_process: true` it suspends every other thread of the host meanwhile, as a breakpoint does (§9). The conformance suite leaves them out. `system_model_faults` runs each through the stepper and finds the fault at its step in both the World's log and the stepper's result. The messages are, for example, *"the model 'test_null_dereference' failed in observe: access violation (0xC0000005) writing 0x0 at avis_driver_host.exe+0x32b080"*. After that fault a second run creates a fresh instance and reaches the fault again.

## 9. Debug mode

Model authors debug inside the Driver Host, for example at a breakpoint in `observe`. A breakpoint freezes the whole process, Zenoh's threads included, so debugging gets an explicit mode:

- **Enabling it**: `--debug`, `debug: { enabled: true }` in `driver_host.yaml`, or starting under a debugger (`IsDebuggerPresent()` at startup).
- **Effects**: Zenoh is opened with a long lease (`debug.zenoh_lease`, default 1 h); the hang watchdog is off; `describe` reports `debug_mode {enabled, lease_ms}`; the host logs a warning at startup.
- **Effects elsewhere**: the Workbench passes the flag to the World, and neither times out on this host's silence ([02 §8.1](02-communication.md#81-with-a-process-in-debug-mode)).
- **Attach after startup** doesn't change the lease; start with `--debug` when planning to debug.
- **Determinism** is unaffected: debug mode changes only wall-clock limits.

> **As implemented** (task 21.4): debug mode also makes the host patient with the World's and the Workbench's tokens. When it thaws from a breakpoint, its Zenoh drops their links (their leases have run out on its side) and makes them again a moment later, so a token that goes is given 30 s (`host_service_options::debug_peer_grace`) to come back before the host unloads or unbinds ([02 §8.1](02-communication.md#81-with-a-process-in-debug-mode)).

## 10. Configuration and CLI

```
avis_driver_host.exe [--configuration driver_host.yaml] [--host-id <id>]
                     [--log-level trace|debug|info|warn|error] [--record-hashes <file>]
                     [--debug]
```

`driver_host.yaml` ([01 §7](01-system-architecture.md#7-configuration)): `host_id`, Zenoh (including `shared_memory`), runtime, logging, `debug`, `watchdog`, `tile_cache: { path, size_limit }`. On startup the host loads its configuration, initialises `avis::runtime`, opens Zenoh with scouting replies enabled, declares its liveliness token and the `describe` and `connect` queryables, and waits `unbound`. It needs no dataset or asset root.

> **As implemented** (task 21.3): in builds with the CMake option `AVIS_BUILD_TEST_MODELS` (ON by default), `driver_host.yaml` also accepts `testing: { observe_delay: <duration> }`. With it, the step executor sleeps that long before each observe: a deliberately slow host for the determinism tests ([13 §6](13-build-and-quality.md#6-testing-strategy)). Without the option the key is unknown, like any other.

- The file is only read, so it's strict like `world.yaml`: an unknown key is an error with its key path, except under `runtime` and `logging`. Where it's silent, the host's defaults are 01 §7's example, with console output on. Relative paths (`tile_cache.path`, `logging.file`) are relative to the file's directory.
- Without `--configuration`, a missing `driver_host.yaml` next to the executable means the defaults, with a warning. `--log-level` sets every logger's level.
- The host stops on Ctrl+C, Ctrl+Break, closing the console, logoff, shutdown, or the event `Local\avis_driver_host_stop_<pid>` (for the Workbench's local processes, [12 §13](12-workbench.md#13-local-processes)). It exits with 0 after a requested stop, 1 for a startup error and 2 for a command-line error. The minidumps of §8 go next to the log.

### 10.1 Threads

| Thread | Role |
|---|---|
| Main | Startup and shutdown |
| Zenoh threads | Receive queries and samples |
| Service thread (pool, long-running) | State machine, every query of the Workbench and the World ([02a §3.6](02a-world-host-protocol.md#36-host-state-machine)), `host_status` heartbeat |
| Step executor (pool, long-running) | All model calls (a model's creation and destruction too), World requests, belief publishing |
| Watchdog (pool, long-running; not in debug mode) | Dumps a model call that hangs (§8) |
| Diagnostics (pool, long-running) | Publishes the logs and the telemetry (§11) |
| Parallel workers (runtime's pool) | Sample decoding (QOI), belief serialisation |
| Model threads (optional, owned by the model) | §5.1 |

`driver_host_root` creates the session, the watchdog, the step executor, the diagnostics publisher and the service, and is the only place that knows their types. `host_service` holds the state machine, the binding and the cached replies, and no run logic: it asks a `run_executor` (`run_executor.h`) to load, advance, observe, replay (re-publish) and unload, one at a time, each with a completion. It stops in the reverse order: the service first, so the host disappears, then the diagnostics, then the executor with its model, then the session.

## 11. Hashes, logs and telemetry

**`--record-hashes <file>`** writes an xxh3 per item in [05 §13](05-world.md#13-determinism)'s form: `run`, `step`, `kind`, `name`, `sequence`, `hash`. A file that can't be created ends the process at startup. A step's lines are, in this order:

| `kind` | `name` | `sequence` | What's hashed |
|---|---|---|---|
| `reply` | `advance` | The step | The `advance` reply without its `timings` (A-94) |
| `sample` | The sensor, in the setup's order, then by sequence | The sample's | What the World delivered, hashed as the World hashes it, so a sample's line has the same hash in both files |
| `stream` | The channel, in stream order | The stream's | The frame |
| `reply` | `observe` | The step | The `observe` reply without its `timings` |

So the first line that differs tells a model that diverged from one that was given other samples. Repeats record nothing, and neither does a phase that the host's own end interrupts. A faulted phase has its reply, with its message: one that names an address, or a World that was lost, may differ between runs. The file is flushed after each phase. World requests are in the World's file.

While the host is bound it forwards its **logs** and its **telemetry** to the Workbench on its session keys, under the scenario's id, with the World's publisher and rules ([05 §14](05-world.md#14-logs-and-telemetry)). A record logged while a phase runs (its repeat included) carries the step; the load's, and what a model's own threads log between the phases, carry none. `model.<name>` is the model's logger. The telemetry, once per second:

| Counters | |
|---|---|
| `process.private_bytes`, `process.working_set_bytes` | The process's memory. A host runs one model, so this is the per-model memory of [02 §5.12](02-communication.md#512-log-record-and-telemetry-pubsub-best-effort), with the host's own in it; the heap doesn't tell the two apart. |
| `tile_cache.memory_bytes`, `tile_cache.disk_bytes`, `tile_cache.fetches` | The cache's meshes in memory and its files (§5.2); payloads asked of a World since the process started |
| `run.steps`, `run.requests`, `run.stream_messages`, `run.stream_bytes` | The run's observed steps, its counted World requests, and its scene stream without repeats; from 0 at each load |
| `timings.advance_us`, `timings.samples_us`, `timings.observe_us`, `timings.publishing_us` | The run's cumulative phase timings, as in its replies |
