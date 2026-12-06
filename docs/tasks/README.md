# Implementation tasks

These documents break the designs in [`docs/design`](../design) into ordered, reviewable implementation steps. Tasks 0–12 Part A built the library, the renderer and the local Workbench against design iteration 1. **Design iteration 2** (the World, the Driver Host and the mesh world) is built in **milestones** ([00 §3](../design/00-overview.md#3-scope-of-iteration-2), D-228): tasks 12 Part B to 21 deliver milestone 1, and tasks 22–25 one later milestone each (see [Milestones](#milestones)).

They cover:

- [06 — Thread Pool](../design/06-thread-pool.md)
- [15 — Parallel Scheduler](../design/15-parallel-scheduler.md)
- [14 — Library Runtime](../design/14-library-runtime.md)
- [07 — IO Layer](../design/07-io-layer.md)
- [09 — RHI](../design/09-rhi.md) and [19 — RHI Ray Tracing](../design/19-rhi-ray-tracing.md)
- [17 — Graphics layer: frames and transfers](../design/17-graphics-frames-and-transfers.md)
- [18 — Graphics layer: shaders and pipelines](../design/18-graphics-shaders-and-pipelines.md)
- [10 — Render Graph](../design/10-render-graph.md)
- [08 — Scene Management](../design/08-scene-management.md)
- [11 — Scene Renderer](../design/11-renderer.md), with the shader manifest parser of [12 §10](../design/12-workbench.md#10-shader-loading) (designed as 12a, folded into 12 and 11 by task 11.23)
- [12 — Workbench Application](../design/12-workbench.md)
- [02 — Communication & Lockstep](../design/02-communication.md) and [02a — World–Host Protocol](../design/02a-world-host-protocol.md)
- [03 — Simulation Core](../design/03-simulation-core.md)
- [04 — Run Files & Recordings](../design/04-scenario-and-dataset.md), [04a — The Mesh World](../design/04a-mesh-world.md) and [04b — World Conversion](../design/04b-world-conversion.md)
- [05 — World Application](../design/05-world.md) and [05a — Driver Host Application](../design/05a-driver-host.md)

plus integrating the vendored external libraries (spdlog, yaml-cpp, fastgltf, simdjson, xxHash, zenoh) and the parts of [01 §6](../design/01-system-architecture.md#6-error-handling-policy) and [13](../design/13-build-and-quality.md) these depend on.

| # | Document | Delivers | Depends on |
|---|---|---|---|
| 0 | [00-external-dependencies.md](00-external-dependencies.md) | spdlog 1.17.0, yaml-cpp 0.9.0, fastgltf 0.9.1 and simdjson 4.6.11 built and linked, `external/README.md` | — |
| 1 | [01-foundations.md](01-foundations.md) | `avis::error` / `avis::result<T>`, `avis::log`, test helpers | 0 |
| 2 | [02-thread-pool.md](02-thread-pool.md) | `avis::threading::thread_pool`, `thread_handle` | 1 |
| 3 | [03-parallel-scheduler.md](03-parallel-scheduler.md) | `avis::threading::parallel_backend` behind `stdexec::get_parallel_scheduler()`, `into_internal_error`, `sync_wait`; removes the earlier task system | 1 |
| 4 | [04-library-runtime.md](04-library-runtime.md) | Pool-hosted `avis::io::io_context`, `avis::runtime`, YAML runtime configuration | 0, 1, 2, 3 |
| 5 | [05-io-layer.md](05-io-layer.md) | `avis::sender_of`, `avis::io::async_file`, `read_file`/`write_file`, `mapped_file`, IO errors, `sync_wait_result`, cancel-then-drain IO shutdown | 1, 3, 4 |
| 6 | [06-rhi.md](06-rhi.md) | `avis::rhi`: device creation and capability gate, subsystem views, resources and placed memory, bindless descriptors, root signatures and pipelines, queues, GPU waits through `poll_completions`, deferred release, transient objects, command lists and recorders, sharing; replaces the old RHI classes | 1, 3, 5 |
| 7 | [07-graphics-frames-and-transfers.md](07-graphics-frames-and-transfers.md) | `avis::graphics`: error domain, `frame_scheduler` and `frame_token`, `gpu_profiler`, `upload_queue`, `readback_queue`, `gpu_completion_thread` | 2, 6 |
| 8 | [08-graphics-shaders-and-pipelines.md](08-graphics-shaders-and-pipelines.md) | xxHash, `shader_library`, `load_shader_library`, `binding_layout`, `root_signature_registry`, `pipeline_cache`, `avis_add_shaders` | 5, 6, 7.1 |
| 9 | [09-render-graph.md](09-render-graph.md) | `linear_arena`, `render_graph` (build, compile, execute), `resource_bag`, pass contexts, `transient_resource_pool`; replaces the render pass prototype and brings `scene_renderer` back | 6, 7 (8 for the GPU tests' helpers) |
| 10 | [10-scene-management.md](10-scene-management.md) | `avis::simulation` time types, `avis::scene`: types and bounds, `scene_graph`, mesh data and `mesh_builder`, `asset_cache`, glTF import, components, reflection, `scene`, snapshots and `snapshot_buffer`, label formatting, trails, world bounds, statistics; replaces the scene prototype, and the Workbench uses it with an IO-backed asset cache | 1, 3, 5, 8.1 |
| 11 | [11-renderer.md](11-renderer.md) | `AVIS_WORKBENCH_RENDERING`: render settings, the shader manifest parser (format 2), residency, extraction, sort keys, draw lists, pipeline variants, every pass of 11 §2.3, picking, debug blit, screenshots; tested headless | 6, 7, 8, 9, 10 |
| 12 | [12-workbench.md](12-workbench.md) | Part A: configuration, device setup and completions, the shared frame ring and Qt blit, the frame loop, the simulation thread's presentation path with a demo scene, the scene representation, camera, picking, panels, screenshots, errors. **Part B (milestone 1):** scene stream per source, discovery and binding of a World and hosts, lockstep coordinator, lidar and `ideal_objects` observer, tick loop with pause on marker, run history (timeline, plots, logs), debug layers, world tiles and tile cache, run editor, World and host panels, local processes, lidar capture and sensor check | A: 6, 7, 9, 10, 11. B: 13, 14, 15, 16 |
| 13 | [13-network.md](13-network.md) | zenoh-c / zenoh-cpp vendored, `avis::network` (sessions, pub/sub with shared-memory buffers, liveliness, queryables, query and scout senders), the shared-memory spike, serializer and framing with message classes, key expressions, QOI, the three catalogues (Workbench ↔ World, Workbench ↔ host, World ↔ host with sensor payloads), a fake World and a fake host; removes `apps/driver/` | 1, 3, 4, 5, 8.1, 10.1 |
| 14 | [14-simulation-core.md](14-simulation-core.md) | The clock state machine, step pacer with silent slowdown and rational time scales, effective speed, time anchors and `render_time`, pause on marker (`pause_set`), `tick_controller`, the committed-tick clock facade, the seed derivations of 03 §6 and `pcg32` | 1, 8.1, 10.1 |
| 15 | [15-scenario.md](15-scenario.md) | Run files: scenario v2, world setup, host setup; YAML load and canonical save with diagnostics, hashes and changed files, local, catalogue and parameter-schema validation, `run_document`, the mapping onto the World's and hosts' `load`, the example run and vehicle | 0, 1, 5, 8.1, 14.1, 14.5 (13 for 15.9) |
| 16 | [16-geo-and-world-assets.md](16-geo-and-world-assets.md) | `avis::geo` (frames, datum, quadtree, anchors), the class table, the glTF extension hook and `AVIS_face_attributes`, the world asset pack reader (manifest, index, tiles in the run frame, payloads, actors, routes), the sequence-pack readers (`avis::dataset`); removes H3. The synthetic-world test (16.9) waits for 18.9 | 1, 5, 8.1, 10 (18.1, 18.2, 18.9 for test data) |
| 17 | [17-rhi-ray-tracing.md](17-rhi-ray-tracing.md) | DXR 1.1 as an optional capability, the `ray_tracing` view, BLAS/TLAS builds, compaction and barriers, inline ray queries, acceleration structures in the render graph, repeatability. 17.6 runs on the two-tile test pack until 18.9, which now exists | 6, 8, 9 (16.6, 18.9 for 17.6) |
| 18 | [18-world-builder.md](18-world-builder.md) | R0–R1: `tools/world-builder` with `avis_world.geo` and the golden vectors, sequence pack v3 blobs and lidar channels, the `kitti360` adapter and rig, stage modes and the plan step, provided trajectory, removal and actors, TSDF tiles with welded borders and filled road holes, classes, reflectivity, LODs, the pack writer, deterministic builds, the synthetic test world, the first KITTI-360 world | Python only (16 fixes the binary layouts) |
| 18a | [18a-world-builder-speed.md](18a-world-builder-speed.md) | Build speed: benchmark worlds, timings and checkpoints in the build, profiles and a findings table, then hash-neutral fixes (the pool and data movement, carving on the pool, the surface's serial part, LOD cells scheduled by dependency, pack writing) and approved output-changing ones; target under 20 min for the first world | 18 |
| 19 | [19-world.md](19-world.md) | The World: service and state machine, world store with the active set, CPU two-level BVH and the `ground` rule, load / `register_vehicle` / `subscribe`, actors and routes, host coordinator, step executor, contacts and the drivable area, sensor models (`ideal_gnss_imu`, GPU `raycast_mesh`, `recorded_frames`), sample publishing, world services, privileged requests and `ideal_objects`, `capture`, `asset`, scene publisher, faults and `--record-hashes` | 7, 8, 13, 14, 15, 16, 17, 18.9 |
| 20 | [20-driver-host.md](20-driver-host.md) | The Driver Host: service and state machine, model interface and registry, load, World client and tile cache, step executor with phase caches, belief publisher, fault firewall and watchdog, model library, `model_testing` and the conformance suite, `example_lane_follower`, `example_constant_speed`, `recorded_trajectory`, `--record-hashes` | 13, 14, 15, 16 |
| 21 | [21-stepper-and-milestone-1.md](21-stepper-and-milestone-1.md) | The headless stepper, `avis-hashdiff`, cross-process determinism, fault, debug-mode and lost-process tests, the shared-memory decision, the milestone-1 run in the Workbench and the milestone review | 12 B, 15, 18, 19, 20 |
| 22 | [22-milestone-2-cameras.md](22-milestone-2-cameras.md) | **Milestone 2:** KTX2 and `AVIS_texture_ktx2`, BC uploads, textured tiles from the world builder, renderer sensor views with the deterministic profile, the far ring and `rasterized_camera`, camera encodings and image codecs, camera samples for models, textured tiles in the Workbench, camera panels and checks | Milestone 1 |
| 23 | [23-milestone-3-compute-path.md](23-milestone-3-compute-path.md) | **Milestone 3:** `kitti360_raw` and `raw_files`, the compute path T1–T5 (odometry and pose graph, deskew, removal without boxes, classes, textures and camera time sync), degraded variants, references in the Workbench | 22 |
| 24 | [24-milestone-4-dynamic-actors.md](24-milestone-4-dynamic-actors.md) | **Milestone 4:** actors from tracked detections of removed objects, without annotated boxes | 23 |
| 25 | [25-milestone-5-fusion.md](25-milestone-5-fusion.md) | **Milestone 5:** cross-drive registration, fusion per anchor cell, the change rule, cell versions | 23 (24 for per-drive actors) |

```mermaid
flowchart LR
    ext[0. External libraries<br/>spdlog, yaml-cpp, fastgltf, simdjson] --> f[1. Foundations<br/>error, log]
    f --> tp[2. Thread pool]
    f --> ps[3. Parallel scheduler backend]
    tp --> io[4a. io_context on the pool]
    ps --> rt[4b. avis::runtime]
    io --> rt
    ext --> rt
    rt --> iol[5. IO layer<br/>async_file, read/write_file, mapped_file]
    iol --> rhi[6. RHI<br/>device, views, resources,<br/>command lists, GPU waits]
    ps --> rhi
    rhi --> fr[7. Graphics: frames, transfers,<br/>profiler, completion thread]
    tp --> fr
    rhi --> sh[8. Graphics: shaders,<br/>root signatures, pipeline cache]
    iol --> sh
    fr --> rg[9. Render graph]
    sh -.-> rg
    iol --> sc[10. Scene management<br/>scene graph, assets, glTF,<br/>components, snapshots]
    ps --> sc
    rg --> rr[11. Scene renderer<br/>residency, draw lists,<br/>passes, picking, screenshots]
    sh --> rr
    sc --> rr
    rr --> vza[12 A. Workbench, local]
    subgraph m1[Milestone 1: the first end-to-end run]
        net[13. Network, catalogues,<br/>fake World and host]
        simc[14. Simulation core<br/>clock, pause on marker]
        scn[15. Run files]
        geo[16. Geo, world assets,<br/>dataset readers]
        rt2[17. RHI ray tracing]
        wb[18. World builder<br/>R0, R1, synthetic world]
        world[19. World]
        host[20. Driver Host]
        vzb[12 B. Workbench,<br/>World and hosts]
        e2e[21. Stepper,<br/>milestone-1 run]
        net -.-> scn
        simc --> scn
        wb -.-> geo
        geo --> rt2
        net --> world
        scn --> world
        geo --> world
        rt2 --> world
        wb --> world
        net --> host
        scn --> host
        geo --> host
        net --> vzb
        simc --> vzb
        scn --> vzb
        geo --> vzb
        world --> e2e
        host --> e2e
        vzb --> e2e
    end
    iol --> net
    f --> simc
    sc --> geo
    rhi --> rt2
    rg --> rt2
    fr --> world
    vza --> vzb
    e2e --> m2[22. Milestone 2<br/>cameras]
    m2 --> m3[23. Milestone 3<br/>compute path]
    m3 --> m4[24. Milestone 4<br/>dynamic actors]
    m3 --> m5[25. Milestone 5<br/>fusion]
```

Task 6 needs task 5 only for `avis::sender_of` and the sender helpers it moves to `avis/detail/`. The RHI doesn't use the IO layer.

**Parked for the render graph task: done.** Task 6 took the render pass prototype (`include/avis/graphics/`, `lib/avis/graphics/`) and the Workbench's `rendering/scene_renderer` out of the build, because they used the old RHI's command contexts. Task 9 (design [10](../design/10-render-graph.md)) replaced the prototype with `render_graph` and put `scene_renderer` back in the build on it (9.12), where the Workbench builds and compiles a graph every frame. Executing frames in the Workbench needs its frame chain and completion driver (design 12), which come after task 9.

Tasks 7 and 8 are independent apart from 8 needing 7.1 (the graphics error domain and header check). Task 9 needs task 7 (frame scheduler, profiler) and uses task 8 only in its GPU tests. Task 10 needs no GPU and is independent of tasks 6–9, apart from xxHash (8.1) for glTF deduplication. Task 11 needs tasks 6–10; it renders headless, and the Workbench's frame chain and Qt ring (design 12) come after it. Task 12's Part A needs only tasks 6–11.

Tasks 2 and 3 are independent: the parallel workers belong to `exec::static_thread_pool`, not to the thread pool. Task 3 replaces an earlier task 3 that built a custom task system (design decision D-60); that version is in the git history.

## Milestones

Iteration 2 is built in five milestones, each ending in something a developer can watch in the Workbench (00 §3, D-228). The order after milestone 1 may change with what that run teaches; task 21.7 reviews it. Milestones 1 and 2 are broken down step by step; tasks 23–25 are broken down by component and get their detail once the milestone before them is done.

| Milestone | Delivers (00 §3) | Tasks | World-builder stages (04b §12) |
|---|---|---|---|
| **1. The first end-to-end run** | A lane follower driving the recorded route through a KITTI-360 mesh world, with GPU lidar, `ideal_objects`, `ideal_gnss_imu`, `ground` and contacts, inspected in the Workbench with the world mesh, debug layers, signals, the timeline and pause on marker | 12 Part B, 13–21 | R0, R1, R2, R3 |
| **2. Cameras** | Textured mesh tiles, the rasterised camera with the deterministic render profile, camera panels | 22 | R4 |
| **3. The compute path on raw data** | Every conversion stage in `compute` mode on KITTI-360's raw data, T1–T5 | 23 | R5 |
| **4. Dynamic actors from removed objects** | Actors with tracks, also without annotated boxes | 24 | R6 |
| **5. Fusing several drives** | Cross-drive registration, fusion per anchor cell, the change rule, cell versions | 25 | R7 |

**Milestone 1 in order.** Three strands start in parallel:
- **Library and protocol:** 13 (network; its shared-memory spike 13.6 early), 14, 15 (its parameter schema 15.7 early, since 19 and 20 need it), 16 (`avis::geo` first; its extension spike 16.4 early), 17.
- **World builder (Python):** 18.1 (golden vectors, which unblock 16.1) and 18.2 (the sequence fixture, which unblocks 16.8), then 18.3–18.9, with the synthetic test world (18.9) as early as possible: it unblocks 16.9, 17.6 and every World test. The first KITTI-360 world (18.10) comes last.
- **Applications:** 19 and 20 against task 13's fakes, and 12 Part B against the fake World and fake host.

They meet in task 21: the stepper's determinism and fault tests, then the milestone-1 run in the Workbench.

**Superseded task content.** Tasks 12 Part B, 13, 14 and 15 were first written against iteration 1 (a single Driver process, plug-ins, data replay) and never started; they've been rewritten for iteration 2. The iteration-1 versions are in the git history.

## Conventions for every task
- Code follows [13 §9](../design/13-build-and-quality.md#9-coding-standards): `snake_case`, **no abbreviations**, one variable per declaration, header guards in the style `AVIS_<DIRECTORY>_<FILE>_H`, members with a trailing `_`.
- Every new source file is added to `lib/avis/CMakeLists.txt` (`target_sources(AVIS_LIB …)`), every new test to `tests/CMakeLists.txt` (`AVIS_TESTS`).
- Run `clang-format-all.ps1` before committing.
- Failure paths return `avis::result<T>` or complete with `set_error(avis::error)`; exceptions only for unrecoverable conditions ([01 §6.1](../design/01-system-architecture.md#61-rules)).
- Each step ends with its tests green. A step is "done" when its checklist and its acceptance criteria are met.

## Points the design leaves open
Each task document has an **Open points** section. They are collected here so they can be decided up front:

| Document | Open point |
|---|---|
| 00 | A fully offline fresh configure needs Catch2 vendored and stdexec added without its rapids-cmake download (Task 0 only guarantees the new libraries add no downloads) |
| 03 | A grep or clang-tidy rule banning `stdexec::sync_wait` in `lib/` and `apps/` |
| 03 | Whether the frame chain's recording `bulk` needs the pool scheduler directly, if the type-erased parallel scheduler benchmarks too slow |
| 04 | *(Resolved by task 5)* How much of the IO layer (doc 07) is in scope: task 4 only migrates `io_executor` to a pool-hosted `io_context` |
| 05 | A benchmark for cache-hit reads on the IO thread, to check the revisit condition of D-69 |
| 05 | Whether `use_sender` takes an optional operation name for error messages |
| 05 | The Driver ports can't be compiled until the Driver has a build target |
| 06 | *(Resolved: it passes on build 26200)* Whether the inbox WARP passes the capability gate, so `[rhi]` tests can run in CI without a GPU |
| 06 | *(Resolved: fails, with the install command)* Whether a missing debug layer skips or fails the `[rhi]` tests |
| 06 | *(Resolved: all of them; `[no_asan]` for a test that hits a runtime false positive)* Which `[rhi]` tests can run under ASan with the D3D12 runtime |
| 06 | *(Resolved: compiled at build time)* Test shaders: checked-in DXC output or compiled at build time |
| 06 | *(Resolved: in the render graph task)* Port the render pass prototype in 6.13 or in the render graph task |
| 06 | *(Resolved: library-wide `AVIS_CHECK` in `lib/avis/detail/check.h`)* Record the assertion handler and `AVIS_RHI_CHECK` in 09 §19.5, or replace them with a library-wide mechanism |
| 06 | *(Resolved: always on in debug builds, through `leaf_mutex`)* Whether the leaf-lock check stays in debug builds or only in the stress test |
| 07 | Profiler nesting key: a `thread_local` depth (a scope begins and ends on one thread) or an RHI `command_recorder::list_id()` |
| 07 | `gpu_completion_thread` creation: a `result`-returning `create` instead of 09 §5.2's constructor |
| 07 | How concurrent `begin_timing` calls copy names into the profiler's name arenas |
| 07 | Readback queue: runtime `rhi::queue_type` argument or a template parameter |
| 08 | *(Resolved: 0.8.4, in `external/xxHash-0.8.4/`)* xxHash version to vendor (0.8.3 or newer 0.8.x) |
| 08 | Hash-collision test: a hard-coded colliding pair or a pre-hashed test hook |
| 08 | The load sender's operation state without type erasure (counting scope or an atomic count) |
| 08 | Whether to check the DXIL container's shader kind against the declared stage |
| 08 | `uv` as a build dependency for the shader manifest |
| 09 | *(Resolved: `compiled_graph` is tested directly; 10 §10 says so)* Testing the compiler's output directly instead of a "null RHI recorder" (10 §10) |
| 09 | *(Resolved: a constructor argument)* A `render_graph_configuration` for async compute, aliasing and group sizing |
| 09 | *(Resolved: `write_flags::needs_clear` on `write`)* The builder call for `needs_clear` (10 §6.4) |
| 09 | *(Resolved: `render_pass_builder::read_for_debug`)* The builder call for the debug blit selection (10 §9) |
| 09 | *(Resolved: in debug builds)* A frame serial in handles (debug builds) to catch handles from an earlier frame |
| 09 | *(Resolved: on the RHI fixture)* Build and compile tests on the RHI fixture or a test-only constructor |
| 09 | *(Resolved: the Workbench task)* Executing frames in the Workbench: this task or the Workbench task |
| 09 | The executor clearing textures written with `write_flags::needs_clear` before their pass |
| 09 | *(Resolved: `begin_view(name, view_size)` and `set_view_size`)* The view size `view_relative` textures resolve against |
| 10 | *(Resolved: `simulation/time.h` holds the types only)* Simulation time types: task 10 adds only `simulation/time.h`; the clock stays with the simulation core task |
| 10 | *(Resolved: both: `history_invalid`, with `world_previous = world_current`; 11 §3.1 says so)* How an entity created this tick marks its `world_previous` invalid: `world_previous = world_current` or an `instance_flags::history_invalid` bit (recommended) |
| 10 | *(Resolved: `scene::set_environment`)* Where `scene` gets `environment_settings`: `scene::set_environment` (proposed) or a component |
| 10 | *(Resolved: a sample-count check in `update_trails`)* Owner checks for `trail::samples`: a sample-count check, or a separate scene-owned `trail_samples` component |
| 10 | *(Resolved: a shadow copy)* Releasing previous asset handles on `replace`: a shadow copy (proposed) or forbidding `replace` on `mesh` and `material` |
| 10 | *(Resolved for now: a pending `added` change is marked hidden, else a follow-up `renamed` change; one `removed` per destroyed root)* Helpers in tree changes: an `entity_description::represents` field (recommended) or a follow-up change; one `removed` change per destroyed root |
| 10 | *(Resolved: a `thread_local` COM guard)* WIC on parallel workers: a `thread_local` COM guard (recommended) |
| 10 | DDS/KTX2 BCn images and `KHR_texture_transform` beyond baking into uvs |
| 10 | *(Resolved: checked in, with their licence files)* Checking the Khronos sample models into `tests/data/gltf/` or downloading them |
| 10 | `data/assets/vehicle_proxy.glb` and its licence (the representation task); the Workbench already loads it when it exists |
| 10 | An `entity_description::represents` field, so a helper is hidden from its `added` change on, without the in-place patch or the follow-up `renamed` change |
| 10 | 11's residency (§3.6) resolving a material's textures through the snapshot's flat `textures` table, which replaced the textures inside each material entry |
| 10 | The snapshot buffer's 5 s stress test runs with every `[scene]` run; move it behind a `[stress]` tag if the suite gets slow |
| 11 | *(Resolved: `AVIS_WORKBENCH_RENDERING`, task 11.1)* A static library `AVIS_WORKBENCH_RENDERING` so the tests can link the renderer |
| 11 | *(Resolved: unknown keys are errors; `xxh3` is required)* 12a Q1 (unknown keys) and Q2 (`xxh3` required) before the parser is written |
| 11 | *(Resolved: `render(frame_token&, snapshot, views, wall_now)` returns the sender, and builds eagerly as the prepare stage; 11 §2.4)* The renderer interface without a frame chain: `render(frame_token&, snapshot, views)` or split prepare/record stages |
| 11 | *(Resolved: no reference images. The tests measure properties on any adapter, and GTAO's reference is its estimator run on the CPU)* Image tests: WARP-only reference images (recommended) or hardware references too |
| 11 | *(Resolved: decomposition, `scene::transform::from_affine`)* Interpolating snapshot matrices by decomposition, or TRS in the snapshot |
| 11 | *(Resolved: one RG32F chain, min in R, max in G)* `depth_mips` layout: one RG32F min/max chain (proposed) or two R32F chains |
| 11 | *(Resolved: two buffers, 80/20)* Geometry arena: two buffers with an 80/20 split, or one raw buffer |
| 11 | *(Resolved: an R8 mask, drawn by a pass of its own; no stencil in the RHI)* Selection outline: an R8 mask target (recommended) or a stencil bit with `set_stencil_reference` |
| 11 | *(Resolved: a poll, `take_pick_results()` and `take_inspector_results()`)* How pick and pixel-inspector results reach 12: a poll (recommended) or a sender per request |
| 11 | Vendoring the Hosek–Wilkie coefficient tables (licence check) or using Preetham. *Preetham for now; Hosek–Wilkie would replace only `sky_model.cpp` and `sky.hlsli`* |
| 11 | *(Resolved: generated at startup by void-and-cluster)* A blue-noise texture: generated offline or vendored (CC0) |
| 11 | Meeting 11 §15's frame (12.9 ms measured) and CSM (2.9 ms) targets with 20M points: a lower budget, a separate shadow budget, points without the depth prepass, or the compute point rasteriser |
| 12 | *(Done: `AVIS_WORKBENCH_REPRESENTATION` and `AVIS_WORKBENCH_SIMULATION`, 12 Part B)* Non-Qt static libraries for `representation/` and `simulation/` so Catch2 tests and the stepper (21) link them |
| 12 | *(Resolved: Qt Test for the models, manual checklists for QML; 12.29)* UI testing: Qt Test for the models and manual checklists for QML (recommended), or Qt Quick Test |
| 12 | *(Resolved: rule 4's direct path; on Qt 6.11.1, `afterFrameEnd` follows the submission, 12.2)* The outcome of the `afterFrameEnd` interop spike (12.2), which picks rule 4 or its fallback |
| 12 | *(Resolved: `simulation/demo_scene`, 12.6)* A built-in demo scene for Part A |
| 12 | *(Resolved, 12.12)* The follow camera computed by the frame loop from the interpolated instance |
| 12 | *(Done in 12.17)* The vehicle proxy: hosted vehicles bring their own glTF (`mesh_asset`); the procedural proxy stays for `display_shape: vehicle` |
| 12 | A separate world-tile budget (`world_tiles.budget_mib`, coarser LODs first) instead of the dynamic-geometry budget |
| 12 | Which lidars are shown (and hold the commit) by default: the followed vehicle's (proposed) |
| 13 | *(Resolved: zenoh-c 1.10.2, whose prebuilt Windows package has shared memory; the 13.6 spike found it about 40× faster than loopback TCP for 6 MB. The switch stays off until task 21)* The Zenoh version to vendor (latest 1.x), and whether its prebuilt Windows package has shared memory (13.6) |
| 13 | *(Resolved: values on `set_value`, errors on `set_error`, as the IO layer; 02 §1 updated)* Senders complete with values and errors on `set_error`, instead of 02 §1's `sender_of<result<T>>` |
| 13 | *(Resolved: strict, `invalid_value`; 02 §4)* Strict rejection of unknown status values (recommended) or an "unknown" mapping |
| 13 | *(Partly resolved: `session::is_local_peer` from the transport's links, tested on loopback; the `world.yaml` override comes with task 19 if needed)* Local-peer detection for raw vs. QOI images (02a §5.4): from the transport's locators, with a `world.yaml` override |
| 13 | *(Planned: `network/image_codecs.h` decodes all four encodings, 22.14)* `decode_pixels` handles `raw` and `qoi`; PNG and JPEG consumers use WIC |
| 13 | Scouting tests need multicast on loopback; skipped where it's blocked |
| 13 | *(Resolved: `connect` confirms a link that the Workbench's default autoconnect makes; Worlds and hosts set `autoconnect: []`; 02 §2)* Zenoh 1.10 can't add endpoints to an open session |
| 13 | *(Done in 12.18)* `session::query_all` (every reply with its replier's Zenoh id) for the Workbench's discovery (task 12), replacing the two-Worlds test's direct zenoh-cpp query |
| 13 | *(Recorded in 02 §1)* Declarations before the first query: the Workbench retries a `describe` or `connect` that gets `no_reply` (task 12); the Driver Host queries the World once after declaring its sample subscribers (done in 20.6) |
| 13 | *(Resolved in task 21.5: Zenoh's default is kept, and shared memory is on in `world.yaml` and `driver_host.yaml`)* Zenoh's transport-level shared memory for heap payloads: keep Zenoh's default or turn it off (task 21) |
| 13 | *(Recorded in 02 §4, §5.4, §6.7 and 02a §4.5)* The host scene stream's version, the `reply_status` of `disconnect`, `unload` and `layers`, the `sun`'s types, untagged kind parameters |
| 13 | The QOI reference images of the specification, checked in under `tests/data/qoi/` with their licence |
| 14 | *(Resolved: in `AVIS_LIB`; 03's code placement updated)* `tick_controller` and `pause_set` in `AVIS_LIB` (proposed) or in the Workbench's simulation library |
| 14 | *(Resolved: the fixed list, with exact remainders; 03 §4.1, §4.2)* Rational time scales from the fixed list of 12 §6 (recommended) or per-mille scales |
| 14 | *(Resolved: `pcg32` and `make_engine` in `simulation/random.h`; 03 §6)* PCG32 for model and sensor-noise streams, `mt19937_64` where a standard engine is required |
| 14 | *(Resolved: `tick_controller` measures it, send to commit; 03 §5.1)* The round trip that seeds `max` speed's effective speed |
| 14 | *(Recorded in 03 §2: `virtual_clock_state` holds only the committed tick's time)* Removing the clock state's wall-clock mode |
| 14 | *(Recorded in 03 §4.2, found in 14.3)* The silent-slowdown clamp is the next step not yet sent, `t_{k_c+2}` while a step is in flight |
| 14 | *(Recorded in 03 §5.3 and 04 §2.2)* `pause_on` names a model event as `model_event:<name>` |
| 14 | *(Recorded in 03 §3)* After a fault only stop or a new start; *Retry* after a failure re-sends the failed step |
| 15 | *(Resolved: as proposed, with `had_comments`; 04 §2.5)* `load_result<T>` with an optional value, the diagnostics and the path locations (proposed) |
| 15 | *(Resolved: kept where they were; 04 §2.5, §2.7)* Keeping unknown keys on save (proposed) |
| 15 | *(Resolved: radians with a warning, mounts excepted; 04 §2.3)* Bare-number angles: radians with a warning (proposed) or a required suffix |
| 15 | *(Resolved: as proposed, in `run_document`; 04 §2.7)* `visualization` edits allowed in every clock state, the sun override taking effect at the next start (proposed) |
| 15 | *(Resolved: a warning past `supported_host_count`)* A second host is a warning, not an error, so validation is ready for it (proposed) |
| 15 | *(Recorded in 15.4 and 15.6)* The scenario is pinned to each host setup as written, so a save writes the setups first |
| 15 | *(Recorded in 15.8)* 02 §5.2's `world_entry` has no frame count, so a frame window isn't checked against the recorded time; add one to the protocol |
| 15 | *(Recorded in 15.9)* The host `load`'s `world_id` is the bound World's own id, not the world setup's world |
| 15 | *(Recorded in `.gitattributes` and 15.11)* Run files under `data/runs/` keep LF line endings, since `core.autocrlf` would change their hashes |
| 16 | *(Resolved: as proposed, generated by `AVIS_CLASS_TABLE_GENERATOR` at build time, 16.3)* One class table (`data/world/class_table.yaml`) compiled into C++ and read by Python (proposed) |
| 16 | *(Resolved: binary, `AVIS_face_attributes`, `index.bin` and `actors.bin` fixed by 16.4, 16.5 and 16.7, in 04a appendices A, C and D)* The binary layouts of `index.bin`, `actors.bin` and `AVIS_face_attributes`, fixed by 16.4–16.7 and written back into 04a |
| 16 | *(Resolved: as proposed, 16.6)* The pure tile conversions in `avis::world_asset`, residency and BVHs in the World (proposed) |
| 16 | *(Resolved: implemented with Eurasia's rotation rate, 16.1)* Plate motion now, or a stub until milestone 5 |
| 16 | *(Recorded in 04a §4, 16.1 and 16.9)* `cell_id::from_xyz`, `from_value` and `from_string` return `result<cell_id>`, since their input comes from files and people |
| 16 | *(Recorded in 08 §5.1, 16.4)* fastgltf keeps no JSON of unknown extensions, so the importer reads Avis's extensions from the document with simdjson, and they stay used-only |
| 16 | *(Recorded in 16.8)* `avis::dataset` has its own `error_domain::dataset`, with a `hash_mismatch` kind; the world asset and dataset readers share `lib/avis/detail/yaml_reader.h` |
| 16 | *(Open, 16.8)* Point-cloud tiles (`tiles.avt`) are neither verified nor read; a tile reader comes with the first component that reads the fused points |
| 17 | *(Resolved in 17.1 and 17.4: WARP has tier 1.1 on Windows 11 build 26300 and passes every `[raytracing]` test)* `[raytracing]` tests skip on WARP (no DXR 1.1) and run locally (D-303) |
| 17 | *(Recorded in 17.2)* `ray_tracing::sizes` rounds the driver's prebuild sizes up to 256 bytes, since the AMD driver's aren't multiples of it |
| 17 | *(Recorded in 17.3)* Compacted sizes go through 64 Ki post-build slots and a readback copy, not a query heap; at most 65,536 structures are alive at once |
| 17 | *(Recorded in 17.5)* The render graph imports acceleration structures on `render_graph`, not the builder, and resolves them through the `resource_bag` |
| 17 | *(Open, 17.6)* The repeatability test traces the two-tile test pack until the synthetic test world (18.9) exists; its hashes then become 13 §6's per-GPU references |
| 17 | Compaction of tile BLASes, not of the per-step TLAS (recommended) |
| 18 | *(Resolved: neither; the TSDF is the tool's own numpy code over oriented fused points, with scikit-image's marching cubes, 18.6)* TSDF library: Open3D first, VDBFusion if Open3D isn't deterministic or fast enough |
| 18 | *(Resolved: stationary under 1 m of travel from the first position, in 04b §5, 18.5)* The stationary-vs-recorded actor rule (proposed: less than 0.5 m of travel) |
| 18 | *(Resolved: the fused points for the TSDF and the class votes, the sweeps for free-space carving, the seen-in-two-sweeps rule and reflectivity, 18.6)* Raw sweeps for the TSDF and the fused labelled points for class votes in `kitti360_provided` (proposed) |
| 18 | *(Resolved: no Open3D; numpy, scipy and scikit-image have 3.14 wheels, so the world builder stays on 3.14)* Python 3.14 wheels for Open3D and other numerical packages; the world builder may pin an older Python |
| 18 | *(Recorded in 18.10)* LOD simplification relaxes its kept features stage by stage when it stalls (04b §6.2); level 17 of the first world still costs most of the LOD time |
| 18 | *(Open, 18.10)* KITTI-360's poses state no sigma, so the first world has no tile quality |
| 19 | The cost of the two composed-state snapshots per step |
| 19 | How strictly a contact mesh must be closed |
| 19 | `no_ground` as start/end events, like `left_drivable` (recommended) |
| 19 | Lidar `time_offset` is written as 0: sweep duration and rolling shutter are ignored at first |
| 19 | `window.frames` is refused at load; no task has it yet (recommended: before task 21) |
| 19 | *(Recorded in 05 §11)* A removed GPU device refuses every later load until the World is restarted |
| 20 | *(Done in 20.2)* Model-facing value types in `avis::driver_host::model`, converted from the protocol by the host (proposed) |
| 20 | Privileged requests in a model's creation and `reset`, which come before the vehicle's registration (20.5) |
| 20 | *(Done in 20.2: static init)* Static-init model registration in an object library, or a generated list |
| 20 | *(Done in 20.10)* Detecting wall-clock reads in models: bit-identical outputs under different wall-clock speeds (proposed) |
| 20 | *(Done in 20.8)* SEH fault tests excluded from the ASan run |
| 21 | The stepper links `AVIS_WORKBENCH_SIMULATION`, or the coordinator moves to a smaller `AVIS_LOCKSTEP` library |
| 21 | Where per-GPU reference hashes are kept (D-301) |
| 22 | The BC7 encoder binding (deterministic, Windows, Python 3.14) |
| 22 | Fisheye rendering by cube map (recommended for MEI) or a wide pinhole |
| 22 | Texture memory in the Workbench's world-tile budget: a texture share, far tiles' finest levels skipped first (proposed) |
| 22 | Hairline cracks between far-ring LODs 18 and 17 (accepted for cameras) |
| 22 | Camera panels through a `QQuickImageProvider` (CPU copies) or textures through the shared ring |
| 22 | WIC JPEG bytes reproducible on one OS build only; JPEG hashes compared on one machine |
| 23 | How references reach the Workbench: extra pack content published by the World behind a world-setup switch (proposed) |
| 23 | The segmenter and detector; GTSAM and KISS-ICP wheels |
| 24 | A Kalman tracker with Hungarian association (proposed) or a learned tracker |
| 25 | Registration across drives without GNSS; long-term change untested until own recordings exist |
