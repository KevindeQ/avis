# Task 12 — Workbench application

| | |
|---|---|
| Design | [12 — Workbench Application](../design/12-workbench.md). Related designs:<br>• [01 §4.1, §7](../design/01-system-architecture.md#41-workbench): threads and configuration<br>• [03](../design/03-simulation-core.md): tick loop, republish, interpolation anchor<br>• [08 §3.1, §7, §8](../design/08-scene-management.md): Driver mapping, UI sync, viewing aids<br>• [09 §4.5, §5.2, §13](../design/09-rhi.md): adapter selection, completion driver, sharing<br>• [11 §12](../design/11-renderer.md#12-output-to-qt): output to Qt and screenshots<br>• [17 §4](../design/17-graphics-frames-and-transfers.md#4-graphicsframe_schedulerh): the frame chain<br>• Part B: [02](../design/02-communication.md), [02a](../design/02a-world-host-protocol.md), [04](../design/04-scenario-and-dataset.md), 12 §6, §11–§13<br>Decisions: D-32, D-41, D-42, D-56, D-93, D-94, D-96, D-98, D-102, A-54, A-58; Part B: D-208, D-213, D-238, D-241, D-270, A-96 to A-98 ([99](../design/99-decisions-and-open-questions.md)) |
| Namespaces | `avis::workbench`, `avis::workbench::representation`, `avis::workbench::rendering` (frame loop, ring), `avis::workbench::ui` |
| New targets | `AVIS_WORKBENCH_REPRESENTATION` and `AVIS_WORKBENCH_SIMULATION`, static libraries without Qt, linked by `AVIS_WORKBENCH` and `AVIS_TESTS`, like task 11's `AVIS_WORKBENCH_RENDERING`. `AVIS_WORKBENCH_UI_TESTS` is a Qt Test executable for the UI models. See Open points. |
| New sources | The layout of 12 §2: `simulation/`, `representation/`, `rendering/frame_loop`, `rendering/shared_frame_ring`, `ui/`, `qml/`. Also `workbench_configuration.h/.cpp` and `simulation/demo_scene.h/.cpp` (Part A's scene source, 12.6). |
| Changed | `apps/workbench/main.cpp`, `workbench_root.h/.cpp` (rewritten as the controller), `apps/workbench/CMakeLists.txt` (QML module `Avis.Workbench`, the libraries), `tests/CMakeLists.txt` |
| Removed | `apps/workbench/viewport.h/.cpp` (replaced by `ui/viewport_item`), `main.qml` (moved to `qml/`), `simulator_clock.h`, and the fixed-step `tick`/`on_update`/`on_render` loop in `workbench_root` |
| Tests | `tests/workbench/`:<br>• `test_workbench_configuration.cpp`<br>• `test_shared_frame_ring.cpp`, `test_frame_loop.cpp`<br>• `test_simulation_thread.cpp`<br>• `test_representation_shapes.cpp`, `test_representation_geometry.cpp`, `test_representation_budget.cpp`, `test_representation_labels.cpp`, `test_representation_trails.cpp`<br>• `test_camera_controller.cpp`<br>• Part B: `test_scene_stream.cpp`, `test_discovery.cpp`, `test_lockstep_coordinator.cpp`, `test_sensor_observer.cpp`, `test_tick_loop.cpp`, `test_run_history.cpp`, `test_tile_cache.cpp`, `test_world_tile_representation.cpp`, `test_local_processes.cpp`<br>`tests/workbench_ui/` (`AVIS_WORKBENCH_UI_TESTS`): `test_scene_tree_model.cpp`, `test_inspector_model.cpp`, `test_selection_model.cpp`; Part B: `test_run_commands.cpp`, `test_layer_model.cpp` |
| Prerequisites, Part A | • [Task 6](06-rhi.md): sharing, `completion_driver`, adapter by LUID<br>• [Task 7](07-graphics-frames-and-transfers.md): `frame_scheduler`, `frame_token`, queues, profiler<br>• [Task 9](09-render-graph.md): the render graph<br>• [Task 10](10-scene-management.md): scene, assets, snapshots<br>• [Task 11](11-renderer.md): the renderer, shader loading, screenshots |
| Prerequisites, Part B | [Task 13](13-network.md) (network layer, catalogues, fake World and fake host), [Task 14](14-simulation-core.md) (clock, pacing, anchors, `tick_controller`, `pause_set`), [Task 15](15-scenario.md) (run files, validation, parameter schema), [Task 16](16-geo-and-world-assets.md) (world tiles). The end-to-end run with a real **World** (task 19) and **Driver Host** (task 20) is [task 21](21-stepper-and-milestone-1.md). |
| Milestones | Part A: done before iteration 2. Part B: **milestone 1**. Camera panels, camera sensor checks and textured tiles: milestone 2, [task 22](22-milestone-2-cameras.md). |

The Workbench is the application a user works in: it shows the Avis renderer's output in a Qt Quick UI, keeps the scene the World and the hosts stream, owns the virtual clock, and edits runs. This task builds it in two parts:
- **Part A (12.1–12.16)** needs only finished tasks. It builds the application around a **local scene source**: device setup, the shared frame ring with Qt, the frame loop, the simulation thread's presentation path, the scene representation, the camera, the panels, screenshots and error handling. A built-in demo scene stands in for the simulation processes (12.6). It was built against iteration 1's design; its *As implemented* notes still say "Driver" where iteration 2 says World or host.
- **Part B (12.17–12.29)** binds a World and its hosts (iteration 2): the scene stream per source, discovery and binding, the lockstep coordinator, the lidar and `ideal_objects` observer, the tick loop with pause on marker, the run history (timeline, plots, logs), debug layers, the world tiles and their cache, the run editor, the World and host panels, local processes and the lidar sensor check. It starts once the network, simulation core and run-file tasks exist.

```mermaid
flowchart LR
    subgraph A[Part A: local]
        a1[12.1 Skeleton,<br/>configuration] --> a2[12.2 Interop spike]
        a1 --> a3[12.3 Device, RHI,<br/>completions]
        a2 --> a4[12.4 Shared frame ring]
        a3 --> a4
        a4 --> a5[12.5 Viewport item,<br/>Qt blit]
        a4 --> a6f[12.7 Frame loop]
        a1 --> a6[12.6 Simulation thread,<br/>demo scene]
        a6 --> r1[12.8 Representation:<br/>shapes, helpers]
        r1 --> r2[12.9 Geometry, lidar,<br/>budget]
        r1 --> r3[12.10 Labels,<br/>font atlas]
        r1 --> r4[12.11 Trails, staleness]
        a6f --> c[12.12 Camera, picking]
        a5 --> u1[12.13 UI shell,<br/>selection, log]
        u1 --> u2[12.14 Tree, inspector,<br/>statistics]
        u1 --> u3[12.15 Render debug,<br/>screenshots]
        u1 --> u4[12.16 Errors,<br/>persistence]
    end
    subgraph B[Part B: World and hosts]
        b1[12.17 Scene stream] --> b3[12.21 Tick loop]
        b2[12.18–12.19 Discovery,<br/>lockstep] --> b3
        b4[12.20 Sensor observer] --> b3
        b3 --> b5[12.22–12.23 History,<br/>layers]
        b1 --> b6[12.24 World tiles]
        b3 --> b7[12.25–12.28 Editor, panels,<br/>local processes, capture]
    end
    A --> B
```

**Order.**
- 12.2 is a short spike that comes first because it can change the ring protocol (12 §3.3: "verify early").
- After 12.1, three strands are independent: interop and frames (12.2–12.5, 12.7), the simulation thread with the representation (12.6, 12.8–12.11), and the UI shell (12.13).
- The representation steps 12.9–12.11 only need 12.8's shared meshes and can run in parallel.

## Conventions for this task
- **Qt stays at the edges.** `representation/`, `simulation/` and `rendering/` include no Qt header, so they build into the non-Qt libraries and the Catch2 tests link them. The simulation thread talks to the GUI through a `gui_sink` interface (tree changes, selected entity, statistics, follow target, status). `ui/` implements it with queued `QMetaObject::invokeMethod` calls. GUI → simulation goes through the `command_queue<simulation_command>` (12 §4).
- **Native D3D12 only in `ui/viewport_renderer.cpp`** (12 §3.2): Qt's native handles and `OpenSharedHandle`. Everything else sees `rhi::shared_handle`. A grep check enforces it (12.16).
- **Tags.**
  - `[workbench][unit]`: CPU-only tests (configuration, the ring's protocol logic, the representation on a `scene` and `asset_cache`, the camera maths, the simulation thread's command handling).
  - `[workbench]`: tests on the renderer fixture (task 11): the frame loop and the ring's GPU side.
  - The UI models are tested with Qt Test and `QAbstractItemModelTester` in `AVIS_WORKBENCH_UI_TESTS`. QML is checked through a manual checklist recorded in **As implemented** (see Open points).
- **Threads.** Every class documents which thread owns it (01 §4.1), and debug builds check it with `AVIS_CHECK` on a "workbench" logger.
- **No semantics in the renderer.** The representation decides how things look (12 §9). The renderer task's grep check (task 11.23) must keep passing.

## Part A — Local Workbench

## 12.1 Application skeleton and configuration
12 §2, §8, 01 §7.

- [x] Set up the source layout of 12 §2:
  - Move `main.qml` to `qml/` and rename the QML module to `Avis.Workbench` (`qt_add_qml_module(URI Avis.Workbench)`).
  - Create the `AVIS_WORKBENCH_REPRESENTATION` and `AVIS_WORKBENCH_SIMULATION` static libraries. Their only dependencies are `AVIS_LIB`, yaml-cpp and task 11's rendering library.
  - Remove `simulator_clock.h` and the fixed-step loop from `workbench_root`.

  *As implemented:* `qml/main.qml` is served under the alias `main.qml` at the module's root (`qrc:/avis/imports/Avis/Workbench/main.qml`), next to its `qmldir`, so it sees the module's types without an import. Each library has its own `CMakeLists.txt` and the same no-Qt check as the rendering library (`_avis_check_no_qt_dependency`). The representation library holds `representation_settings.h/.cpp` for now; the simulation library holds `workbench_configuration.cpp`, which reads every part's settings and must link into the Catch2 tests. With the fixed-step loop gone, nothing renders frames until the frame loop (12.7): the controller creates the renderer at startup, so startup errors still show, and publishes one snapshot.
- [x] `workbench_configuration.h/.cpp` holds `workbench_configuration`, with these sections:
  - `runtime` (task 4's `runtime_configuration::parse`)
  - `render` (task 11's `parse_render_settings`)
  - `representation` (12 §9; parsed here)
  - `screenshots` (12 §6.3)
  - `lockstep` and `network` (stored raw until Part B)
  - `ui` (last Driver, recent files)

  `load_workbench_configuration(path)` returns `result<…>`. A missing file gives the defaults and is written out once. Errors carry the key path.

  *As implemented:*
  - `runtime` covers the `runtime` and `logging` sections, as `runtime_configuration::parse` reads both. `logging.file` is relative to the executable's directory, and defaults to `workbench.log` next to it (`resolve_log_file`).
  - The `representation` section is parsed by `representation::parse_representation_settings` in the representation library, beside the settings it fills, as the renderer does with `parse_render_settings`. `labels.templates` and `trails` are keyed by entity category (any but `helper`) and merge with the defaults per category; `stale.categories` replaces the list.
  - Errors read `<file>:<line>:<column>: <key path>: <message>`. Unknown keys inside a section are ignored, as in `runtime_configuration::parse` and `parse_render_settings`; unknown category names are errors.
  - `to_yaml_text` writes every known key, then the unknown sections in file order; `save_workbench_configuration` writes through a temporary file renamed over the old one. Comments aren't kept. `parse_render_settings` gained its writer, `rendering::to_yaml`.
  - `load_workbench_configuration` returns a `loaded_configuration`: the configuration, whether the file was created, and why the defaults couldn't be written, if so. That failure is logged as a warning, not fatal.
  - The renderer's private settings reader moved into `rendering/yaml_reading.h` as `yaml_reading::section`, shared by the three settings parsers.
- [x] Add a `--configuration <path>` command-line option (default `%APPDATA%/Avis/workbench.yaml`). `main.cpp` loads the configuration before creating the runtime. A configuration error is reported on stderr and in a message box, then the application exits.

  *As implemented:* `parse_command_line` reads the UTF-16 command line (`CommandLineToArgvW`), so non-ASCII paths work, and accepts `--configuration=<path>` too. Other arguments are left to Qt. The message box is Win32's `MessageBoxW`, since Qt doesn't exist yet at that point.
- [x] `workbench_root` (the controller, 12 §2) owns, in this order: configuration, asset cache, `scene`, `snapshot_buffer`, simulation thread, frame loop. It's a QML singleton, as now.

  *As implemented:* `main()` creates the controller with the loaded configuration, after `QGuiApplication` and before the QML engine, and the singleton's `create()` returns that instance (C++ ownership). The simulation thread and frame loop join in 12.6 and 12.7; until then it also holds task 11's graphics objects, after the snapshot buffer. The RHI still turns the debug layer on unconditionally; 12.3 takes `render.debug_layer` and `render.gpu_validation`.
- [x] Window geometry and panel layout are saved with `QSettings` (12 §8).

  *As implemented:* the window's normal geometry and maximised state, through QML's `Settings` (`QtCore`) in category `window`, under `HKCU\Software\Avis\Workbench`. A maximised window keeps the normal geometry it had before. The panel layout joins it with the panels (12.13).

**Tests** (`test_workbench_configuration.cpp`, `[workbench][unit]`):
- [x] The defaults equal the YAML blocks of 12 §6.3 and §9, and 11 §14.
- [x] Every section rejects a bad value with its key path. Unknown sections are kept on save (round-trip).
- [x] A missing file writes the defaults, and loading them again gives the same configuration.

*As implemented:* the tests also cover a round trip with a changed value in every section, the per-category merge, a configuration that can't be written, the log file's location, and the command line. Manual check: the Workbench started with `--configuration` on a path with a space wrote the defaults there, loaded its shaders, and saved the window geometry on exit.

## 12.2 Interop spike: `afterFrameEnd` timing
12 §3.3 rule 4.

- [x] Write a throwaway program, or a test in `AVIS_WORKBENCH_UI_TESTS`. It renders a `QQuickRhiItem` with the threaded render loop on Windows and checks that `QQuickWindow::afterFrameEnd` is emitted on the render thread after `QRhi::endFrame` has submitted. To check, signal a fence from `afterFrameEnd` and confirm, through the D3D12 queue's completed value and the frame's command list, that Qt's submission came before it.

  *As implemented:* a test that stays, so a Qt upgrade re-checks it: `tests/workbench_ui/test_qt_interop.cpp` in the new Qt Test executable `AVIS_WORKBENCH_UI_TESTS` (`avis_workbench_ui_tests.exe`, also a CTest test). Its `main.cpp` runs each Qt Test class in turn, ready for 12.13's models. The test needs a GPU and a desktop session. With its output piped or redirected, Qt Test printed nothing here; `-o <file>,txt` writes the log to a file.
  - The item's renderer stands in for `ui/viewport_renderer`. It opens the Avis RHI's shared texture and fences on Qt's device, waits on `produced` with Qt's queue, and draws the fullscreen triangle with the `qt/` shaders.
  - Each frame, `render()` writes the frame number into a readback buffer from Qt's command list (`WriteBufferImmediate`). The hook connected to `afterFrameEnd` then queues three things on Qt's queue: a signal of a fence, a wait on a gate fence that the CPU opens, and the signal of `consumed`. When the first fence completes, everything submitted before the hook has run, and anything submitted after it waits behind the gate. So the number is in the buffer exactly when Qt submitted before `afterFrameEnd`.
  - A control runs the same check from `afterRendering`, which Qt documents as emitted before submission, and expects no frame submitted. That shows the check can fail.
  - Qt's D3D12 debug layer is on (`QSG_RHI_DEBUG_LAYER`) and its info queue is checked for errors, as is the Avis RHI's log.
- [x] Record the result here and in 12 §3.3. Rule 4's direct path is used when it holds, and the fallback when it doesn't (signal `consumed` for the previous pick in the next `render()`).

  *As implemented:* it holds on Qt 6.11.1. In 100 of 100 frames, Qt's command list had run when the signal issued from `afterFrameEnd` completed, and in 0 of 100 from `afterRendering`. `afterFrameEnd` runs on the render thread. 12.5 uses rule 4's direct path. 12 §3.3 records the result and keeps the fallback in case a later Qt changes.
- [x] Also confirm that `QRhiTexture::createFrom` accepts a texture opened with `OpenSharedHandle` in state `COMMON` on Qt 6.11.1.

  *As implemented:* it does, and Qt samples exactly what the Avis RHI cleared the texture to. One addition: after sampling, Qt tracks the texture in `PIXEL_SHADER_RESOURCE` (0x80) and leaves it there. The renderer therefore records a native transition back to `COMMON` at the end of `render()` and tells Qt with `QRhiTexture::setNativeLayout(COMMON)`. Both debug layers stay free of errors. 12 §3.3 rule 4 now includes this, and so does 12.5.

## 12.3 Device setup, RHI ownership, completions
12 §3.2, §3.4, §7, D-93, D-94, D-96.

- [x] `main.cpp` calls `QQuickWindow::setGraphicsApi(Direct3D12)` before the window exists. It's already done; keep it.

  *As implemented:* it also turns on the D3D12 debug layer and GPU-based validation there when `render.debug_layer` or `render.gpu_validation` ask for them (`ui::enable_d3d12_debugging`, renamed `enable_graphics_debugging` in 12.16 for the `d3d12` grep check). D3D12 devices are singletons per adapter in a process, so the RHI gets Qt's device, and turning the debug layer on after Qt created it removed the device (`DXGI_ERROR_DEVICE_RESET` at the RHI's `D3D12CreateDevice`). 12 §3.1 records this and what follows from it.
- [x] `ui/viewport_renderer` reads `QRhiD3D12NativeHandles` on `sceneGraphInitialized` and passes the adapter LUID to the controller on the GUI thread.

  *As implemented:* `ui/viewport_renderer.h/.cpp` holds `read_qt_adapter(QRhi&)` until 12.5 adds the item renderer. `workbench_root::watch_window`, called by `main()` from `QQmlApplicationEngine::objectCreated`, connects to `sceneGraphInitialized` with `Qt::DirectConnection`, reads the adapter and its name on the render thread, and queues `start_graphics` on the GUI thread. A later re-initialisation is ignored (with a warning if the adapter changed). A Qt not on D3D12 is a startup error.
- [x] The renderer creates the RHI there, with `adapter = { luid_low, luid_high }` and the `render` settings (debug layer, GBV), and is its only holder (D-96). A capability-gate failure becomes the startup dialog of 12 §7, after which the application exits.

  *As implemented:* `rendering/render_system.h/.cpp`, in the Qt-free rendering library: `render_system::create(configuration)` takes the adapter, the `render` settings and the shader directory, and creates everything below; the first failure comes back with its step in front ("the graphics device could not be created: …"). `startupError` became a notified property, since graphics now start after the window exists; `main.qml` opens the dialog when it changes.
- [x] Build the views of 12 §3.4 for each graphics object:
  - the frame scheduler with `frames_in_flight`
  - the GPU profiler
  - the render graph and its transient pool
  - the upload and readback queues
  - the pipeline cache and root signature registry
  - task 11's `scene_renderer`, created after `load_renderer_shaders`, whose failure is the shader startup dialog (12 §7, 12a §5)

  *As implemented:* in that order, each with only its views. The render graph gets the profiler and `render.async_compute` and `render.graph_aliasing`; the scene renderer gets the profiler too, so the frame chain must call `gpu_profiler::prepare_frame` before `render` (12.7). `render_system` exposes the objects and the `completion_driver` and `synchronization` views; `hardware_interface()` is for the composition's own views (the ring's `sharing`, 12.4) and tests.
- [x] A `QWinEventNotifier` on `completion_driver::completion_event()`, in the GUI event loop, calls `poll_completions()` when it fires (D-93). Continuations doing work move to the parallel scheduler with `continues_on` (12 §3.4).

  *As implemented:* the controller owns the notifier, created right after the render system. Nothing continues from a completion yet; the frame loop (12.7) follows the rule.
- [x] The shutdown order of 12 §3.4, in four steps:
  1. Stop the frame loop's scope and wait for it to drain.
  2. Destroy the notifier.
  3. Destroy the graphics objects in reverse creation order.
  4. Destroy the RHI, whose destructor calls `wait_idle`.

  The simulation thread stops first, before the frame loop, because the snapshot buffer outlives both.

  *As implemented:* the controller's destructor destroys the notifier, then the render system. `~render_system` calls `wait_idle` before step 3, because the upload and readback queues must have nothing outstanding when they're destroyed; the RHI's destructor waits again. Step 1 and the simulation thread join with 12.6 and 12.7, before the notifier.

**Tests:**
- [x] `[workbench]`: on WARP, with no Qt, create the full object set from a LUID, run 10 empty frames through `poll_completions` driven by a test loop on the event, and shut down. The debug layer reports no live objects.

  *As implemented:* `tests/workbench/rendering/test_render_system.cpp`. Each frame is `begin_frame` completed from the event loop, `prepare_frame`, `retire`, the renderer's `render` with no view on an empty snapshot, and `end_frame`; with two frames in flight, later frames wait for the GPU through the event. The last frame's points complete through the event too. After the shutdown, the test holds the last reference to the device and reads `ReportLiveDeviceObjects` from its info queue: only the device itself is listed. A fence leaked on purpose showed up there, so the check can fail. A second test checks that an unknown LUID and a missing shader directory fail with their step named.
- [x] Manual: the Workbench starts on the GPU Qt picked (log the adapter name for both devices and check that they're equal).

  *As implemented:* the log shows "Qt Quick renders on AMD Radeon RX 7800 XT (LUID 00000000:00012ba5)" and "the renderer's device is on AMD Radeon RX 7800 XT (LUID 00000000:00012ba5)", with the debug layer and with GPU-based validation, and the Workbench closes without errors. A missing shader directory showed the startup dialog. A temporary check in `test_qt_interop.cpp` confirmed that `D3D12CreateDevice` on Qt's adapter returns Qt's device.

## 12.4 Shared frame ring
12 §3.3, §3.4, 09 §13.

- [x] `rendering/shared_frame_ring.h/.cpp`:
  - three shared `RGBA8_UNORM` textures at the viewport's pixel size, plus the shared fences `produced` and `consumed`, all created by Avis with exported `rhi::shared_handle`s
  - a `generation` number
  - the shared CPU state of 12 §3.3 (`latest_completed`, `picked[3]`, `showing`, `update_pending`) as atomics, each written by one side only

  *As implemented:* `shared_frame_ring::create(sharing, resources, size, generation)`. The textures allow `shader_resource`, `copy_destination` (present_to_shared copies into them) and `shared`, and start in `COMMON`; `output(slot)` gives the renderer's `output_target`. What Qt uses is a `shared_ring_state` (size, generation, handles, protocol) behind a `shared_ptr`, so Qt's render thread can hold it without owning GPU objects. `signal_produced(queue, slot, n)` binds the slot to frame `n` and signals `produced`; `when_produced(n)` and `publish(n, slot)` are the per-frame publish, and `publish` returns whether to post the item's `update()`.
- [x] Separate the protocol logic from the GPU objects in a `ring_protocol` class, so it can be tested on the CPU:
  - `try_acquire_slot()` picks a free slot (not `showing`, and `picked[i] == 0` or `consumed ≥ picked[i]`), preferring the one released longest ago
  - `publish(n, slot)` sets `latest_completed`
  - `qt_pick()` and `qt_consumed(m)` are the Qt side's calls

  *As implemented:* `rendering/ring_protocol.h/.cpp`, taking the fences' values as `ring_fence_values`. 12 §3.3's *As implemented* note lists what changed: `picked` and `consumed` count Qt's uses, not frame numbers; Avis's own slots (reserved, in flight, the latest) are busy too; the acquisition publishes frames `produced` shows complete; and a failed acquisition names the fence value to wait for. `try_acquire_slot` reserves the slot until `bind` or `release`. There's no `qt_consumed(m)`: `consumed` lives on the fence, which Qt signals with the use `qt_pick()` returned. The Qt side is `qt_attach`, `qt_pick` and `qt_detach`.
- [x] `shared_slot_free()` is a named sender. It completes inline with a slot when one is free, and otherwise through `rhi::sharing::when_reached(consumed, picked[i])` for the slot that will free first. It never waits on the GPU.

  *As implemented:* `shared_slot_sender`, completing with a move-only `ring_slot` that goes back to the ring if dropped before `signal_produced`. It waits on `consumed` or, when Avis's own frames hold the slots, on `produced`, and tries again after each wait. A stop request ends a wait with `set_stopped`.
- [x] Resize:
  - `request_resize(size)`, debounced by 100 ms on the GUI side, sets a pending size
  - the frame loop creates a new ring at the start of its next frame with `generation + 1`
  - the old ring is kept until `consumed` has reached every `picked[i]` of it (the same check and sender), then destroyed

  *As implemented:* `shared_frame_rings`. `request_resize` stores the size from any thread (the 100 ms debounce belongs to the viewport item, 12.5; a zero side is ignored). `update()`, called by the frame chain at the start of a frame, creates the ring of `generation + 1` for a new size, publishes its state to `qt_current()` and retires the old ring. The old ring is released as 12 §3.3's note describes: Qt's `qt_detach` and its signal, or Qt never having attached. `when_released()` is the sender, `destroy_released()` the destruction; 12.7's frame chain spawns the one and calls the other.

**Tests** (`test_shared_frame_ring.cpp`):
- [x] `[workbench][unit]`, protocol only:
  - Avis never gets the slot Qt is `showing`.
  - With Qt holding two slots (showing plus in-flight), one is always free.
  - When Qt stops picking, Avis alternates between the other two.
  - The slot released longest ago is preferred.
  - A random interleaving of 100,000 Avis and Qt operations never gives a slot to Avis while Qt still samples it (model check with a reference model).

  *As implemented:* `tests/workbench/rendering/test_shared_frame_ring.cpp`, with tests for the waits, the dropped reservation, `update_pending` and a re-shown frame, and the release rules too. The model check runs Avis with two frames in flight and dropped frames, both GPUs completing in order, and stretches where Qt doesn't render. It also checks that every wait names a value already submitted, and that Avis keeps getting slots while Qt doesn't render. With the "Avis's own slots" rule removed, it fails within 30 checks.
- [x] `[workbench]`, on the RHI fixture with a second device standing in for Qt (`OpenSharedHandle` on a second WARP or hardware device).
  - frames written by Avis read back correctly on the second device after waiting on `produced`
  - `shared_slot_free()` completes through `when_reached` once the second device signals `consumed`
  - a resize keeps the old ring alive until it's released

  *As implemented:* the stand-in for Qt is native D3D12 in the test: `D3D12CreateDevice` on the RHI's adapter, which returns the same device object as for Qt (12 §3.1), with its own direct queue, command list and fence. 12.3's note asked for a different adapter; that can't work, because a texture shared without the cross-adapter flags opens only on its own adapter. Avis writes each frame by copying an upload into the slot, from `COMMON` back to `COMMON`; Qt waits on `produced`, copies the slot to a readback buffer and signals `consumed`. A stop request ending a waiting gate is checked too. The tests pass on the GPU and on WARP (`AVIS_TEST_ADAPTER=warp`) with the debug layer on and no errors.

## 12.5 Viewport item and Qt-side blit
12 §3.2 step 5, §3.3 rules 3–7.

- [x] `ui/viewport_item.h/.cpp`: a `QQuickRhiItem` subclass, `QML_NAMED_ELEMENT(Viewport)`, replacing `viewport.h/.cpp`. It reports its pixel size (× device pixel ratio) and forwards input to the camera controller (12.12). `update()` is called from the frame loop's queued wake (rule 5).

  *As implemented:* `avis::workbench::ui::viewport_item`. The controller finds it in the window (`watch_window`) and calls `set_frame_rings` once graphics have started; the item then reports its colour buffer's size (`effectiveColorBufferSize`, which is the item size × device pixel ratio) to `shared_frame_rings::request_resize`: the first size at once, later ones once they've held for 100 ms. `make_wake()` gives the frame chain a function that may be called from any thread and posts `update()` to the GUI thread; it does nothing once the item is gone. Input forwarding comes with the camera controller (12.12). The executable puts `ui/` on its include path, because the QML type registration includes the header by its bare name.
- [x] `ui/viewport_renderer.h/.cpp`, a `QQuickRhiItemRenderer`:
  - On a new `generation`, it opens the ring's textures and fences on Qt's device (`OpenSharedHandle`) and wraps the textures with `QRhiTexture::createFrom(…, D3D12_RESOURCE_STATE_COMMON)`.
  - It takes the ring from `shared_frame_rings::qt_current()` and calls `qt_attach()` before importing it; on `false` the ring was already replaced, so it takes the current one again. When the generation changes, it calls `qt_detach()` on the old ring and signals that use on the old `consumed` after the render (12.4).
  - In `render()`, it calls `ring_protocol::qt_pick()`, which clears `update_pending` and sets `picked` and `showing`, issues the GPU `Wait(produced, frame)` through `QRhiD3D12NativeHandles::commandQueue`, and draws the fullscreen triangle with the `qt/` shaders. After the pass it transitions the texture back to `COMMON` and calls `setNativeLayout(COMMON)` (12 §3.3 rule 4, from 12.2).
  - It signals `consumed` with the pick's **use** in `afterFrameEnd` (12.2 confirmed this direct path on Qt 6.11.1).
  - With no completed frame yet, it draws the clear colour.

  *As implemented:* the class is private to `viewport_renderer.cpp`, behind `make_viewport_renderer()`, so that only that file sees D3D12. On top of the steps above:
  - **No flash on resize.** A new ring is attached and opened as soon as `qt_current()` returns it, but the previous ring stays on screen until the new one has a published frame. Only then does Qt detach from the old ring. A ring replaced before it had a frame is detached at once.
  - **Opened objects outlive their last use.** A detached ring keeps the D3D12 objects Qt opened, until its `consumed` fence reaches the detach's use. `createFrom` doesn't take ownership of the resource, so releasing it earlier could free a texture that a frame still in flight samples.
  - **Destruction detaches.** The renderer is destroyed with the scene graph. It then signals its pending uses and detaches from every ring it holds. It waits up to 5 s for Qt's queue to finish with them before releasing what it opened, so a ring retired later is released without Qt rendering again.
  - **A ring that fails to open isn't retried.** The error is logged on the `ui` logger and Qt detaches at once, so Avis can still release the ring.
  - One pipeline per opened ring serves its three slots, whose bindings share a layout. The pipeline is recreated when the render target's pass descriptor changes.
  - The clear colour is `viewport_clear_colour`, a dark grey.
- [x] The Qt blit shaders move to `data/shaders/workbench/qt/` (done in task 11.1). `qt6_add_shaders` keeps them under the `/avis/workbench` prefix.

  *As implemented:* `fullscreen_triangle.vert` drew frames upside down. It mapped texture row 0 to the bottom of the target, but on D3D12 clip-space y points up while texture v = 0 is the top row. Until now, only solid colours had gone through it. It now maps v = 0 to the top, and a test checks that the top and bottom halves land in place.

**Tests:**
- [x] `AVIS_WORKBENCH_UI_TESTS`, `tests/workbench_ui/test_viewport_renderer.cpp` (not in the original list): the real `viewport_item` and its renderer, on Qt's D3D12 device with the threaded render loop and Qt's debug layer. A stand-in for the 12.7 frame loop runs the Avis side on Qt's adapter. Each frame it calls `shared_frame_rings::update`, takes a slot from the gate, copies an upload into the slot, signals `produced`, publishes, and calls the item's wake. Four tests:
  - Qt shows the newest frame upright (the window grab has the top half on top), and 60 frames in a row get slots from the gate.
  - Three quick resizes make one new ring (generation 2) at the item's new pixel size. Qt moves to it, and the old ring is released and destroyed.
  - With the window hidden, Avis produces 30 frames on the two slots Qt doesn't show, and the newest is shown once the window is back.
  - Closing the window detaches the renderer: a ring retired afterwards is released, and the item's wake does nothing.

  Every test also checks that neither the RHI's log nor the `ui` log has errors. The RHI's info queue covers Qt's objects too, since both share the device (12 §3.1). Two mutation checks: with the old vertex shader, the frame grabs failed on the halves, and with the `consumed` signal removed, every test failed waiting for Qt to show its first frame.
- [x] Manual checklist: these need the frame loop's output and pacing, so they move to 12.7. Until then the Workbench creates the rings, and its viewport shows the clear colour. *Done with 12.7* (see its manual checklist).
  - the viewport shows the frame loop's output, with no tearing
  - resizing and maximising work without a `wait_idle`
  - minimising drops Avis to 5 fps (12.7), and restoring brings the rate back
  - a debugger break on the Qt render thread doesn't stall the Avis frame loop (frames continue on two slots). The hidden-window test already checks the same rule.

## 12.6 Simulation thread (presentation path) and the demo scene
12 §4, §4.1, 03 §4.4, D-42.

- [x] `simulation/simulation_thread.h/.cpp` is an application thread from the runtime's pool (task 4). It owns the `scene` and the representation, and runs the loop of 03 §4.2 **without steps** in Part A:
  - It drains `command_queue<simulation_command>` (MPSC with a condition variable).
  - It applies presentation commands (12 §4.1).
  - It republishes when the snapshot is dirty, coalesced to one republish per 16 ms (03 §4.4). The tick sequence of 08 §9.6 runs steps 4–6 only.
  - It sends to the `gui_sink`:
    - `take_tree_changes` after structural changes
    - the selected entity's `reflect` at up to 20 Hz
    - `statistics` at 2 Hz
    - the follow target's bounds when the target or its extent changes

  Part B adds the step handling (12.19).

  *As implemented:* two classes in `simulation_thread.h`:
  - **`simulation_loop`** does the work for a time it's given: `handle(command, now)`, `update(now)` and `next_due()`. It's a plain object on the thread that constructed it, so the tests drive it on the test thread with a made-up clock. It creates the scene (whose owner-thread check needs that) and a `helpers` group for the Workbench's helpers (08 §4.2), then publishes the first snapshot.
  - **`simulation_thread`** starts a pool thread named `simulation` that creates the loop, then alternates `update` and `command_queue::wait_and_drain` until the next due time, a command or a stop request. `simulation/command_queue.h` is a mutex, a vector and a `condition_variable_any` that waits on the stop token too. The controller owns the thread and stops it first at shutdown, and the scene goes with it. `post()` is safe from any thread.

  On top of that:
  - **The scene moved out of the controller.** It's created on the simulation thread, so `workbench_root` keeps only the asset cache and the snapshot buffer.
  - **The representation is a hook until 12.8.** `representation/scene_representation.h` is the interface that step 4 calls on every tick and republish. `representation/presentation_state.h` holds what the presentation commands set. The loop takes no representation yet, so semantic components get no meshes.
  - **Selection and visibility flags.** The loop applies them after step 4, so 12.8 needs no extra pass. `selected` goes on the selected entity's `render_options` and on each helper that `represents` it. Selecting a helper selects its owner. `visibility.visible` is the entity's own toggle and its category's. A helper follows its owner, and ancestors don't hide their children. Visibility is recomputed after a structural change or a visibility command, and written only where it changes. A selection whose entity is destroyed clears.
  - **The coalescing window opens at the first change.** A dirty snapshot is republished 16 ms after the command that dirtied it, so a burst shorter than 16 ms gives one republish. A tick's publish clears the flag (03 §4.4).
  - **Step 7 runs at the start of the next tick.** `end_tick` sets `previous_world = world`. Run straight after the publish, as 08 §9.6 orders it, it made a republish between two ticks show `world_previous == world_current`, which breaks 03 §4.4. Deferred, the next tick sees the same state, and republishes in between keep the tick's values. Republishes also update the transforms before step 4, so the representation reads current worlds after a command changed the scene (*Reset*).
  - **What the GUI gets** (`simulation/gui_sink.h`):
    - `tree_changed` after each publish that had structural changes.
    - `selected_entity_changed` at most every 50 ms: after the selection changes, and after each publish while something is selected. `nullopt` once it's cleared.
    - `statistics_changed` every 500 ms.
    - `follow_target_changed` when the target changes or its `display_shape` extent does. The target is the selected vehicle, otherwise the primary one. The world bounds go with the post but don't trigger it, since they change whenever the target turns.

    `ui/simulation_bridge.h/.cpp` is the Qt side. It queues each call to the GUI thread, keeps the latest values and emits a signal. `workbench_root::simulation_updates()` exposes it for 12.12–12.14. The status line (clock state, effective speed) comes with the clock in 12.19.
  - ***Reset*** destroys every entity with `driver_entity`, then every helper whose owner is gone (trails live under `helpers`, 08 §8.2). It also clears the per-entity visibility and trail toggles.
- [x] `simulation_command`: a variant of the simulation commands (start, pause, resume, single step, stop, set speed, placeholders until 12.19) and the presentation commands of 12 §4.1 (select, clear, entity and category visibility, helper toggles, representation settings, labels, trails, staleness, `visualization` edits, *Reset*).

  *As implemented:* `simulation/simulation_command.h`. The simulation commands are logged ("needs a connected Driver") and ignored. `set_visualization` carries `scene::environment_settings` and calls `scene::set_environment`. `workbench_root::post()` sends a command from the GUI.
- [x] The time anchor is set to `{ t, now, 0 }` in Part A; `step` is 0.

  *As implemented:* without a scene source the snapshots carry step 0 and the anchor `{ 0, start time, 0 }`. Demo-scene ticks are steps committed while running: step `k`, times `t_{k−1}` and `t_k` at 100 ms per step, and the anchor `{ t_{k−1}, tick time, 1 }` (03 §5.2), so interpolation runs between ticks.
- [x] `simulation/demo_scene.h/.cpp`, a scene source that is used with `--demo-scene` and by tests, and that Part B keeps for offline UI work:
  - Each tick (a timer at 10 Hz, on the simulation thread) it writes the components that `scene_stream` writes in Part B (08 §3.1), through the same `scene` calls: `driver_entity`, `display_shape`, `vehicle`, `sensor`, `properties`, `belief_geometry` and `lidar_points`.
  - It creates a primary vehicle with two camera sensors and a lidar driving a circle, a shadow vehicle with a trajectory line, 30 boxes moving and appearing and disappearing, a drivable-area triangle chunk and a synthetic lidar sweep each tick.
  - It runs the full tick sequence (08 §9.6) with a fake step counter, so interpolation, trails and stamps work.
  - Ids use a Driver source byte of 1, never the helper range.

  *As implemented:* the hierarchy follows 08 §4.2:
  - `ego_vehicle` drives a 25 m circle at 8 m/s, with `image_00`, `image_01` (frustums) and `velodyne` (axes, `lidar_points` keeping 3 sweeps).
  - `shadow_vehicle` is a ghost (opacity 0.4) that drifts across the ego's path. Its child `trajectory` is a line strip of its next 3 s.
  - `perception` holds the boxes: cars, pedestrians and cyclists, in three colours. Each lives 2–8 s, and up to two new ones appear per tick while there are fewer than 30.
  - `belief/drivable_area` is a ring of triangles around the track.

  The lidar sweep has 16 rings × 256 azimuths of ground and a wavy wall. The update stamps follow 08 §3.1. The loop's timer runs one tick per `update` at most: a late loop skips ticks rather than bursting (03 §4.2). The demo keeps running after *Reset* and recreates its entities on the next tick. Randomness comes from a seeded `std::mt19937`.
- [x] `--demo-scene` (not in the original list): `parse_command_line` sets `command_line_options::demo_scene`, and `main()` passes it to the controller, which starts the simulation thread with it. Manual check: the Workbench started with `--demo-scene` logs "the demo scene stands in for the Driver", runs, and exits with code 0 and no warnings. Nothing is drawn yet: the meshes come with the representation (12.8) and the frames with the frame loop (12.7).

**Tests** (`test_simulation_thread.cpp`, `[workbench][unit]`):

*As implemented:* the tests drive a `simulation_loop` with a made-up clock and a recording `gui_sink`. A fake representation gives every entity with a display shape a shared triangle mesh, so the snapshots have instances.
- [x] 100 presentation commands within 16 ms give one republish, and the republish keeps the step fields and `world_previous`.

  *As implemented:* after two demo ticks, 100 commands in 10 ms (the loop updating between them) give no republish until 16 ms after the first, then exactly one. The republished snapshot has the same step, times, anchor, and the ego's `world_previous` and `world_current`, which differ from each other. Run with `end_tick` straight after the publish, this test failed.
- [x] *Reset* leaves only the helpers.

  *As implemented:* only helper-category entities are left after the republish. A trail-like helper under `helpers` that represents the ego goes too, and the snapshot has no instances. The demo recreates its entities on the next tick.
- [x] Select and clear move the `selected` flag in the next snapshot.

  *As implemented:* selecting a helper that represents the shadow vehicle flags both. Selecting the ego moves the flag, and clearing removes it.
- [x] The `gui_sink` (a recording fake) gets tree changes after a structural change, the selected entity at no more than 20 Hz, and statistics at 2 Hz.

  *As implemented:* four sections:
  - **Tree changes:** `added` for the helpers group at startup, `added` for the ego after the first tick, `removed` after *Reset*, and nothing but box changes on ticks that only move things.
  - **Selected entity:** over one simulated second of 1 ms updates, with a command every 5 ms, the selected entity arrives 10–21 times, at least 50 ms apart, with its components and properties. After a clear comes `nullopt`, then nothing.
  - **Statistics:** exactly 5 posts in 2 s, 500 ms apart.
  - **Follow target:** the primary vehicle, not re-posted while it moves and turns but re-posted when its extent changes. A selected vehicle takes over, and a selected box doesn't.
- [x] The demo scene runs 1,000 ticks with no debug check firing, and its entity count stays bounded.

  *As implemented:* recorded assertions and the `scene` and `workbench` error logs stay empty. At most 39 Driver entities (9 fixed and 30 boxes) exist at once, and over 100 boxes were removed along the way. Every Driver id has source byte 1, the lidar keeps 3 sweeps, the stamps are at step 1000, and the ego is primary.
- [x] Not in the original list:
  - Visibility toggles reach the snapshot. Hiding the ego, then the object category, clears `visible` on their instances, and boxes created later in a hidden category are hidden too.
  - The time fields: step 0 with an anchor at rest without a scene source, and a tick's step, times and anchor with the demo.
  - Simulation commands log and don't republish.
  - The real thread: the demo ticks, statistics and tree changes arrive, a posted selection reaches the sink, a second thread doesn't fit a one-thread pool, and destroying the thread joins it.
  - `test_workbench_configuration.cpp`: `--demo-scene` on the command line.

## 12.7 Frame loop
12 §3.4, 17 §4, D-98, D-102.

- [x] `rendering/frame_loop.h/.cpp` runs the chain of 12 §3.4 in an `async_scope`:
  1. `when_all(begin_frame(), next_frame_tick(), shared_slot_free())`
  2. `continues_on(parallel)`, then the prepare stage: `prepare_frame`, then `snapshot_buffer::acquire`, then `scene_renderer::render` with the main view (camera from the latest-value state, the ring slot as output) and any screenshot view
  3. `present_to_shared`, then signal `produced` with `n`, then `end_frame`
  4. re-arm the next frame

  In parallel, per frame, `when_reached(produced, n)` publishes `latest_completed` and posts `viewport_item::update()` once (`update_pending`).

  *As implemented:* `avis::workbench::rendering::frame_loop`, free of Qt. The controller creates it once the completion notifier exists, and starts it.
  - **One frame at a time on the CPU.** The GPU still has up to F frames in flight, because `begin_frame` only waits for frame N − F. The tail of each frame spawns the next one into the scope, so there's no loop and no thread.
  - **The prepare stage** runs on a parallel worker after the `when_all`. It calls `prepare_frame` and `retire(completed_index)`, reads the GUI's state, then calls `scene_renderer::render` with one view named `main`. The view has the ring's size and the reserved slot as its output.
  - **The snapshot is held until the frame is submitted,** since the passes read its data while they record. Before the simulation thread's first publish, an empty snapshot is rendered.
  - **Ending a frame:** `end_frame` with the frame's submissions comes first, then `signal_produced` on the graphics queue, which follows `present_to_shared`. Then comes the publish sender.
  - **Without a ring** (the viewport hasn't reported a size yet), the chain only ticks and looks again on the next tick.
  - **Retired rings** (12 §3.3 rule 8) are destroyed with `destroy_released()` at the start of a frame, instead of through a spawned `when_released()`. The chain ticks at least 5 times a second, so this check is enough. It runs only while no publish is in flight, because a publish completes on the completion driver's thread and uses its ring.
- [x] `next_frame_tick()` is an `asio::steady_timer` sender on the IO context. Its rate is the screen's refresh rate (from the window, posted on change), or `render.maximum_fps`, or 5 fps when the window is minimised or occluded.

  *As implemented:* the period is set by `frame_loop::tick_interval`:
  - `render.maximum_fps` replaces the refresh rate when it's set (0 means "match the display", as 11 §14 says);
  - 60 Hz until the window reports a rate;
  - 5 fps while the window isn't visible.

  Ticks are timed from the previous tick, so a frame's own work doesn't stretch the period. A chain that falls behind ticks at once, without a catch-up burst. The controller reports `QScreen::refreshRate` (following `screenChanged` and `refreshRateChanged`). It also reports visibility: a minimised or hidden window, or one Qt doesn't expose (from the window's `Expose` events), counts as not visible.
- [x] GUI → renderer state goes into a latest-value block written by the GUI and read once per frame at prepare: camera, viewport size, debug selection, render settings, picking request and screenshot request (12 §4).

  *As implemented:* setters on `frame_loop`, any thread, behind one mutex: `set_camera` (with the device pixel ratio), `set_debug_blits`, `set_render_options`, `set_display`, and the one-shot `request_pick`, `request_inspection` and `request_screenshot`.
  - `render_options` holds the run-time renderer settings: AO, exposure, tonemapper, TAA and the outline colour. The renderer's setters are called only when they change.
  - The viewport size isn't in the block: it already reaches the rings through `request_resize` (12.5).
  - Until the camera controller (12.12), the controller sets a fixed camera above the demo scene's track. `rendering::look_at` builds it.
- [x] Renderer → GUI: `scene_renderer::debug_information()` at about 4 Hz, plus pick results (task 11.19), pixel-inspector values and screenshot results, through a queued signal.

  *As implemented:* through a `rendering::frame_sink` interface, which the Qt side implements as `ui::renderer_bridge` with queued calls, the same way `ui::simulation_bridge` does for the simulation thread. `frame_debug_information` copies the graph's passes and resources into owned strings, since `graph_debug_information` points into the graph's arena, and adds the loop's counters. The results are polled after each frame and posted only when there are some.
- [x] Errors:
  - A `set_error` from device removal goes to the fatal path (12.16).
  - `transient_memory_exhausted` ends the frame with no submissions and re-arms, with a warning that names the budget (D-98).
  - A stop finishes the current frame. A dropped token ends itself (D-102).

  *As implemented:*
  - **Device loss** calls `frame_sink::fatal_error` once and stops re-arming. Until 12.16, the controller shows it in the startup-error dialog and exits.
  - **A skipped frame** is counted, and at most one warning a second names `upload_memory_per_frame` and `descriptors_per_frame`. The scheduler's own warning has the high-water mark.
  - **Any other error** (a frame that can't be built) is counted and logged at most once a second, and the chain goes on.
  - **`stop()`** requests stop on the scope and waits for it to drain. It polls the RHI's completions itself while it waits, because the GUI thread that normally drives them is the one waiting. It then logs the counters (frames rendered, published, skipped, failed, ticks).
- [x] `retire` on the renderer is called when `begin_frame` recycles a context (task 11.2).

**Tests** (`test_frame_loop.cpp`, `[workbench]` on WARP, with a fake Qt side driving `ring_protocol` from a test thread):
- [x] 100 frames render with a demo-scene snapshot, and the ring sees increasing `latest_completed` values.
- [x] The tick rate follows a configured `maximum_fps` within 10%.
- [x] A fake Qt side that stops picking doesn't stall the loop.
- [x] An injected `transient_memory_exhausted` (a tiny frame budget) skips frames and recovers.
- [x] Stopping drains the scope with no leaked tokens.
- [x] 12.5's manual checklist, now that the viewport shows the frame loop's output.

*As implemented:*
- **The test setup.** The tests run the real `render_system` on WARP, the demo scene on the real simulation thread, and a `gpu_completion_thread` in place of the Qt notifier. The fake Qt side is a test thread. On each wake it attaches to the current ring, picks the newest frame and signals `consumed` from the CPU. Five `[workbench]` cases and one `[workbench][unit]` case (`tick_interval`):
  - 100 frames are published. `latest_completed` never goes back, and every pick is a newer frame. The debug information arrives with the passes and resources copied.
  - The tick rate at `maximum_fps` 20 is measured over 2 s.
  - **A debugger break on Qt's render thread:** Qt picks a frame and never signals its `consumed`. The loop renders 30 more frames on the other two slots, and Qt gets a new frame when it resumes. A Qt that holds *two* unconsumed picks while Avis's latest frame is in the third slot does stall the gate. That's the limit 12 §3.3 already gives (rule 6 holds for one Qt render that hasn't finished), and a stopped render thread can't cause it, since its earlier render's signal is already queued.
  - **The tiny budget:** `render_system_configuration::upload_memory_per_frame`, a new field, set to 16 KiB. On WARP a frame of one view needs 12–14 KiB of constants, and with 64 debug blits it needs more than 20 KiB. Setting the blits skips every frame, each ending with no submissions; clearing them brings frames back. The warning names the budget.
  - **Stopping**, both while frames render and while the gate waits on a Qt that holds every slot. Nothing re-arms afterwards, and `try_begin_frame` gets a frame, so no token was left open.
- **An RHI fix these tests found.** About one run in seven stalled: GPU waits whose fence had already been reached stayed pending until something else woke the completion driver. `completion_tracker::process` gives up when it can't take its lock and leaves the work to the holder (`again_`), but the holder can be `add` or `remove`, which never look at `again_`. A `process` call that gives up now signals the completion event again ([09 §23.4](../design/09-rhi.md#234-d3d12completion_trackerh), step 4).
- **The manual checklist,** run with `--demo-scene` on an RX 7800 XT:
  - The viewport shows the frame loop's output, not Qt's clear colour. The frame is an empty sky until the representation (12.8) gives the demo scene meshes.
  - About 59 frames a second on a 60 Hz display, all published.
  - Four resizes, then maximise and restore: no warnings, no gap in the frames.
  - Minimised for 10 s: 327 frames over about 16 s, against about 900 at full rate, so about 5 fps while minimised. The rate comes back on restore.
  - The app closes in under 200 ms with exit code 0.
  - A debugger break on the Qt render thread wasn't tried by hand. The stall test above covers the same rule.

## 12.8 Representation: system, shared meshes, display shapes, helpers
12 §9, 08 §4.3, §9.2, §9.6 step 4.

- [x] `representation/representation_system.h/.cpp` runs at step 4 of the tick sequence (08 §9.6) and on presentation commands:
  - It visits entities with changed semantic components. It tracks them with EnTT `on_construct`/`on_update` observers on `display_shape`, `belief_geometry`, `lidar_points`, `label`, `trail` and `visibility`, and in the meantime re-runs everything when a setting changes.
  - It creates or updates helper child entities with `mesh`, `material`, `render_options` and `represents { owner }` (task 10). Helpers are created with `represents` up front (task 10's Open points recommend an `entity_description::represents` field).
  - It applies the selection and visibility flags to every instance the entity owns, its helpers included.

  *As implemented:*
  - **Change tracking.** EnTT 4 has no `observer`, so the system connects to the registry's `on_construct`, `on_update` and `on_destroy` signals for `display_shape` and records the entities, deduplicated at the next update. It attaches to the scene on its first `update` and visits every entity that already has a shape. Only `display_shape` is tracked for now; 12.9–12.11 add their components the same way. Writes must go through `emplace`, `replace` or `patch`. A change of `representation.boxes` clears the material cache and re-runs every shape.
  - **`entity_description::represents`** was added (task 10's Open point): `create_entity` emplaces `represents` with the `added` change, so the scene tree never shows the helper.
  - **The flags stay with the simulation loop.** 12.6's loop already sets `selected` and `visible` after step 4 on every helper that represents an entity, so the representation sets neither. It keeps a part's `selected` bit when it rewrites the part's `render_options`.
  - **Detach.** `scene_representation` gained `detach(scene)`, which the loop's destructor calls before its scene goes, so the signal connections never outlive the registry. `simulation_thread` creates a `representation_system` on its thread before the loop; if it can't, it logs an error and runs without one.
  - **`helpers_group_name`** moved to `representation/scene_representation.h`. The loop's `helpers_name` is that constant, and the representation finds the group by it.
- [x] A shared library, created once through the asset cache:
  - the unit cube
  - the unit-cube edge lines
  - the axes lines
  - the grid, a large line mesh, fading by distance through vertex alpha
  - the vehicle proxy from `data/assets/vehicle_proxy.glb`, via task 10's `load_gltf`; the asset is added here (see Open points)
  - the base materials

  The shared meshes are excluded from the budget (12 §9.1).

  *As implemented:* `representation/shared_assets.h/.cpp`. The meshes are procedural (`meshes::unit_cube`, `cube_edges`, `axes`, `grid`, `vehicle_proxy`, `frustum`), so tests can build them without a cache.
  - **The vehicle proxy is procedural**, as the Open point recommends: a body box and a cabin narrowing to the roof (primitive 0), and four wheels (primitive 1, with a shared dark material). It spans [-0.5, 0.5] × [-0.5, 0.5] × [0, 1] and stands on the ground. The part sits 0.3 × length forward of the entity's origin, which is the rear axle (00 §4.1). No glTF asset was added.
  - **The grid** has 1 m lines out to 50 m and 10 m lines out to 200 m on z = 0. Each line is split at every crossing, so the vertex alpha fades smoothly with the distance from the origin. Unlit, vertex colours, blended.
  - **Base materials:** the axes (unlit vertex colours, 2 px), the grid and the wheels. The per-colour materials are in the material cache.
- [x] `shape_representation` follows 12 §9's table:
  - `box`: faces in `world` with a translucent material (blend) in the entity's colour and opacity, plus edges in `overlay` with an unlit material and `boxes.edge_width`
  - `vehicle`: the proxy, with a ghost material when its opacity is below 1
  - `axes` and `frustum` in `overlay`, the frustum built from the angles and range

  The extent is applied to a representation-owned child node, never to the entity's node (08 §4.3).

  *As implemented:* `representation/shape_representation.h/.cpp`.
  - Each part is a helper child named `<owner> · faces` (or edges, body, axes, frustum), with the extent as its scale, clamped to 1 mm.
  - Unchanged parts aren't written, so they raise no update signals. Another shape kind replaces the parts, and `none` or a removed `display_shape` destroys them.
  - A frustum has its own mesh, held only by its part. A change of its angles or range is an `update_mesh`: a new version of the same handle. It looks along +X.
  - Lines, translucent boxes and the ghost don't cast shadows. Boxes are centred on the entity's origin, as the demo places them.
- [x] `helper_geometry`: the grid and the axes gizmo as Workbench helpers under `helpers`. The sun light comes from `visualization.environment`, through `scene::set_environment` (task 10).

  *As implemented:* `representation/helper_geometry.h/.cpp`. The grid (`overlay`) and a 2 m axes gizmo at the origin (`overlay_on_top`) are created and destroyed with `presentation_state::grid` and `axes_gizmo`. Neither is pickable. *Reset* keeps them, since they don't represent anything. 12.6's loop already sets the sun through `scene::set_environment`.
- [x] Materials per colour and opacity are cached by value, so 30 boxes of three colours make three materials.

  *As implemented:* `representation/material_cache.h/.cpp`, keyed by role (box faces, box edges, vehicle, ghost vehicle, lines), linear colour, the opacity where the material is blended, and the line width where it draws lines. The cache keeps one reference per material. It only shrinks when the box settings change.

**Tests** (`test_representation_shapes.cpp`, `[workbench][unit]` on a `scene` and `asset_cache`):
- [x] A box entity gets a face instance and an edge instance, both with `represents`. The face is in `world` with `alpha_mode = blend`, and the edges are in `overlay`.

  *As implemented:* also, both parts are hidden in the tree changes, are helpers whose selection target is the box, and are the snapshot's only instances.
- [x] Changing the extent changes the child node's scale, never the entity's (unit-scale check from task 10).

  *As implemented:* the same parts are rescaled, and the box's world bounds follow.
- [x] A vehicle with opacity 0.5 uses the ghost material.

  *As implemented:* the body and wheels are both ghost, blended at 0.5 and casting no shadows; the solid vehicle keeps its wheel material. Also in this test: axes scale with the extent; a frustum's range change bumps its mesh version on the same handle, and an update with no change doesn't; another kind replaces the parts; removing the shape removes them.
- [x] Hiding an entity clears `visible` on all its instances. Selecting it sets `selected` on all of them.

  *As implemented:* through a `simulation_loop` with the real representation, as the Workbench runs it. Selecting a box flags both its instances. Selecting a vehicle's part selects the vehicle (both its instances) and unflags the box. Hiding the box clears `visible` on its two instances only.
- [x] Destroying the entity destroys its helpers.
- [x] The material cache gives three materials for three colours.

  *As implemented:* 30 boxes give three face and three edge materials. Another opacity adds one face material, and a new edge width rebuilds the edges with it.
- [x] Not in the original list:
  - The grid and the gizmo follow their toggles and sit in their layers, and the grid's vertex alpha fades from the centre to the edge.
  - The demo scene runs 200 ticks with the representation. Every display shape has its parts, every part's owner has a shape, there are 9 materials, *Reset* keeps the grid and the gizmo, and no debug check, scene error or Workbench warning fires.
- [x] Manual (not in the original list): `--demo-scene` shows the grid, the gizmo, the boxes with their edges, the ego, the ghost and the camera frustums, and closes with exit code 0. With the default automatic exposure, lit surfaces look dark: the sky fills most of the frame, as there's no ground yet. With `render.exposure: {mode: manual, ev100: 14.5}` they show their colours.

## 12.9 Representation: belief geometry, lidar, geometry budget
12 §9, §9.1, D-41.

- [x] `geometry_representation`:
  - one mesh per `belief_geometry` chunk, created or updated with `create_mesh` / `update_mesh` (topology, vertex colours, normals)
  - a material from the chunk `style` (colour, opacity, lit or unlit, line width, point size)
  - `points` chunks are progressive, so their vertices are shuffled once when the mesh is built (a fixed-seed shuffle, for reproducibility)
  - a removed chunk releases its mesh

  *As implemented:* `representation/geometry_representation.h/.cpp`.
  - **Each chunk is a helper child** of the entity at the chunk's origin, named `<owner> · chunk <id>`, in the style's layer (`world` or `overlay`), not casting shadows.
  - **Changes are found by an XXH3 hash** of each chunk, since `belief_geometry`'s signals cover the whole component: a `geometry_update` that rewrites one chunk rebuilds only that one, and the same content again rebuilds nothing.
  - **Topologies:** a line strip becomes a line list. Lit triangles without normals get smooth, area-weighted ones. Indexed points draw the vertices their indices name.
  - **Vertex colours replace the style's colour** (its alpha still applies), so a Driver doesn't have to send white to get them.
  - **The shuffle** is a Fisher–Yates on splitmix64 with a fixed seed (`dynamic_mesh.h`), the same on every platform, unlike `std::shuffle`.
  - A chunk whose streams don't match (colours or normals of another count, an index out of range, an incomplete triangle) is logged and not drawn until it changes.
  - The material cache gained a `geometry` role: lit or unlit, blended below full opacity, double-sided, vertex colours, line width and point size.
- [x] `lidar_representation`:
  - one progressive point mesh per kept sweep, at the sweep's sensor pose (a helper node per sweep)
  - colour by `visualization.lidar.color_mode` (intensity, height, ring, uniform)
  - `lidar.maximum_points_per_sweep`, enforced by keeping a random prefix
  - a recolour on a mode change produces new mesh versions (presentation command)

  *As implemented:* `representation/lidar_representation.h/.cpp`.
  - **Sweep helpers live under the `helpers` group**, not under the lidar, so a sweep stays where it was captured while the vehicle moves on. They still represent the lidar: picking a point selects it, hiding the lidar hides its sweeps, and *Reset* removes them.
  - **Points are lit, face the camera and cast no shadows** (point shadows are the renderer's costliest pass, task 11.23).
  - **Colours:** intensity and height (world z, −1 to 4 m) through a turbo-like map without its near-black ends, ring through an eight-colour palette. A sweep without the mode's channel is uniform.
  - **`presentation_state::lidar`** (`lidar_view`: colour mode and point size) holds the scenario's `visualization.lidar`, and the new presentation command `set_lidar_view` changes it in any clock state. A new mode or maximum rebuilds every kept sweep (new versions of the same meshes); a new point size only swaps the material. `simulation_settings::lidar` sets it at startup, until a scenario does (12.20).
- [x] A `geometry_budget` counts the current-version bytes of every dynamic mesh the representation owns (trails included, labels excluded). Before a create or update that would exceed `geometry.budget_mib`, it frees space in the order of 12 §9.1:
  1. drop the oldest sweeps per sensor, down to one
  2. truncate progressive meshes to a prefix, largest first, down to 25%
  3. skip the new geometry, with a rate-limited warning

  When room returns, the reduction is undone in reverse order. The current reduction level (sweeps dropped, prefix fraction, chunks skipped) is reported with the statistics.

  *As implemented:* `representation/geometry_budget.h/.cpp`, a pure planner, and `dynamic_mesh.h/.cpp`.
  - **Every change replans everything.** `representation_system` collects every chunk and sweep (full size, current version, changed or not), and `plan_geometry` says what to build, keep or release. Each plan starts from the full sizes, so the smallest reduction that fits is chosen, and undoing it in reverse order comes for free.
  - **Step 1** drops the globally oldest sweep, keeping each lidar's newest. **Step 2** applies one vertex cap to every progressive mesh, so the largest shrink first; the cap moves in steps of 1024 vertices, so steady pressure doesn't re-version every mesh each tick.
  - **Step 3 is decided first:** only when steps 1 and 2 taken all the way still don't fit, new versions are skipped (chunks newest first, then sweeps oldest first). Steps 1 and 2 then go only as far as the rest needs, rather than leaving everything at its minimum next to a skipped chunk. A skipped mesh that exists keeps its previous version; one that doesn't isn't created.
  - **The order of execution** is releases, then builds that shrink, then builds that grow, so the bytes stay within the budget at every step. If the budget shrinks below what's there, previous versions are released too (counted as skipped).
  - **Prefixes are rebuilt from the components**, which still hold the full data, so no second copy is kept. A new chunk or sweep is built once, and its data is used by the plan that follows.
  - **The reduction level** (`geometry_reduction`) goes out through `scene_representation::statistics()` and a second argument of `gui_sink::statistics_changed`, which `simulation_bridge` keeps for the statistics overlay (12.14). A skip logs a warning at most every 5 s, naming `representation.geometry.budget_mib`.
  - Trails (12.11) join as `budget_kind::trail`. Labels and frustum meshes stay outside.

**Tests** (`test_representation_geometry.cpp`, `test_representation_budget.cpp`, `[workbench][unit]`):
- [x] A triangle chunk becomes a mesh with its colours. A second update of the same chunk bumps the version, and removing the chunk releases the mesh.

  *As implemented:* also, the same content again makes no version, another chunk's change leaves this one alone, and removing the component or destroying the entity releases the meshes. A second case covers a line strip in `overlay` and a chunk with mismatched colours, which isn't drawn.
- [x] A points chunk is progressive, and its shuffle is identical across two runs.

  *As implemented:* both through `build_chunk_mesh` and through two separate scenes; the result is a permutation of the chunk's points.
- [x] Lidar: `retention` sweeps are kept, each at its own pose, and a colour-mode change creates new versions.

  *As implemented:* also, uniform drops the vertex colours, a point size change swaps only the material, `maximum_points_per_sweep` cuts the kept sweeps, a sweep without intensity is uniform, and destroying the lidar destroys its sweeps. A separate case checks the height map's ends against world z.
- [x] Budget, with a 10 MiB budget fed by sweeps and chunks:
  - steps 1, 2 and 3 happen in order, and the budget is never exceeded
  - the reduction level is reported
  - freeing room restores the sweeps and the full prefixes
  - the asset cache's current geometry bytes match the budget's count

  *As implemented:* two lidars of three 1.6 MB sweeps, then a 3.2 MB points chunk (the two globally oldest sweeps go), a 5 MB triangle chunk (down to one sweep per lidar, then the points chunk is cut to a prefix while the sweeps stay whole) and a 4 MB triangle chunk (skipped, and nothing else changes). Removing the chunks one by one brings the skipped chunk in, the full prefix back, then the sweeps. Every stage checks the bytes. Also: a budget lowered under what's there releases meshes, and raising it brings them back; and the planner alone executes releases, then shrinks, then growth.
- [x] Not in the original list: 12.8's demo-scene test now also checks that the demo's sweeps and belief geometry are drawn, within the budget, with 12 materials.
- [x] Manual (not in the original list): `--demo-scene` shows the drivable-area ring, the trajectory ahead of the shadow vehicle and the lidar's sweeps around the ego, with 12.8's shapes, and closes with exit code 0. The first colour map's near-black ends made the demo's points (all near or far) look black, so its ends were brightened. The points still look darker than their colours: they're lit and mostly below a pixel at that distance, so the renderer's shading and TAA decide what's left. Worth a look with the camera (12.12).

## 12.10 Representation: labels and the font atlas
08 §8.1, §8.6, 12 §9, 13 §5.

- [x] Choose the font (08 §8.6, open): a licence that allows redistribution (OFL) and Latin-1 plus `·`, `±`, `°`, `–`.

  *As implemented:* **Noto Sans** (SIL OFL 1.1, no reserved font name), the variable font from `google/fonts` (`ofl/notosans`, commit `8b0a1d0f`) at its default instance, Regular. The source is `tools/data-trace/resources/fonts/NotoSans-VF.ttf` with its `OFL.txt`, so the atlas can be baked again.
- [x] `dt font-atlas` in `tools/data-trace` (13 §5). It bakes the font to `data/assets/fonts/labels.png`, `labels@2x.png` and `labels.json` (glyph metrics: advance, bearing, uv rectangle, plus kerning pairs for the glyph set). The output is checked in, with the font's licence next to it.

  *As implemented:* `data_trace/fonts/atlas.py`, run as `uv run --group fonts dt font-atlas` from the repository root. Its dependencies, Pillow and uharfbuzz, are in a `fonts` dependency group, so the build's `dt shader-manifest` doesn't need them.
  - **Both scales share one layout.** Glyphs are rasterised at 2× on cells aligned to even pixels, and the 1× bitmap is the 2× one reduced by 2, so the uv rectangles in the JSON hold for both. The bitmaps are white with the coverage in alpha.
  - **Metrics** are in 1× pixels at the em size (14 px, the default `pixel_height`), y up from the baseline. Advances and kerning come from HarfBuzz, unhinted: Pillow's Windows wheels have no Raqm, so without it the font's GPOS kerning would be lost. 192 glyphs and 1212 kerning pairs, in a 256 × 128 atlas at 1×.
  - **The glyph set** is printable ASCII, U+00A0 to U+00FF (which holds `·`, `±` and `°`) and `–`. A glyph missing from the font fails the bake.
  - A 4 × 4 opaque block in the atlas gives the background quads their texels, so one material draws a whole label.
  - Tests: `tests/fonts/test_atlas.py` (the metrics, kerning from the font, both bitmaps against the JSON, a missing glyph).
- [x] Load the atlas at startup into the asset cache as a texture with an unlit, alpha-blended material, choosing 1× or 2× by the screen's device pixel ratio.

  *As implemented:* `representation/font_atlas.h/.cpp`.
  - **The controller loads it** (`workbench_root::load_label_font`): `representation.labels.font` found under the working directory or next to the executable, 2× above a device pixel ratio of 1.25 on the primary screen. It goes to the simulation thread in `simulation_settings::label_font`, and `representation_system::create` makes the texture (RGBA8 sRGB, one mip: mips would bleed between glyphs) and the material. A missing or broken atlas is logged, and labels aren't drawn.
  - **`parse_font_metrics`** is strict, like the shader manifest's parser: positions and key paths, a repeated glyph, a uv rectangle outside [0, 1] and kerning for unknown glyphs are errors. JSON is read with yaml-cpp.
  - **PNG decoding** goes through a new public `scene::decode_image` (`avis/scene/assets/image.h`), a thin wrapper over the glTF import's WIC decoder, which stays private.
  - The build copies the atlas and `OFL.txt` to `<bin>/data/assets/fonts/` (target `AVIS_WORKBENCH_FONTS`).
- [x] `label_representation`:
  - adds `label` components per category from `representation.labels.templates`, when labels are enabled for the category (*View* menu)
  - formats the text with `scene::format_label` (task 10)
  - lays out glyph quads in pixels relative to the anchor, plus a background quad
  - caches the mesh by text and style, rebuilding it only when the text changes and at most every 250 ms per label
  - creates a child helper at `anchor_offset` (default: the top of the display shape plus 0.3 m), in `overlay_on_top`, `screen_aligned`, not pickable, with the style's `maximum_view_distance` and a `layer_priority` above the box edges

  *As implemented:* `representation/label_representation.h/.cpp`.
  - **The representation owns the `label` components of Driver entities:** each update gives one to every Driver entity whose category is on in `presentation_state::labels` and has a template, and removes it otherwise. A `label` on another entity is drawn but left alone.
  - **Layout:** the text is centred on the anchor, with the background's bottom edge on it, so the label sits above its entity. The background spans the descender to the cap height (the `H` glyph), not the ascender, which Noto Sans makes tall for accents, plus 4 × 2 px of padding at 14 px. A space advances without a quad, and a codepoint the atlas lacks draws `?`. Text and background colours are vertex colours (sRGB), under one shared material: unlit, blended, double-sided, the atlas times the vertex colours.
  - **Throttling** applies to text changes only: a new label or a new style is built at once. A deferred text is reported by `scene_representation::next_due()`, which the simulation loop folds into its own due time and answers with a republish, so the last value shows even while paused. The time comes from `representation_options::clock` (the steady clock), which tests make up.
  - **Anchor:** the top of the display shape is half the extent's height for a box (centred), the full height for the vehicle proxy and the axes (standing on the origin), and 0 for a frustum or no shape.
  - `part_specification` gained `layer_priority` and `maximum_view_distance`. Labels have priority 1, above the box edges' 0.
- [x] `labels.maximum_count`: only the nearest labels to the primary vehicle are kept; the others' helpers are hidden.

  *As implemented:* by the owner's world position, against the entity with `vehicle::primary` (the origin without one); ties go to the lower id, so the choice doesn't depend on map order. Hidden helpers keep their meshes and lose `instance_flags::visible`; the simulation loop's `visibility` stays its own.

**Tests** (`test_representation_labels.cpp`, `[workbench][unit]`, plus a `[workbench]` render check):
- [x] Layout: `"car 1042"` has eight glyph quads plus a background, advancing by the metrics, with the kerning applied.

  *As implemented:* **seven** glyph quads plus the background: the space advances but has no ink, so it gets no quad. Checked with hand-made metrics (positions, kerning, the background, colours, the pixel offset, the `?` fallback) and with the checked-in atlas (widths from its advances and kerning, quad sizes from its glyphs).
- [x] Rebuild throttling: a speed changing every 100 ms rebuilds the mesh at most every 250 ms, and an unchanged text never rebuilds it (08 §10).

  *As implemented:* over 2 s, rebuilds are at least 250 ms apart; the last value waits, `next_due` names when, and an update then shows it.
- [x] With 300 labelled objects and `maximum_count` 200, the 200 nearest are visible.

  *As implemented:* also, moving the primary vehicle moves the kept set.
- [x] An empty template adds no label.

  *As implemented:* with the anchor, layer, flags and material of a label; the *View* toggle per category; and a destroyed entity releasing its label mesh. Also: the checked-in atlas parses and loads at 1× and 2× with the whole glyph set, parse errors carry their position and path, UTF-8 decoding replaces invalid sequences, and without a font nothing is labelled.
- [x] `[workbench]`: a label renders at a constant pixel height at 5 m and 50 m and isn't drawn beyond `maximum_view_distance` (through task 11's fixture).

## 12.11 Representation: trails and staleness
08 §8.2, §8.4, 12 §9.

- [x] `trail_representation`:
  - adds `trail` components per category from `representation.trails`, and per entity from the tree's context menu (presentation command)
  - gives each trailed entity a helper at the world root under `helpers`, named `<name> trail`, hidden from the tree, holding world-space line meshes in the `overlay` layer
  - blocks of 128 samples: completed blocks are immutable, the newest block is rewritten each tick, the oldest when samples expire from it, and consecutive blocks share their boundary sample
  - a `starts_segment` sample breaks the line
  - trail bytes count against the budget and are thinned with belief geometry in step 3 (12 §9.1)

  *As implemented:* `representation/trail_representation.h/.cpp`.
  - **The representation owns Driver entities' `trail` components**, as it does their labels: each update gives one to every Driver entity whose trail is on (`presentation_state::trail`: its own entry, otherwise its category) and removes it otherwise. An entity switched on from the tree in a category without a duration (`object: 0`) gets `trail_settings`' default of 10 s. A changed duration or spacing is patched in, and the samples stay.
  - **The `<name> trail` helper holds no mesh.** Each block is a child helper of it with its own mesh (a `dynamic_mesh`), since a helper draws one mesh. All of them represent the entity, so picking a trail selects it and hiding the entity hides its trail.
  - **Blocks are aligned to the trail's sample sequence:** block k holds samples k × 127 to k × 127 + 127, so 128 with the shared boundary. `scene::update_trails` writes the samples without signals, so every trail is visited at each update; the samples newer than the last one seen are the new ones, and the rest of the count change is what expired. A block is rebuilt only when the samples it holds change, which per tick is the newest and the oldest. A block left with one sample, or only discontinuities, has no mesh.
  - **Line lists, indexed:** one vertex per sample and a pair of indices per segment, with none into a `starts_segment` sample. Unlit, opaque, in the trail's `line_color` and `line_width` (`material_role::lines`); a new colour or width only swaps the blocks' material.
  - **The budget** plans blocks as `budget_kind::trail` after the chunks and sweeps. A skipped block keeps its previous version, as a chunk does.
  - Vehicles have trails by default (`vehicle: 30 s`), so the demo scene now draws the ego's and the ghost's.
- [x] `stale_representation`, when `representation.stale.enabled` is set:
  - evaluated once per tick over the listed categories
  - an entity whose `update_stamp::latest()` is older than `after_seconds` switches its instances to dimmed material variants (opacity × 0.4, desaturated, one variant per material, cached), and switches back on the next update
  - the tree marker comes through the tree's model (12.14), from a stale flag in the selected-entity and tree data

  *As implemented:* `representation/stale_representation.h/.cpp`.
  - **The simulation time comes with the update:** `scene_representation::update` gained a `time` argument, the time of the snapshot that follows (the tick's, or the last tick's for a republish). Staleness is measured against it at every update, so a republish gives the tick's answer, and the *View* toggle (`presentation_state::stale`) or new settings apply at once. "Older than" is strict: at exactly `after_seconds` the entity is still fresh.
  - **It runs last**, after every other part has written its base materials, and swaps the materials of the entity and of every helper that represents it for their variants; when the entity is fresh again it swaps them back. Labels keep theirs: dimmed text is hard to read, and the label pass rewrites its material each update.
  - **A variant** keeps the base material's settings, with the alpha × 0.4, blended, and the base colour and emissive kept at 30% of their distance from their luminance (`dim`). The cache holds a reference to each variant and to its base, so a stale instance can always go back.
  - **The stale flag goes to the GUI as changes:** `scene_representation::take_stale_changes()` and a new `gui_sink::stale_changed`, posted after the tree changes of the same publish. A stale entity that is destroyed is posted as fresh. `simulation_bridge` keeps the set and answers `stale(id)` for the tree's marker and the inspector (12.14), rather than a field in the scene library's `tree_change` or `reflected_entity`, which don't know the Workbench's settings.

**Tests** (`test_representation_trails.cpp`, `[workbench][unit]`):
- [x] 300 samples make three blocks. Per tick, only the newest and the oldest block get new versions (08 §10).

  *As implemented:* over ten ticks of one sample in and one out, the middle block keeps its version. Also: the helper's name, owner, place under `helpers` and the blocks' layer and parent; world-space positions; a republish rebuilds nothing; the budget's bytes are the blocks'; and the oldest block goes once only its shared sample is left.
- [x] The block boundaries share a sample, so the line has no gaps.

  *As implemented:* the blocks together draw each pair of consecutive samples once.
- [x] A discontinuity splits the line.
- [x] Turning a trail off destroys its helper and meshes.

  *As implemented:* through the category toggle, with an entity trail on an object getting the default duration. Turned on again, the trail starts empty. Destroying the entity destroys its trail.
- [x] Staleness: an object switches to the dimmed variant after `after_seconds` and back on the next update. One variant is created per material, not per entity.

  *As implemented:* ten boxes of one colour make two variants (faces and edges); a vehicle outside the stale categories keeps its materials; a republish keeps them dimmed; the changes name the entities; turning staleness off restores every material. A second case checks `dim` alone.
- [x] Not in the original list: 12.8's demo-scene test now also checks that every vehicle has a drawn trail, with 13 materials, and the other shape tests turn trails off.

## 12.12 Camera controller and picking
12 §5.

- [x] `ui/camera_controller.h/.cpp`. The camera maths sit in a Qt-free `simulation/camera.h` (or `rendering/`) so they can be tested; the Qt part only maps input events.
  - **Free fly:** RMB with WASD/QE to move, the mouse to look, Shift for 4× speed, the wheel to adjust speed.
  - **Follow:**
    - targets the primary vehicle by default, or the selected vehicle
    - uses `visualization.camera.follow`'s offset and lag, with a critically damped spring on the position
    - LMB drag orbits, and the orbit offset is kept
    - the offset is scaled by the target's bounding radius / 2.5 m, clamped to 0.5–4×, from the bounds the simulation thread posts
    - uses the interpolated target pose at render rate, read by the frame loop from the extracted instance of the target's `object_id`, so the camera matches what's drawn (see Open points)
  - Switching modes keeps the viewpoint. When the followed entity is deleted, the camera switches to free fly.

  *As implemented:* the maths are `rendering/camera_rig.h/.cpp`, since the frame loop owns and advances the rig. The Qt part is `ui/camera_controller.h/.cpp`, with the Viewport item forwarding its mouse, wheel and key events.
  - **GUI → rig:** `frame_loop::update_camera(change)` runs `change(camera_rig&)` under the controls' lock. `set_camera` now places the free-fly camera. Each frame advances the rig by the time since the last one, capped at 0.25 s.
  - **The target's pose:** the target itself usually draws nothing (its shape is drawn by helpers), so `simulation::follow_target` gained `pose_instance` and `target_from_instance`. They name the target's own mesh, or its display shape's first part (`scene_representation::pose_part`), and the frame loop reads that instance's interpolated world (`drawn_target_world`). They're re-posted when the instance changes.
  - **Follow:** the offset is in the target's heading frame (yaw only) and looks at a point 1 m above the target's origin, scaled like the offset. The eye and that point each have a spring, which is what keeps the viewpoint when following starts. The radius is half the posted bounds' diagonal. The defaults are 04 §2.2's (`[-8, 0, 3]`, 0.3 s) until the scenario arrives in Part B.
  - **Free fly** starts at 10 m/s, and each wheel notch multiplies the speed by 1.25 (0.5–500 m/s). The pitch stops at ±89°. An RMB drag or a motion key while following switches to free fly.
  - **Losing the target** (the follow target becomes none) switches to free fly. Following before any target holds the camera. The mode is the default `follow`, and `camera_controller::following` is a property for the View menu (12.13), reached as `WorkbenchRoot.camera`.
- [x] **Frame selection** (`F`, or a double-click in the tree) switches to free fly and moves the camera along its view direction until the bounding sphere of the selection's world bounds fills the view with a 1.2 margin, in 0.3 s with an ease-out. An entity with nothing drawn is framed as a 2 m sphere.

  *As implemented:* `camera_controller::frame_selection()` (`Q_INVOKABLE`, for the tree's double-click in 12.14). The narrower of the two fields of view decides, and the ease-out is cubic. "A 2 m sphere" is 2 m across. Its centre is the entity's world position, which the scene library's `reflected_entity` now carries (`world_position`, 08 §9.7).
- [x] **Picking:** a click without a drag posts a picking request with the pixel position (× device pixel ratio). The pick result (`object_id`) is resolved on the simulation thread with `scene::find` and then `selection_target` (task 10), and goes to the selection model. Clicking empty space clears the selection.

  *As implemented:* a click is an LMB press and release that moved less than 4 logical pixels. Until the selection model (12.13), the controller posts `select_entity` or `clear_selection` itself, for the newest pick result.

**Tests** (`test_camera_controller.cpp`, `[workbench][unit]`):
- [x] The spring converges without overshoot.

  *As implemented:* monotonic on every axis over 3 s, and exact over `dt`: one 0.1 s step is ten 0.01 s steps.
- [x] The follow offset scales by 0.5–4× with the radius, clamped at both ends.

  *As implemented:* also through a settled rig: the eye sits at the scaled offset in the target's heading frame. A second case checks that the orbit turns the offset, is kept across targets and stops at 85°.
- [x] Frame selection fits a sphere of radius 5 m at the expected distance for a 60° vertical field of view and a 1.2 margin, and keeps the view direction.

  *As implemented:* 12 m, reached in 0.3 s, at 87.5% of the way half-way in time. Also: a tall view uses the horizontal field of view, and the sphere from bounds or from a position alone.
- [x] Switching modes keeps the viewpoint.

  *As implemented:* both ways, also when the followed entity is lost, and following without a target holds.
- [x] A pick on a label helper selects its owner (through `selection_target`).

  *As implemented:* on the simulation loop with the real representation and the demo scene. The same case checks that the follow target names the ego's shape part, and that the pose read from the snapshot is the ego's world. Not in the original list: free fly's motion, look and speed, and `drawn_target_world`'s interpolation.
- [x] Manual (not in the original list): `--demo-scene` starts in follow mode, runs 10 s with no warnings, and closes with exit code 0. The mouse and keyboard controls haven't been tried by hand yet.

## 12.13 UI shell, selection model, log
12 §6.

- [x] `qml/main.qml` lays out the window of 12 §6: menus, the scene tree, the viewport, the inspector, the simulation bar and the bottom tabs (Log, Render Debug, Driver). The panels can be shown and hidden from *View*, and their layout persists (12.1).

  *As implemented:* an `ApplicationWindow` with two `SplitView`s; `SimulationBar.qml` and `LogPanel.qml` are their own files. *View → Panels* toggles the scene tree, the inspector, the simulation bar and the bottom tabs. `QSettings` (category `layout`) keeps which panels are shown, both splitters (`saveState`) and the bottom tab, next to 12.1's window geometry. The scene tree and inspector (12.14) and the Render Debug (12.15) and Driver (Part B) tabs are `PanelPlaceholder`s saying when they come; the inspector's shows the selected id meanwhile.
- [x] The menus of 12 §6's table are wired to commands. Actions without a backend yet (Driver connection, scenario load and save, Start, Pause, Step, Stop) are disabled, with a tooltip saying they come with Part B.

  *As implemented:*
  - **Working:** *File → Exit*; *Simulation → Reset* (`reset_scene`); *View*: panels, camera mode (follow, free fly, kept in step with the viewport's own switches), *Frame Selection* (`F`, enabled with a selection), grid, axes gizmo, visibility, labels and trails per category, stale entities; *Help → About* and *Open Logs Folder*. The View toggles go through `ui::view_options`, which starts from `presentation_state::from_settings` like the simulation thread.
  - **Part B:** New, Open, Save, Save As, Recent, Undo, Redo, Scenario Settings, Connect Driver, Start, Pause, Step, Stop, Speed, and the simulation bar's controls and speed box.
  - **Not available yet** (later Part A tasks): the screenshots (12.15) and the *Render* menu (12.14, 12.15).
  - A disabled item gets no hover, so the menu's pending entries are `PendingMenuItem`s: enabled for the pointer, drawn at 45% opacity, inert, with the tooltip. The bar's controls are disabled inside an enabled wrapper with a `HoverHandler`.
- [x] `ui/selection_model`: one selected entity id, shared by the tree, the inspector and picking. It sends select and clear presentation commands, and clears when the selected entity is removed (from the tree changes).

  *As implemented:* picking (`camera_controller`) and frame selection go through it, and the scene tree and inspector will (12.14). It keeps the hierarchy from the tree changes, so removing an ancestor clears too, without sending anything (the simulation thread cleared its own selection). To resolve a picked helper to its owner on the GUI side, `scene::tree_change` gained `owner` for hidden helpers (08 §7); selecting an id the tree doesn't have clears. It doesn't adopt the simulation thread's selected-entity updates, so a late update can't undo a newer choice. `simulation_bridge` now emits each batch of tree changes (`tree_changes_received`) for every receiver, instead of keeping them for one `take_tree_changes`.
- [x] `ui/log_model`: an spdlog sink (task 1) feeding a ring of the last 10,000 records into the model, with level, logger and text filters. Faults are highlighted. Driver logs join in Part B (02 §5.9).

  *As implemented:* `log_sink` is added to every logger, current and later, with the new `avis::log::add_output` (and `remove_output`), at the configured levels; task 1's `attach_sink` is a test hook that logs every level. The sink keeps up to 10,000 records between two takes, with the thread's name, and posts one queued take per batch. The filters are `log_filter_model`, a `QSortFilterProxyModel` (minimum level, one logger, text ignoring case). Faults are error and critical, drawn bold on a red band. The list follows new records while it's scrolled to the end. What main() logs before the controller exists stays in the file only.
- [x] The simulation bar shows the time, step and status from the simulation thread's status messages. In Part A it shows "local scene".

  *As implemented:* the status message is new: `gui_sink::status_changed(simulation_status)`, posted at startup and when it changes (each demo tick), with the clock state, `local`, the step, the step count (Part B), the time and the effective speed. `ui::simulation_status_model` formats it: *"t = 7.900 s  step 79  effective 1.00x"* and *"Driver: local scene"*.

**Tests** (`AVIS_WORKBENCH_UI_TESTS`):
- [x] `selection_model` clears when its entity is removed, and doesn't resend the same selection.

  *As implemented:* `test_selection_model.cpp`: each change sent once, a helper selecting its owner (and not resending), an unknown id clearing, removal of the entity or an ancestor clearing without a command, and moves followed.
- [x] `log_model` passes `QAbstractItemModelTester`, its filters work, and the ring drops the oldest records.

  *As implemented:* `test_log_model.cpp`, with the tester on the model and on the filter: the ring at 100 and at the default 10,000, a batch larger than the ring, the roles and the logger list, each filter and their combination as records arrive and drop out, and the sink feeding the model through the event loop. Catch2 (`[log]`): `add_output` reaches existing and later loggers at their levels, and goes with `remove_output` and shutdown. `[workbench]`: the simulation loop's status. `[scene]`: the tree change's `owner`.
- [ ] Manual checklist: every menu entry either works or is disabled with its tooltip.

  *As implemented:* partly checked. `--demo-scene` runs 10 s with no QML warnings and closes with exit code 0, and a screenshot shows the layout: the menus, both placeholders, the viewport, the simulation bar counting steps with "Driver: local scene", and the Log tab with live records. The menus and their tooltips haven't been tried by hand yet.
- [x] Not in the original list: 12.12 left `AVIS_WORKBENCH_UI_TESTS` failing to link (the viewport item calls the camera controller). The target now compiles `camera_controller` and both bridges too.

## 12.14 Scene tree, inspector, statistics overlay
12 §6, 08 §7, §8.4, §8.5.

- [x] `ui/scene_tree_model`, a `QAbstractItemModel`, is built from the `tree_change`s the simulation thread posts:
  - It shows the hierarchy, names, category icons and a visibility toggle (a presentation command).
  - It hides entities marked `hidden` (helpers with `represents`).
  - It shows the stale marker and a search filter (a proxy model).
  - It populates large groups lazily (`canFetchMore`/`fetchMore` past 500 children).
  - Selecting a row selects the entity, and an outside selection expands the parents and scrolls to the row.
  - Its context menu has *Frame selection* and *Show trail*.

  *As implemented:* `SceneTree.qml` is a `TreeView` over `scene_tree_filter_model` over `scene_tree_model`. The category icons are coloured letter badges (Gr, V, S, O, Ge, H). What's under a hidden entity is hidden too. A parent shows 500 children, then 500 per `fetchMore`; the last row shown has a `more` role, and its delegate fetches the next page when it's created. The search shows every child while it's active, so it covers the whole scene. The stale marker comes from the bridge's new `stale_changes_received`. The context menu also has *Visible*. A double-click selects and frames; `camera_controller::frame_selection` now waits for the new selection's posted values instead of doing nothing. Entity ids go to QML as decimal strings (`ui/entity_key.h`): the demo scene's ids are above 2^56, which a QML number can't hold, and the tree's clicks selected nothing until then. Children are listed in the order they appeared.
- [x] `ui/inspector_model` shows the posted `reflected_entity` (task 10): components with fields and units, properties grouped by dotted keys, the update stamps as *"pose: 1.2 s ago (step 1234)"* relative to the current simulation time, and the world bounds. It's read-only and refreshes at the rate posted (≤ 20 Hz) without resetting the view's expansion state (fine-grained `dataChanged`).

  *As implemented:* a tree of sections: *updates* (created, pose, properties, geometry, latest), the components, *properties* and *bounds* (with the world position). The time is the simulation bar's (`simulation_status::time`). An update for the same entity is merged by row keys: changed values are `dataChanged`, new and gone rows are inserted and removed, nothing is reset. Another entity resets the model, and `Inspector.qml` expands it fully. The reflected `update_stamp` component is skipped, since the updates section shows the same thing relative to the time. The header shows the name, the id and a *stale* flag.
- [x] The statistics overlay (*Render* menu) is a QML overlay on the viewport. It shows `scene_statistics` (2 Hz), the representation's reduction level and the renderer's GPU timings (4 Hz).

  *As implemented:* `StatisticsOverlay.qml` over the viewport's top-left corner, toggled by *Render → Statistics Overlay* and kept with the layout (`QSettings`). `ui::statistics_model` formats three sections: the scene (step, entities per category, instances, assets, geometry bytes, labels and trails, the two timings), the representation (budget use, reduction steps or *none*), and the renderer (frames rendered, skipped and failed, the GPU total of the timed passes and the six slowest). The other *Render* entries stay pending until 12.15.

**Tests** (`AVIS_WORKBENCH_UI_TESTS`):
- [x] The tree model passes `QAbstractItemModelTester` under 10,000 random added, removed, moved and renamed changes, and matches a reference tree.

  *As implemented:* `test_scene_tree_model.cpp`, seeded, in batches of 1 to 60 changes, with a tester on the model and one on the search proxy, whose text switches on and off every 1,000 changes. At the end every page is fetched and each parent's children (ids and names) are compared with the reference's. The tester found that `canFetchMore` must be false while rows are being inserted or removed: it fetches during the change, which announced the same row twice.
- [x] Hidden entities never appear.

  *As implemented:* a label helper with something under it, hidden, unhidden, hidden again, the child moved out, and the whole subtree removed with its owner. The random test checks it too.
- [x] Lazy population: a group of 5,000 children fetches in pages.

  *As implemented:* 500 rows, then nine fetches of 500 (one insertion each), the `more` role on the last row shown, a late child waiting for a fetch, `index_of` fetching up to a deep row, and the search fetching everything. Also: the visibility and trail toggles send their commands once, trails fall back to the category, and the stale marker.
- [x] The inspector model keeps the row identity across value updates (no `modelReset`), and formats the stamps relative to a given time.

  *As implemented:* `test_inspector_model.cpp`, with the tester: the formatting of stamps and values, the sections, the dotted grouping and the skipped `update_stamp` component; persistent indexes surviving a value update (one `dataChanged`) and a property coming and going (rows inserted and removed); the stamps following `set_time` in place; another entity resetting.
- [x] Not in the original list: a manual run with `--demo-scene`. The tree lists the scene, a click on a row selects it (outline in the viewport, the inspector filled), a click on the arrow expands, and picking a camera frustum in the viewport expands `ego_vehicle` and highlights `image_01`. The overlay shows live numbers. No QML warnings, exit code 0. The context menu, the search box and the visibility check boxes weren't tried by hand.
- [x] Not in the original list: `avis_workbench_ui_tests -class <name>` runs one Qt Test class. Each class rewrites the `-o` file, so this is how to read one class's output.

## 12.15 Render debug panel and screenshots
12 §6, §6.3, 11 §11, §12.1.

- [x] `ui/render_debug_model` and `RenderDebugPanel.qml`:
  - the passes (queue colour, GPU ms, culled) and resources (qualified name, format, size, aliased) from the renderer's debug information
  - selecting a resource sets the debug selection (mode, channel, range, mip and slice, fullscreen or picture-in-picture)
  - memory statistics (aliased vs non-aliased)
  - Alt+hover sends pixel-inspector requests and shows the value

  *As implemented:* three columns: the passes, the resources, and the selection's controls with the inspector's value. Only the main view's resources the renderer can blit are selectable (`debug_defaults`), and each starts with a mode and range that fit it; a new selection keeps the layout (fullscreen or picture-in-picture). The rows update in place while the graph keeps its names. The inspector also shows its value next to the cursor while Alt is held. *Render → Debug View* shows or hides the selection.
- [x] The *Render* menu toggles AO, TAA and shadows, and sets the tonemapper and exposure. These are render settings in the latest-value block; no snapshot is needed (12 §4.1).

  *As implemented:* `ui/render_options_model` sends `rendering::render_options`. AO off is an intensity of 0 (GTAO's passes are left out); shadows needed a switch in the renderer, `render_options::shadows` → `scene_renderer::set_shadows_enabled`, which gives every view no cascades. *Exposure…* is a dialog: automatic, or a manual EV100 from −6 to 20. The settings start from `render` and aren't written back (12.16).
- [x] Screenshots (12 §6.3):
  - **Viewport (F12):** a request with `include_debug_view`.
  - **Custom resolution (Shift+F12):** a dialog with the presets and the last used value, saved to `screenshots.custom`.
  - **Window with UI (Ctrl+F12):** `QQuickWindow::grabWindow()` on the GUI thread, saved as PNG on a parallel worker.
  - File names follow 11 §12.1 in `screenshots.folder`. The metadata comes from the simulation thread's status (scenario, step, time, Driver id) and the camera.
  - A toast shows *Open* and *Show in folder*, and errors appear as a toast and in the log.

  *As implemented:* `ui/screenshot_controller`, with `ScreenshotDialog.qml` and `Toast.qml`; also a *Screenshot* menu over the viewport and a checkable *Include Debug View*. Changing the custom size or the tick writes `workbench.yaml` back. Part A's scenario name is `demo` or `local` and there is no Driver id. Names that collide within a second get `-2`, `-3`. The window screenshot reuses the renderer's PNG encoder, so its text chunks match, with the frame loop's camera (`screenshot_camera_text`, made public).

**Tests:**
- [x] `AVIS_WORKBENCH_UI_TESTS`: the render debug model maps a debug-information value to rows, and a selection produces the right `debug_selection`.

  *As implemented:* `test_render_debug_model.cpp`, with the tester on both lists: the pass and resource rows (queue, GPU time, culled, format, size, aliased, which are selectable), the memory line, rows kept on an update and reset for another graph, each control's `debug_selection` (mode, channels, range, mip and slice clamped, picture-in-picture), hiding and clearing, unselectable names, the inspector's requests and formatted values. Also the Render menu's `render_options_model`. `test_screenshot_controller.cpp`: names, folders, unique paths, the viewport and custom requests, the saved settings, and the toasts for written, failed and refused screenshots. `test_renderer_shadows.cpp` has a case for the shadows switch.
- [ ] Manual checklist: each screenshot kind writes its file with the expected name, and a custom 3840 × 2160 screenshot completes while the demo scene runs.

  *Partly done:* with `--demo-scene`, F12 wrote `avis-demo-step101-….png` (the viewport, no UI) and Ctrl+F12 `avis-demo-step126-….png` (the 1910 × 1109 window, with the scenario, step, time, camera and render settings as text chunks), each with its toast; Shift+F12 opened the dialog. Enter didn't accept the dialog then and the toast's buttons were hard to read, both fixed after; the rebuilt `workbench.exe` was then blocked by Windows' Smart App Control, so the custom 3840 × 2160 screenshot, the debug view and the Alt inspector are still to be checked in the app.

## 12.16 Error presentation and settings persistence
12 §7, §8.

- [x] Errors:
  - **Startup:** capability, shader and configuration failures each get a modal dialog with the message (file, line and key path for manifests) and the log path, then exit. 12.1 and 12.3 report these; this step gives them one dialog component.
  - **Device lost:** a modal dialog with the log path, then a controlled exit, with an autosave hook for the scenario model (a no-op until 12.20).
  - **The banner:** a non-modal component over the viewport with actions, used by Part B's lockstep failures (12.19).

  *As implemented:* `ui/fatal_error_dialog` is the one dialog: a native message box with a title per kind (configuration, capability, shaders, other startup failures, device lost). It isn't QML, because Qt Quick shares the renderer's D3D12 device, so after a device loss a QML dialog may not draw. `main()` uses it for the command line, `workbench.yaml` and the runtime; `ui/error_reporter` uses it for the rest. The reporter takes the first fatal error, autosaves for a lost device (logs *"no scenario to autosave"* until 12.20), then shows the dialog and calls `QCoreApplication::exit(1)` from the event loop. `render_system`'s destructor needed to catch `rhi::device_lost` from `wait_idle`: without that, the exit after a device loss aborted (exit code 3). The banner is `Banner.qml` over the viewport, fed by the reporter (`show_banner`, actions that hide it, then run). Debug builds have a *Debug* menu with *Remove Graphics Device* and *Show Test Banner*. The RHI gained `render_hardware_interface::remove_device_for_testing` (09 §20.4).
- [x] Settings: recent files, the last Driver and UI preferences are written back to `workbench.yaml` on exit and on change. Window geometry goes in `QSettings`.

  *As implemented:* `ui/configuration_store` holds the configuration and writes it 500 ms after a change and on exit. The Render menu goes back into `render`, with new `ao.enabled` and `shadows.enabled` keys. The View menu goes into a new `ui.view` (`representation::view_toggles`), which the View menu and the simulation thread start from. The screenshot settings use the store too. Recent files: `add_recent_file` caps at 10 and de-duplicates (normalised, case-insensitive); *File → Recent* lists them with *Clear Recent Files*. Adding to the list waits for the scenario model (12.20). The last Driver has a setter for Part B. Window geometry and panel layout were already in `QSettings` (12.13).
- [x] `grep -rn "d3d12\|ID3D12" apps/workbench --include=*.cpp --include=*.h` returns only `ui/viewport_renderer.cpp` (12 §3.2).

  *As implemented:* `main.cpp` and `viewport_renderer.h` matched through the name `enable_d3d12_debugging`, now `enable_graphics_debugging`. The forced removal goes through the RHI, so no D3D12 is needed in the app.

**Tests:**
- [x] Manual checklist:
  - starting with the shader directory removed shows the shader dialog
  - a forced device removal (`ID3D12Device5::RemoveDevice` behind a debug-only menu entry) shows the fatal dialog and exits cleanly

  *As implemented:* with `render.shader_directory` pointing at a missing folder (the same failure as a removed directory, without touching the build): *"The renderer's shaders could not be loaded"*, naming `manifest.yaml`'s folder and the log; exit code 1. *Debug → Remove Graphics Device* with `--demo-scene`: the log has the removal, *"no scenario to autosave"*, then the dialog *"The graphics device was lost"*. After OK, the frame loop stopped, the render system shut down and the exit code was 1. Also checked by hand: a malformed `workbench.yaml` shows *"The configuration could not be loaded"* with `bad.yaml:2:24: render.shadows.cascades: …` and exits with 1; *Show Test Banner* shows the banner; Render → Shadows and View → Grid, turned off, were written to `workbench.yaml` and were still off in the next run.
- [x] `[workbench][unit]`: recent files are capped at 10, de-duplicated, and survive a save and load.

  *As implemented:* in `test_workbench_configuration.cpp`: the cap, a repeated file moving to the front (matched without case or `.`), a hand-written list capped and de-duplicated on load, and a save and load with a non-ASCII path. Also `ui.view` (absent by default, defaults for missing keys, the category lists, rejected values) and the new `enabled` keys in the round trip. In `AVIS_WORKBENCH_UI_TESTS`, `test_error_presentation.cpp` covers the classification, the dialog's text, the fatal order (autosave, then dialog, then exit 1), the first error winning, the banner, and the store (a burst written once, flush, a failed write kept pending, recent files on disk). `test_render_debug_model.cpp` checks `render_options_model::apply_to` and a restart from what it wrote.

## Part B — World and hosts (milestone 1)
Starts once [task 13](13-network.md) (network, catalogues, fake World and fake host), [task 14](14-simulation-core.md) (simulation core, pause on marker) and [task 15](15-scenario.md) (run files) are done; 12.24 also needs [task 16](16-geo-and-world-assets.md) (tile import with `AVIS_face_attributes`). Each step lists the pieces it uses. Everything here is milestone 1 (00 §3): the World's mesh, lidar, `ideal_objects`, debug layers, signals, the timeline and pause on marker. Camera panels, camera sensor checks and textured tiles are milestone 2 ([task 22](22-milestone-2-cameras.md)).

```mermaid
flowchart LR
    b1[12.17 Scene stream<br/>per source] --> b5[12.21 Tick loop,<br/>clock, failures]
    b2[12.18 Endpoints,<br/>discovery, binding] --> b3[12.19 Lockstep<br/>coordinator]
    b3 --> b5
    b4[12.20 Sensor observer:<br/>lidar, objects] --> b5
    b5 --> b6[12.22 Run history:<br/>timeline, plots, logs]
    b5 --> b7[12.23 Debug layers]
    b1 --> b8[12.24 Tile cache,<br/>world tiles]
    b5 --> b9[12.25 Run editor]
    b3 --> b10[12.26 World and<br/>host panels]
    b2 --> b11[12.27 Local processes]
    b8 --> b12[12.28 Capture,<br/>lidar sensor check]
    b9 --> b13[12.29 Docs]
    b10 --> b13
    b11 --> b13
    b12 --> b13
    b6 --> b13
    b7 --> b13
```

**Order.** The scene stream (12.17), the endpoints and coordinator (12.18–12.19) and the sensor observer (12.20) are independent and meet in the tick loop (12.21). The tile cache (12.24) needs only the scene stream. The end-to-end run with a real World and Driver Host is task 21.6.

## 12.17 Scene stream per source
02 §6, §7.3, 03 §4.3, 08 §3.1, §8.4. Uses task 13: the scene stream messages (13.10) and subscribers (13.3).

- [x] `simulation/scene_stream.h/.cpp` subscribes to the World's scene topics and each bound host's (02 §3) and stages messages **per source, by stream sequence**, from the network's lock-free queue; messages for future steps stay staged; duplicates from a retry are dropped by sequence.
  - *As implemented:* `scene_stream` stages and commits, `scene_applier.*` writes the scene; they meet in 12.21. The subscribers' handlers read a frame's header, copy it and queue it under a mutex (a swap on the simulation thread's side, like `command_queue`; 12 §4 said lock-free). The simulation thread decodes. `subscribe` declares one subscriber per channel, which fixes the message type and the source, and the World's `objects/{host_id}` keys, whose records use the World's sequence.
  - A sequence that's staged is replaced, not dropped: a retry's duplicate is the same message, and a late message of the run before gives way. A message inside a step's range with another `step_index` is dropped and counts as missing.
  - `begin_run` starts every source at sequence 0, `restart_host` one host (its `load`).
- [x] **Commit of step `k`** when the `step_result` has arrived and every sequence of every source range in `sources[]` is in, plus the ranges of the lidar keys currently shown in 3D (12.20); arriving messages count as activity for the coordinator's inactivity timer (02 §7.3). A missing sequence with nothing arriving for `communication_timeout` is `stream_incomplete`.
  - *As implemented:* `check(result, reply_at, now)` gives `waiting`, `complete` or `incomplete`; the coordinator (12.19) turns `incomplete` into `stream_incomplete` and gets its activity from the `arrived` callback and `last_arrival()`. `describe_missing` names the first missing message for the banner. `take(result)` gives the messages in order. The lidar ranges come in through `commit_condition`, which 12.20's observer implements.
  - A message that can't be read (its header, payload, type, or 13.10's checks) isn't staged; `check` fails with a protocol error once when the step misses it, and a retry's copy heals it. Ranges that can't be are protocol errors: the World isn't first, an unknown or repeated source, or not from the source's next sequence on.
- [x] **Apply** (03 §4.3 step 1) source by source in `sources[]` order (the World, then hosts by index), each in sequence order, through a `streamed_entity_index` (`entity_id → entt::entity`) following 08 §3.1's table: `entity_update` creates with `identity`, `streamed_entity` (category, flags, layer), `display_shape` (including `mesh_asset`, resolved by hash to the host setup's glTF the Workbench read, 02 §6.2), the local pose and `vehicle` or `sensor`; deletes remove the subtree and every destroyed id; `transform_update` and `vehicle_state` call `set_local` with the discontinuity flag (a non-root vehicle is a `protocol_error`); `entity_properties` updates `properties` (numeric values also go to the run history, 12.22); `geometry_update` updates `belief_geometry`; `world_tiles` creates the `world_tile` entities under the `world` group with their anchor transforms (12.24); `timeline_event` goes to the run history and contacts also set `collision.*`.
  - *As implemented:* `scene_applier::apply` returns what isn't scene: events (12.22, 12.21's pause on marker), numeric properties as signals, `ideal_objects` records (12.20), the sun (12.24) and the problems.
  - **Problems** are what only shows against the scene: an unknown entity, a taken id, an id of another source, a parent that can't be, a state of something that isn't a vehicle. That part is skipped, the rest is applied, and the step counts as committed: a retry would bring the same content. 12.21 pauses with `protocol_error`. A non-root vehicle is found when its message is decoded, before anything is applied. An entity that went with its parent isn't a problem: the World's delete is ahead of what a host sends in the same step.
  - A source may create, move, delete and draw its own ids. A host may also set properties of its own vehicle and create children under it.
  - A sensor's `sensor_kind` follows from its `sensor.kind` property, as `entity_update` has none. `collision.*` needs nothing here: the World publishes the properties (05 §7.3), so 08 §3.1 is corrected.
  - **World tiles** get ids in the helper range and no `streamed_entity`, so *Reset* keeps them; the next run's replace them. A tile's node is its origin in its anchor's axes, placed in double, and its bounds are relative to it. The `filled` and `changed` flags come with the meshes (12.24).
  - **The scene library had iteration 1's types** and got 08 §9's: `streamed_entity` (with `layer`) for `driver_entity`, the categories `actor`, `route` and `world_tile`, `shape_kind::mesh_asset`, `world_tile`, and `labels` of a chunk. The settings file, the View menu, the tree's badges and the statistics know the categories.
  - **`mesh_asset` is drawn** (no other step had it): `representation/gltf_models.*` loads the file once per hash through `load_gltf` with the expected hash, off the simulation thread; `representation_system::next_due` has the loop look again every 16 ms while one loads. Until then, and when it can't be loaded, the vehicle proxy is drawn. One part per node with a mesh.
- [x] `update_stamp` for every message (08 §8.4); a host's entities are cleared when its `load` succeeds (02 §5.8), and every streamed entity at the start of each run.
  - *As implemented:* `scene_applier::clear_host` and `begin_run`. `destroy_streamed_entities` is shared with *Reset*.
- [x] The demo scene (12.6) stays as an alternative source with `--demo-scene`.
  - *As implemented:* unchanged; the simulation loop doesn't use the scene stream until 12.21.

**Tests** (`test_scene_stream.cpp`, `[workbench][unit]`, scripted message sequences for two sources):
- [x] Each message kind produces the expected components and stamps; a `mesh_asset` display resolves its hash.
- [x] A step commits only when both sources' ranges and the shown lidar range are complete, in any arrival order; the World's messages are applied before the host's.
- [x] Out-of-order sequences within a source are applied in order; duplicates are dropped; messages of step `k + 1` wait.
- [x] Deleting a vehicle removes it, its sensors and the host's children under it, and their index entries.
- [x] A discontinuity reaches the scene's jump handling.

*As implemented:* 21 cases in `test_scene_stream.cpp`, one of them over a loopback session (`[network]`), and 4 for `mesh_asset` in `test_representation_shapes.cpp`. Also covered: silence and `stream_incomplete`, damaged messages, impossible ranges, problems, leftovers of another run, and *Reset*. Not covered: a real World's or host's stream (12.21, task 21).

## 12.18 Endpoints, discovery and binding
02 §2, §5.2–§5.4, 12 §6.2, A-96, A-97, A-98. Uses task 13: sessions, scouting, queries, liveliness, the catalogues.

- [x] `simulation/simulation_endpoint.h`: `world_endpoint` (describe, connect, disconnect, load, step, unload, asset) and `host_endpoint` (describe, connect with `as_host_id`, disconnect, load, unload, layers), as senders; `zenoh_endpoints.*` implements them; tests use the fakes of task 13.13 through the same interfaces.
  - *As implemented:* the senders are `avis::any_sender_of<Reply>` (new, `avis/any_sender_of.h`, 07 §4.1). A `host_endpoint` is a host in one slot: its `as_host_id` is fixed when it's made. Every request but `step` and `asset` is sent again on `no_reply`, every 50 ms for 2 s (02 §1), since a session's queryables reach the Workbench a moment after `connect`.
- [x] `simulation/discovery.*`: `scout` (1 s), connect to every replying peer's locators, `describe` on `avis/world/*/rpc/describe` and `avis/host/*/rpc/describe`; results with id, machine, version, catalogue (worlds or models), API versions, debug mode, binding; **duplicate ids** (two Zenoh ids reporting the same World or host id) shown as a conflict and not bindable (A-97); *Refresh*.
  - *As implemented:* `discover(session, options, stop)` blocks, since `session::connect` does, and runs on the connection thread. It scouts, waits up to 2 s for the links, and repeats the describes for up to 1 s while a linked node hasn't answered, so another Zenoh program on the network costs that second. What can't be found out is a line in `problems`. Describes go through `session::query_all` (new in the network layer, 13.4's open point).
  - **A bug in the network layer, fixed here:** an empty `zenoh.listen` was written to Zenoh as "no endpoint" instead of keeping its default, so a World or host with the shipped configuration had no locator, and no Workbench could find it. Empty `connect` and `listen` are now left out; a scouting test covers it.
- [x] **Binding**: one World and, for each host id the open scenario names, one host; `connect` with the session id (16 hex characters, generated at startup) and `as_host_id`; refuse a different protocol major and a host whose `world_host_api_major` differs from the World's; a host whose scenario slot changes (another scenario, an edited id) is disconnected and reconnected in `stopped` (A-98).
  - *As implemented:* `simulation/session_binding.*` has the rules, over an endpoint factory, so they're tested without a network. `simulation/connection_thread.*` runs it on an application thread of its own (the Workbench has 2): it opens the network session with the first command that needs it, declares `avis/{session}/workbench`, and publishes a `connection_state` for the GUI and the coordinator. At exit everything is disconnected, within 2 s.
  - **A new slot for a displaced host:** the one it was in last (`ui.last_hosts`), else the one at its old position, else the first free one; without one it's disconnected.
  - **Binding a World** that speaks another World–host API major disconnects the hosts that don't match it, and says so.
  - **A refresh** drops a bound process that answers without this session (it restarted). One that doesn't answer stays bound: that's the coordinator's to judge (12.19).
  - Connections change only while the simulation is stopped (`set_simulation_stopped`, which 12.21 calls).
- [x] At startup a background scout rebinds the last used World if it's available and unbound (or local processes start, 12.27); once a scenario is opened its hosts are bound from the last used ones when available. `configuration_store` keeps them (`ui.last_world`, `ui.last_hosts`, replacing `last_driver`).
  - *As implemented:* `ui.last_world` and `ui.last_hosts` (the scenario's id → the host's own). Without a last World, and with `--demo-scene`, the Workbench stays off the network until *Connect* is opened. `connection_thread::set_scenario_hosts` binds the hosts; 12.25 calls it when a scenario is opened or a host is renamed. `workbench.yaml`'s `zenoh` section replaces the unread `network`; it's parsed with 13.2's reader and written back as it was.
- [x] `ConnectDialog.qml` lists Worlds and hosts with their details, conflicts and bound state; *Refresh*, *Connect*.
  - *As implemented:* with `ui/connection_model.*`. One World is picked, and a host per scenario host; deselecting disconnects. *Simulation → Connect…* replaces *Connect Driver…*. The status lights are 12.21's.

**Tests** (`test_discovery.cpp`, `[workbench]`, loopback with fake World and fake hosts): two fakes are found and described; a duplicate World id is a conflict; a bound fake reports its session; connect with `as_host_id` binds the host under the scenario's id; a World–host API major mismatch is refused; renaming a host in the run document reconnects it.

*As implemented:* 18 cases in `test_discovery.cpp`: discovery, endpoints, binding and the connection thread over loopback, binding's rules with scripted endpoints, and one with multicast scouting (skipped without it). The renaming is tested as a changed list of scenario hosts, since nothing connects the run document to it until 12.25. Also `test_any_sender_of.cpp`, a `query_all` case in `test_network_query.cpp`, and `test_connection_model.cpp` (UI tests). **By hand** (2026-12-01, Debug, one machine): a real World and Driver Host with the shipped configurations were found by multicast scouting; the last used World was bound at startup and unbound at exit; the dialog listed both with their catalogues.

## 12.19 Lockstep coordinator
02 §5.5–§5.8, §7, §8, §8.1. Uses task 13's query sender and liveliness, task 15.9's protocol mapping.

- [x] `simulation/lockstep_coordinator.*`, holding one `world_endpoint` and a list of `host_endpoint`s (a second host is a second entry, not new code):
  - *As implemented:* a plain object on the simulation thread, like `simulation_loop`: `load(run_request)`, `step(step_request)` and `unload()` carry out `tick_controller`'s `send_load`, `send_step` and `send_unload`, and `update(now)` returns events for its reports (12.21): `load_finished` (ok, `step_count`, every diagnostic as a `load_problem`, the replies), `step_completed` (the result; the caller takes its messages from the scene stream), `step_failed` (a `lockstep_failure`, the World or host, the text; `kind_of` gives `tick_controller`'s failure or fault) and `unload_finished`. `next_due()` is when a timer needs `update` again. The endpoints' completions and the watches queue under a mutex and call `wake`; `update` drains until nothing is left, so replies that come at once are handled in the same call.
  - **Load:** `run_request` is the World's request and each host's, in scenario order. The coordinator sets `host_index` and `debug_mode` (from the describes, `lockstep_peers`), and in each host's request `world_id`, `timestep_ns`, `step_count`, `run_frame`, `vehicle_entity` and `initial_state` from the World's reply, matched by host id. It calls `scene_stream::begin_run`. `load_finished` comes once every host has answered; the first refusal names the process. A host entry missing from the World's reply is a protocol error.
  - **Inactivity:** a load or a step without its reply fails after `communication_timeout` without a reply, `world_status`, `host_status`, scene stream message (`scene_stream::last_arrival`) or `note_activity()` (12.20's samples). Once the reply is in, `scene_stream::check` times the stream. Not while the World is in debug mode, nor during the hosts' loads while one is. A `query_timeout` (the 60 s backstop) while things still arrive sends the step again, and the World holds it (02 §7.1). `long_step_text` gives *"Waiting for host-a: advance, 12 s"*, *"Waiting for host-a (debug mode), 42 s"* or *"World: sensors, 3 s"* after `long_step_notice`; `statuses()` gives a `process_state` per process for the lights.
  - **Failures:** step statuses map onto `lockstep_failure`: `host_unresponsive`, `not_ready`, `out_of_order`, a reply for another step, one that can't be read and a failed query (`request_failed`) are failures; `host_fault`, `host_lost`, `data_error`, `world_fault`, a lost World and a refused load are faults, after which only `load` or `unload` is accepted.
  - **Late results** after a failure are still taken: a step that completes after it is `step_completed` with `late`, at once, so the paused view shows it and *Retry* (`tick_controller::retry`) sends nothing. A `step()` of the failed step is the retry: sent again unless the late reply is already in (and its stream isn't what failed).
  - **Reload** is `load()` again, which forgets what's in flight (a generation number drops later replies). On *Stop* `unload()` sends `unload` to the World and every host in parallel. **Disconnect at exit** stays the connection thread's (12.18): `disconnect` unloads implicitly (02 §7.1).
  - **load order** (02 §7.2 rule 4): `load` to the World (with the hosts' debug modes, a 10 min backstop and `world_status` as activity), then `load` to every host **in parallel** with what the World's reply provides (run frame, vehicle entity, initial state, host index, seed); diagnostics of both join the problems list; `load_completed` to the tick controller once every host replied `ok`
  - `step(k)` with **one in flight**; the **inactivity timer** (02 §7.2 rule 5): restarts on every `world_status`, scene stream message, sample of the step and the reply; silence for `communication_timeout` (5 s) → `unresponsive`; `long_step_notice` (2 s) → the status bar shows what `world_status.waiting_for` says, and the simulation stays running; a World or host in debug mode never times out (02 §8.1); Zenoh's 60 s query timeout is a backstop only
  - **failures** of 02 §8 classified for the banner: World silent, `stream_incomplete`, `host_unresponsive`, `host_fault`, `host_lost` (the host's session token), the World's liveliness lost, `protocol_error`, `data_error`, `world_fault`; **late results** after a pause on silence are kept, so *Retry* commits without re-sending (02 §8)
  - **retry** re-sends the same step (the World re-sends only the silent host's phase, 02a §3.5); **reload** sends `load` to the World and every host again (restart at step 0); `unload` and `disconnect` on *Stop* and exit
- [x] Liveliness watches on the World's and each host's session token, and *available (stale)* when a lost peer reappears (A-16).
  - *As implemented:* `simulation/lockstep_watches.*` subscribes to `world_status` and each host's `host_status`, and watches the World's token (`avis/world/{id}`) and each host's session token, and forwards them to the coordinator's `report_*` calls. A lost World or host faults a loaded run (`world_lost`, `host_lost`), also between steps (`step_failed` without a step); in debug mode it reads *suspended?* and nothing fails. One that was lost and comes back reads *available (stale)* until the next load.

**Tests** (`test_lockstep_coordinator.cpp`, `[workbench]`, loopback with the fake World and fake hosts, the scenarios of 13 §6):
- [x] load order (World, then hosts, then step 0; `not_ready` before), 100 steps and unload succeed
- [x] a fake World that waits 20 s for a host while sending `world_status` doesn't fail; one that goes silent fails after `communication_timeout`; 30 MB trickled over 10 s doesn't fail
- [x] `host_unresponsive`, then *Retry*: only the silent host's phase is re-sent and the step commits
- [x] a late result after a pause on silence commits on *Retry* without re-sending
- [x] host liveliness lost → `host_lost`; a host in debug mode never times out and a lost token reads *suspended?*

*As implemented:* 9 cases in `test_lockstep_coordinator.cpp`, 8 over loopback (`[workbench][network]`) with the Zenoh endpoints, the scene stream and the watches, and one with scripted endpoints (`[workbench][unit]`). Time limits are scaled down: a communication timeout of 400 ms, 100 ms heartbeats, a 2 s wait for a host (20 s), 3 MB trickled over 2 s after the reply (30 MB over 10 s). Also covered: a refused load and its message, a step out of order, a retry held while the World is still silent (the step runs once), a host fault that needs a reload, the World's liveliness, a World in debug mode, a reply for another step, a failed query. *Retry* after `host_unresponsive` is sent once the host has finished; sent while it still computes, the World finds it silent again. The "late result commits on *Retry*" test checks that it completes as soon as it's in, and that nothing is sent again.

## 12.20 Sensor observer: lidar and objects
12 §11.1, 02 §7.3, 02a §5, §6.3, D-238.

- [x] `simulation/sensor_observer.*`: for each lidar sensor the World reported in a host's `load` reply (02 §5.8), a subscriber on its key when the sensor is **shown** (opt-in per sensor, from the host panel or the sensor entity's context menu; a shown lidar **holds the commit**, 02 §7.3); samples are staged by sequence and, on commit, pushed into the sensor entity's `lidar_points` with retention (03 §4.3 step 2); colour by intensity, height, ring or **label** (`visualization.lidar.color_mode`; `label` colours by the class table, task 16.3).
  - *As implemented:* `set_sensors(host, load reply's sensors)` keeps the host's lidars (cameras and GNSS/IMU are for later) and subscribes the shown ones on the key the World gave. `show(scene, host, name, shown, first_held)` is the opt-in: the choice is kept by host and sensor name, across loads and before a host's first one. A lidar shown during a run holds from `first_held`, the first step not sent yet, since a step already sent may have published its sample before the subscriber existed; earlier steps still take what's in. Hidden, it's unsubscribed and its sweeps are cleared at once.
  - The observer is the scene stream's `commit_condition`: `complete` checks every shown lidar's range of `step_result.sensor_ranges`. `commit_condition` gained `last_arrival` (samples restart the wait for `stream_incomplete`, like stream messages) and `describe_missing` (*"sample 4 of host-a's lidar 'velodyne'"*, plus why it can't be read). A sample of another step in the range is a leftover of the run before: dropped and still waited for. One that can't be read is waited for (a retry publishes it again), and `apply` reports it.
  - `apply(scene, result)` (03 §4.3 step 2) pushes the step's `ok` and `degraded` samples into the sensor entity's `lidar_points` with `retention` (an option, 1 by default; there's no `workbench.yaml` key yet). `no_data` and `unavailable` keep the last sweep. The sensor entity is found by the World's names (05 §9): the subscription's name under `{host_id} vehicle`, or `{host_id} {name}` at the root. A missing entity or a bad sample is a problem returned, not a failure. `scene::parent_id` was added for the lookup.
  - Colours: `lidar_color_mode::label` colours by class group (one hue per group of 04a §5, shades per class, grey for an id the table lacks); `lidar_sweep` gained `labels`. `make_lidar_view` turns the scenario's `visualization.lidar` into the view's settings.
- [x] The `objects/{host_id}` records (`ideal_objects` requests and answers) are part of the World's commit range; drawn as boxes around the vehicle by a Workbench-side toggle per host (*View → Debug layers*, host panel) that sends nothing (12 §11.1).
  - *As implemented:* `apply_objects(scene, applied_step.objects)` replaces the last step's records; `show_objects(scene, host, shown)` is the toggle, which draws the last step's at once. The boxes are one lines chunk of `belief_geometry` (coloured by `origin_type`) on a helper named `{host_id} objects` that represents the host's vehicle (picking a box selects it): under the vehicle for answers in the `vehicle` frame, at the root for the `run` frame. Wiring the toggle to *View → Debug layers* and the host panel comes with them (12.23, 12.26).
- [x] The lidar representation (task 12.9) takes the sensor-frame points and the sample's sensor pose.
  - *As implemented:* `lidar_sweep` already had the sensor-frame positions and the world pose (12.9); the observer fills them from the sample header's `sensor_pose` and `capture_time_ns`, and copies the intensity, ring, colour and label channels.

**Tests** (`test_sensor_observer.cpp`, `[workbench][unit]`): a shown lidar's range holds the commit and a hidden one doesn't; points land in the sensor entity's `lidar_points` with the sample pose; `ideal_objects` answers become boxes only with the toggle on.

*As implemented:* 6 cases: holding and releasing the commit (a sample not of the step, one that can't be read, a hidden lidar), the same through `scene_stream::check` (a sample restarts the wait), sweeps with the sample's pose, retention and channels, showing mid-run and across loads, the boxes per frame with the toggle, and the label colours.

## 12.21 Tick loop, clock and failures
03 §3–§5, 12 §4.1, §6, §7. Uses task 14's `tick_controller` and `pause_set`.

- [x] The simulation thread runs 03 §4.2's loop with `tick_controller`'s actions wired to the coordinator: `send_load`, `send_step`, `send_unload`, `publish_snapshot` and `republish`, `wake_at`.

  *Checked against task 14 (14.8):* `tick_controller` has one method per command and per report, each returning `result<tick_actions>` (a refused call changes nothing, so the UI can race with state changes). The wiring:
  - **Commands:** *Start* → `start(validation, delta_time, wall_now)`, with the run-file checks as the validation; *Pause*, *Resume*, *Step* → `pause`, `resume`, `single_step`; *Retry step* → `retry`; *Stop* → `stop`; *Reload run* is `stop` then `start`; the speed control → `set_scale(time_scale, wall_now)` (`time_scale::from_double` or `finite_time_scales`); *Pause On* and a new run's `pause_on` → `set_pause_set` (`pause_set::resolve` of the configured and the scenario's lists).
  - **The coordinator's reports:** `load_completed(ok, step_count, wall_now)` after the World's and every host's `load`; `step_committed(k, wall_now, markers)` after `apply_result(k)`; `step_failed(failure | fault, message, wall_now)`; `end_of_data(k, wall_now, markers)` for the last step. A host fault is a `fault`, which refuses resume, step and retry.
  - **Each loop iteration** calls `update(wall_now)`, and each presentation command `presentation_changed(wall_now)`. The wait's timeout is the earliest `wake_at`.
  - **`tick_actions`:** `state_changed` (the new clock state, for the simulation bar), `send_load`, `send_unload`, `send_step { step, simulation_time, delta_time }`, `publish_snapshot { step, anchor }` and `republish` (the anchor for the snapshot), `wake_at`.
  - **Not in the controller:** the simulation thread binds a `virtual_clock_state` to `simulation_clock` on its thread and calls `set_committed(t_k)` at each commit (03 §2), and `reset()` at each start. The round trip for `max`'s first sample is measured by the controller itself (send to commit), so the coordinator doesn't report it.
  - *As implemented:* `simulation_loop` holds the `tick_controller`, a `scene_applier` and the `lockstep_run` that *Start* got from the `run_provider` (`simulation/lockstep_run.h`). `network_run` is the coordinator with its scene stream, sensor observer (as the stream's commit condition, its samples as the coordinator's activity) and watches; tests script their own. The run's `wake` ends the thread's wait (`command_queue::wake`). Each `update` hands the run's events to the controller, then calls `controller.update`; `next_due` includes the controller's `wake_at` and the run's timers. New commands: `retry_step`, `reload_run`, `set_pause_on`. A refused call is logged. Presentation commands keep the loop's own 16 ms coalescing (it also covers the representation's deferred work) instead of `presentation_changed`, and a republish uses the controller's anchor. The lockstep types the GUI needs (`lockstep_failure`, `process_state`, `run_failure`) moved to `simulation/lockstep_status.h`.
  - *Not yet:* the app passes no `run_provider`, so *Start* is refused (*"open a run and bind its World and hosts first"*) until the run editor's open run (12.25) and the connection thread's bound endpoints make one. `network_run` is built and compiled but only runs then; its parts are covered by 12.19's and 12.20's tests. *Since 12.25:* `open_run_provider` is the app's `run_provider`.
- [x] `apply_result(k)` in 03 §4.3's order: the scene stream source by source, the shown lidar samples, the run history's signals and markers (12.22), the representation, the scene graph's transforms, the snapshot.
  - *As implemented:* on `step_completed` for the step in flight (or the failed step, late): the previous tick's `end_tick`, the scene stream's messages through `scene_applier`, the shown lidars and the object boxes (`sensor_observer::apply`, `apply_objects`), the markers, the transforms and trails; then the controller's `step_committed` or `end_of_data`, and the publish with the step fields and the anchor it gives (a commit that holds the clock publishes with the held anchor). The run history's signals wait for 12.22: the markers are kept in `simulation_loop::markers()` until then. `scene_applier`'s problems are logged as warnings and the step still commits, rather than pausing as a `protocol_error`. A step reported after the run went on is taken and dropped.
- [x] **Pause on marker** (03 §5.3): the committed markers are mapped onto task 14.5's marker type and checked against the pause set from `workbench.yaml`'s inspection defaults or the scenario's `visualization.pause_on`; *Simulation → Pause On* edits it (marker kinds and model-event names).
  - *As implemented:* timeline events map onto `marker_kind` one to one (the same order), with the step. The configured set comes from the new `inspection.pause_on` in `workbench.yaml` (checked with `pause_set::from_strings`); at each start `pause_set::resolve` lets the run's `pause_on` replace it. *Pause On* lists the marker kinds as checkable items, saves the list and sends `set_pause_on`, which applies to the run at once (until the next start). Model events by name are accepted in the file but have no menu entry yet. The status's `paused_by` (*"contact_start at step 42: …"*) shows on the bar.
- [x] Simulation commands drive the clock: *Start* checks the run files (local validation, pins accepted, a bound World and every host, matching API majors), then loads; *Stop* unloads; *Reset* clears the streamed entities (the world tiles stay while stopped, 12 §12).
  - *As implemented:* *Start* asks the `run_provider`, whose `prepare` is where the run-file checks belong (12.25); a refusal goes on the banner without a failure kind. A started run clears the streamed entities and the markers and resets the virtual clock; `scene_applier::begin_run` then replaces the last run's tiles when the load succeeds. *Stop* unloads and takes the banner down; the run is kept for *Reload run*, which stops without unloading and loads again. The demo scene stops ticking once a run starts.
- [x] **Failures** pause and show the banner (12.16) naming the World or host, with *Retry step*, *Reload run* and *Stop* (12 §7); a `host_fault` also adds a timeline marker; a World without DXR 1.1 refuses *Start* with its `gpu_unsupported` diagnostic.
  - *As implemented:* see 12 §7's note. `workbench_root::show_failure` turns the status's `run_failure` into the banner (*"host-a: host_fault at step 42: …"*) with *Retry Step*, *Reload Run* and *Stop* as the failure allows. A `host_fault` adds a `host_fault` marker at its step. A fault between steps refuses *Resume*, *Step* and *Retry* in the loop, since the controller only knows faults of a step in flight. A refused load shows the World's message with its error diagnostics.
- [x] The **simulation bar**: time, step / `step_count`, `s_effective`, one status light for the World and one per host (connected, *busy* with phase and duration after `long_step_notice`, *waiting for host-a*, unresponsive, faulted, disconnected, *waiting (debug mode)*, *suspended?*), with tooltips; `simulation_status` gains the per-process states.
  - *As implemented:* `simulation_status` gains `processes`, `long_step`, `paused_by` and `failure`; `simulation_status_model` gives `canStart` … `canStop`, `processes` (id, status, colour, tooltip), `longStep` and `pausedBy`. `SimulationBar.qml` has working controls, the speed menu, a light per process and the long-step or paused-by text; the Simulation menu's *Start*, *Pause*/*Resume*, *Step*, *Stop* and *Speed* work too. The lights' text is `to_string(process_status)` (*suspended?*, *available (stale)*), with the detail (*"advance, 12 s"*) and debug mode in the tooltip.

**Tests** (`test_tick_loop.cpp`, `[workbench][unit]`, a fake coordinator and a controllable clock):
- [x] At 1× with a fast World, commits follow `Δt` and `s_effective` converges to 1; a slow World clamps `T` with no burst afterwards.
- [x] Pause snaps the anchor to `t_k`, resume holds until the next commit, a single step shows `t_k` at once; `max` sends the next step on commit.
- [x] A matching marker pauses with its step on screen; the same commits pause at the same step on a second run.
- [x] A failure pauses with the banner state set and the right actions.

*As implemented:* 5 cases with a scripted `lockstep_run` (a latency per step, failures, timeline events) and a stepped clock. Also covered: the virtual clock reads `t_k` on the simulation thread; `s_effective` drops during three slow steps (it's an average over about 8 commits, and the first quick commit after them lifts it back); the scenario's `pause_on` replaces the configured one; *Retry Step* sends the step again and the run goes on; a `host_fault` refuses *Resume* and *Retry* and adds its marker, and *Reload Run* loads the same run again; a refused load stops the clock with `gpu_unsupported` in the message; *Stop* clears the banner; *Start* without a run source is refused. `test_simulation_thread.cpp`'s *"wait for Part B"* case now checks that refusal, and `test_workbench_configuration.cpp` checks `inspection.pause_on`.

## 12.22 Run history: timeline, signal plots, logs
12 §11.3, §11.4, 02 §5.12, 03 §4.3.

- [x] `simulation/run_history.*`: every numeric property is a signal; `(step, value)` pairs per signal for the run so far, up to `inspection.signal_history_limit` (1 M, then the oldest half decimated by 2); markers per step with kind, source, entity and message; the World's and hosts' `timings[]` as `timing.*` signals; the Workbench's own markers (`host_fault` from `step_result`, long steps over `long_step_notice`). Cleared at each start.
  - *As implemented:* the GUI thread keeps the history; the simulation thread makes it. In `apply_result` each committed step becomes a `history_step`: `scene_applier`'s numeric properties named as 12 §11.3's note says, the timings in ms, and markers from the timeline events plus a `long_step` from send-to-commit time. Posting it is the new `gui_sink::history_appended`. A `host_fault` goes through `history_marker_added`, and each start through `history_started`, which carries the timestep and `lockstep_run::plots()`. The new virtuals have empty defaults, so the sinks that don't keep a history are unchanged. `inspection.signal_history_limit` (at least 4) is new in `workbench.yaml`. `lockstep_run` gains `plots()`, `long_step_notice()` and `take_logs()`.
- [x] `ui/timeline_model.*` and `Timeline.qml`: the strip under the viewport with markers by kind and source, the current step, the pause-on kinds; clicking a marker shows what happened, selects its entity and filters the log to that step.
  - *As implemented:* a list model over the history's markers, with a lane for each source and a colour for each kind. Markers that arrive at the end are inserted as rows; anything else resets the model. `activate(row)` sets `details` and emits `marker_activated(step, entity)`, and `workbench_root` uses it to set the log filter's step and the selection. *Pause On* comes from the configured list (`workbench_root.pauseOn`), not the scenario's replacement. See 12 §11.4's note.
- [x] `ui/signal_plot_model.*` and `SignalPlots.qml` (*Plots* tab): plots of chosen signals over simulation time, several per plot with units, the current step as a cursor; clicking shows the value and marker context at that step (no rewinding); the inspector's *Plot* button and the scenario's `visualization.plots` open plots.
  - *As implemented:* plots are lists of signal names. `series(plot, width)` gives the minimum and maximum per pixel and the range. `inspect(plot, seconds)` gives the values and markers at a step. `plotProperty(entity, key)` adds a plot and brings the tab forward. The tab draws on a `Canvas`, with a signal picker, *New Plot*, *Add signal* and *Remove* for each plot, and a click shows the inspected values under the plot. The inspector's property rows gain a `signal` role, and numeric ones show *Plot*. The bottom tabs are now Log, Plots, Render Debug, Driver.
- [x] Logs: the World's and hosts' `log_record`s (02 §5.12) feed `log_model`, tagged by source and step; the step filter works across sources.
  - *As implemented:* `simulation/remote_logs.*` subscribes to `world_log` and each `host_log` key for `network_run` (10,000 pending at most). The loop passes them to `gui_sink::logs_received` on each update, and `to_log_record` turns them into panel records. `log_record` gains `source` and `step`, the model gains the `source` and `step` roles, and `log_filter_model` gains `step` (-1 shows every record). Like `network_run`, this only runs once 12.25 can start a run.

**Tests** (`test_run_history.cpp`, `[workbench][unit]`; `AVIS_WORKBENCH_UI_TESTS` for the models): signals are recorded per step and decimated at the limit; markers keep their order; clicking a marker filters the log model to its step.

*As implemented:* `test_run_history.cpp` has 5 cases: lookups by name and by property, values at a step, and a step given twice; decimation at a limit of 8, keeping full rate at the end; marker order across steps and within one, including markers added late; signal names; and `remote_logs` tagging, wakes, bad frames and capacity. `test_tick_loop.cpp` adds 2 cases. The first checks the history a run posts: the start with its plots, a step each with timings in ms, a timeline event's source, a long step's marker, a fault's marker outside a step, the logs, and a new history on *Reload*. The second pauses on `long_step`. `test_workbench_configuration.cpp` checks `signal_history_limit`. The Qt Test class `run_history_models_test` has 3 functions: the timeline's rows, lanes and pause flags; a marker click filtering the log to its step across sources; and the plots' series (spike kept, at most 2 points per pixel), `inspect`, `plotProperty` and editing.

## 12.23 Debug layers
12 §11.2, 02 §5.9, 05a §6.2.

- [x] `ui/layer_model.*`: each host's known layers (from `layers` replies and the stream's `entity_update.layer`), grouped by their `/`-separated prefix, as toggles in the host panel and *View → Debug layers*; the scenario's `visualization.layers` sets the start state.
  - *As implemented:* a flat list model with depth and kind roles: per host a host row, an *ideal objects* row (12.20's toggle, sent as `set_objects_shown`), then a row per prefix group and per layer. `started` resets it to the run's start state (`gui_sink::layers_started`, from the new `lockstep_run::layers()`), and `known` adds layers (`gui_sink::layers_known`). The simulation thread reports the layers the GUI hasn't seen: those from `scene_applier`'s new `applied_step::layers`, and those from the hosts' replies. It asks each host after step 0 and at each pause, since a layer that was only asked about isn't in the stream. *View → Debug Layers* shows the model; the host panel comes with 12.26.
- [x] A toggle is a presentation command (12 §4.1): it hides or shows the layer's entities (kept in the scene, not destroyed) and sends `layers` to the host, which starts or stops publishing it from the next step.
  - *As implemented:* `set_debug_layers{host, enabled, hidden}`. `presentation_state::hidden_layers` (by host id) hides an entity by its `streamed_entity::layer`, and helpers follow their owner. The run's `set_layers` sends `layers` through the new `lockstep_coordinator::set_layers`, whose reply comes back as the `layers_answered` event. `network_run` keeps the set for reloads, and a load under way sends it in the host's load. Like the rest of the run, this works only once 12.25 can start a run. See 12 §11.2's note.

**Tests** (`test_layer_model.cpp`, UI tests): toggles group by prefix; turning a layer off hides its entities at once and sends `layers` with the remaining set; a new layer from the stream appears in the list.

*As implemented:* the Qt Test class `layer_model_test` has 3 functions. The first checks rows grouped by prefix, including a name that is both a layer and a group and the sort order of `planner-old`, and that a new run starts over. The second checks that turning off a layer, a group or a host posts the remaining set and the hidden layers, and that the objects row posts `set_objects_shown`. The third checks that a new layer appears turned off, a layer already known changes nothing, and a host first seen later goes last. In `test_tick_loop.cpp`, a new case checks the loop's side: the start state, a layer new in the stream and the reply's layers posted once each, the hosts asked after step 0 and at a pause, an entity hidden at the next republish and the remaining set sent, shown again, and a reload starting from the layers turned on since. In `test_lockstep_coordinator.cpp`, a section checks `set_layers`: the reply as `layers_answered`, a host that isn't the run's refused, a load under way sending the layers, and a failed query.

## 12.24 World tiles and the tile cache
12 §12, 02 §5.10, §6.7, 08 §3.1, §5. Uses task 16.4–16.6 (tile import with face attributes).

- [x] `world_tiles/tile_cache.*`: `tile_cache { path, size_limit }` (default 8 GiB), one file per glTF (and, from milestone 2, per texture), keyed by hash, LRU eviction, written atomically through the IO layer.
  - *As implemented:* `<hash>.glb` files in one folder. In workbench.yaml it's `tile_cache: { path, size_limit_gib }`, the path relative to the executable's directory, `tile_cache` next to it by default. `store` checks the content's XXH3-64 against the hash. The LRU order is the files' last-write times, so it survives a restart, and leftover temporary files are removed when the cache opens. The world_tiles sources are built into `AVIS_WORKBENCH_REPRESENTATION`, their only user.
- [x] `world_tiles/tile_fetcher.*`: `asset` queries to the World for missing tiles, in priority order (visible and near first), at most 4 in flight, through `world_endpoint`.
  - *As implemented:* the fetch function is `world_endpoint::asset` through the new `lockstep_run::fetch_tile`, so the fetcher has no Zenoh in it. `want()` replaces the queue each update. A tile whose fetch failed isn't asked for again until the next run (`set_fetch`).
- [x] `representation/world_tile_representation.*`: for each `world_tile` entity, a LOD by screen-space size (level 20 near, down to 17 far, `world_tiles.lod_bias` in the *View* menu), loaded through the asset cache on parallel workers with the `AVIS_face_attributes` handler; placed with its anchor's `anchor_to_run`; until loaded, its bounds as a faint box; **untextured** in milestone 1, coloured by class from the class table; **debug colouring** (*View → World tiles*): `filled` and `changed` faces, and the actors' height offsets (12 §12). The tiles' meshes count against their own budget, not the dynamic-geometry budget (see Open points).
  - *As implemented:* each `world_tiles` entry is one cell's mesh (02 §6.7), so the LOD is a choice of cells. From the coarsest cells down, a cell is drawn as its children while its bounding sphere is over 512 px on screen, with *View → World Tiles → LOD* moving the threshold a level at a time (−3 to +3, from `representation.world_tiles.lod_bias`). The camera comes from the frame loop through the new `rendering::view_feedback`, checked at 10 Hz. The simulation thread republishes only when the chosen cells change (`scene_representation::view_changed`). A drawn cell stays until the chosen cells above or below it are loaded, so two levels never overlap. The mesh comes from `world_asset::detail::take_tile_mesh`, with three vertices per face coloured by class (the lidar label colours). The height offsets are a magenta line under each actor over 10 cm. The budget, `representation.world_tiles.budget_mib` (1 GiB), takes the tiles a level coarser each time it's exceeded, at most three. See 12 §12's note.
- [x] The **sun** from `world_tiles`, unless `visualization.environment.sun` overrides it; while **stopped** the last run's tiles stay visible (spawn picking, 12.25).
  - *As implemented:* the simulation thread sets the environment's sun direction from `world_tiles`, or from the run request's `sun_override`, computed as the World does, with its illuminance (the new `lockstep_run::sun_override`). A later `set_visualization` keeps it. The tiles were already kept by a stop and by *Reset* (12.17). Like the rest of the run, this works only once 12.25 can start a run.

**Tests** (`test_tile_cache.cpp`, `[workbench]`; `test_world_tile_representation.cpp`, `[workbench][unit]`): a missing tile is fetched once and then read from the cache; the cache evicts the least recently used file over its limit; LOD selection follows screen size and the bias; a tile is placed by its anchor transform within 0.1 mm of `avis::geo`'s; `filled` faces are coloured when debug colouring is on.

*As implemented:*
- `test_tile_cache.cpp` has 2 cases:
  - The first is the fetch-once case, with the fixture pack's tile and a fake World. The representation draws the tile's bounds, fetches the tile, loads it and draws it; a second session with the same cache draws it without asking. The fetcher keeps 4 fetches in flight, most wanted first, doesn't ask again for a cached or failed tile, and asks again in a new run. A file that isn't its hash is refused.
  - The second is the eviction case. Using a file keeps it, and the least recently used one goes. The order survives reopening the cache, and leftover temporary files are removed.
- `test_world_tile_representation.cpp` has 4 cases:
  - The screen size and the split threshold, with the bias and its clamp. A level-19 cell over its four children is chosen far away, its children near, and the bias flips both; `view_changed` reports the change.
  - Placement: a tile in the neighbouring anchor, applied through the scene applier, lands where `geo::anchor_to_run` puts it, within 0.1 mm, and so does its bounds box.
  - Filled faces turn magenta and changed ones orange, filled first, and back.
  - The height markers: drawn for actors over 10 cm, above or below the ground, and gone when the debug colouring is off.
- `test_tick_loop.cpp` has a new case: the run's sun from `world_tiles`, the scenario's override, a later `visualization` keeping it, and the tiles kept after a stop.

## 12.25 Run editor
04 §2.5–§2.7, 12 §6.1. Uses task 15's `run_document`, loading, saving, hashes, validation, parameter schema and catalogues.

- [x] `simulation/run_file_model.*` wraps `run_document`: *New*, *Open*, *Save*, *Save As* (active tab), *Export Run*, *Revert*, *Recent*; a dirty indicator per tab; autosave every 2 minutes and on a fatal error (12.16's hook); **changed files** marked on open and accepted before *Start* (04 §2.6).
  - *As implemented:* `run_document` gained `accept_changes()` (the pins take the files' hashes and their files become dirty) and `set_path()`, which Save As uses. Set_path rewrites the references relative to the new folders. A new setup without a path is saved next to the scenario. The autosave starts counting at the first edit since the last one. *Start* goes through `simulation/open_run_provider`, which builds the `network_run` from the open run and the bound processes. Changed files and local errors refuse it. See 12 §6.1's note.
- [x] `ui/commands/`: one `QUndoCommand` per `run_document` setter, across tabs on one `QUndoStack`; *Edit → Undo/Redo*; editing only in `stopped`, with a banner explaining why otherwise.
  - *As implemented:* two templates in `ui/commands/run_commands.h`. `setter_command<V>` wraps any setter: the setter returns the previous value, so the same call undoes it. `insert_command<V>` pairs an add with its remove. A command whose setter refuses is made obsolete and dropped. Undo and redo are refused unless the simulation is stopped. The visualization rows are presentation edits and work in every state.
- [x] `RunEditor.qml`: tabs for the scenario, the world setup and each host setup; worlds, windows, routes and spawns from the World's catalogue; models and their schemas from each host's; sensor models and their schemas from the World's; free text without a bound process. Window frame fields show approximate times and accept seconds. **Parameter forms** generated from schemas (controls, defaults, ranges, units, descriptions, checked as you type), with the raw YAML editor as the fallback.
  - *As implemented:* `ui/run_editor_model` turns the current tab into typed rows, each keyed by its diagnostic path, which the QML draws in sections. The *Run* and *Problems* bottom tabs hold the editor and the list. Added actors and routes are read-only, and the follow camera, layers and plots stay in the file. Seconds need the World's frame count, which `world_entry` doesn't carry yet. Parameter edits rewrite the block with yaml-cpp (`ui/parameter_yaml`).
- [x] **Spawn picking**: while stopped, a click on the world mesh with *Pick spawn* makes a `pose` spawn on the ground below the click (12 §6.1).
  - *As implemented:* the camera controller's new ground pick casts the click's ray from the rig's camera. The spawn goes where the ray meets z = 0, facing the view, without a z, so the World's ground rule sets its height. The ray isn't cast against the tiles' triangles.
- [x] The **problems list** holds local, catalogue and parameter diagnostics and the World's and hosts' `load` diagnostics; clicking an entry jumps to the field in its tab.
  - *As implemented:* the load diagnostics arrive through the new `gui_sink::load_problems_received` and are located with `from_world_diagnostics` and `from_host_diagnostics`. The catalogues come from the bound processes' describes.

**Tests** (`test_run_commands.cpp`, UI tests): undo and redo restore every edited field across tabs; edits are rejected outside `stopped`; the seconds → frame conversion rounds to the nearest frame; a schema range rejects an out-of-range value as you type; a changed host setup blocks *Start* until accepted.

*As implemented:* `test_run_commands.cpp` has 8 cases on copies of task 15's fixture run:
- Opening the run.
- Undo and redo across the three tabs, with a host renamed and a sensor added.
- Edits refused while running, apart from the visualization's, with the document refusing on its own too.
- Seconds rounding to the nearest frame (12.34 s → 123, 12.36 s → 124 at 10 frames a second), and refused without a frame count.
- A schema's range and enum as you type, and nested fields and defaults written to the block.
- A host setup changed on disk refusing *Start*, through the run provider too, until accepted.
- Save As moving the scenario with its references rewritten, and a problem jumping to its row.
- Spawn picking.

## 12.26 World and host panels
12 §6.

- [x] `WorldPanel.qml` (*World* tab): connection details and debug mode, the world catalogue, GPU and features, the run frame (anchor cell, WGS84 origin), tile residency and prefetch (telemetry), the per-step timing breakdown (actors, advance wait, compose, contacts, sensors, observe wait, publishing), the scene stream rate.
  - *As implemented:* `ui/process_panels` builds both panels as sections of label and value rows, which `PanelSections.qml` draws. The run frame and step count come from the World's `load` reply, through the new `gui_sink::run_details_received`. The telemetry comes from `remote_logs`, which now subscribes to the telemetry keys too and keeps each source's latest (`gui_sink::telemetry_received`); `tiles.*` and `prefetch.*` counters are listed first. The timing breakdown is the last step's `timing.world.*` samples from the run history, with their total. The stream rate is the new `stream.{source}.messages` history signal, from the step result's source ranges, shown as the last step's count and a 100-step average. The panels rebuild at most 4 times a second.
- [x] `HostPanel.qml` (one tab per host): connection, `build_id`, debug mode, the model and its effective parameters, the sensors with their effective parameters and keys (and the *Show in 3D* toggle of 12.20), privileged requests used this run (marked) and switched off, the actuation delay when not 0, the debug layers (12.23), the per-step timings (advance, observe, publishing).
  - *As implemented:* a tab per scenario host after the *World* tab, marked *(unbound)* until bound. Before a load the panel shows the host setup's model, parameters and sensors; after it, the host's `load` reply (effective parameters, loaded sensors with `sensor_id` and key, the privileged requests switched on, marked). *Show in 3D* is a check box on each lidar's row, sent as the new `set_lidar_shown` command and sent again after each load, since the observer is the run's. The debug layers are a filter of 12.23's layer model on the host's rows. The timings are the last step's `timing.{host}.*` samples.

**Tests:** a manual checklist against the fake World and fake host, recorded in **As implemented**; the models behind the panels with Qt Test.

*As implemented:* `test_process_panels.cpp` has 5 cases:
- The World panel unbound, bound (connection, catalogue, GPU), after a load (run frame), with telemetry (tiles and prefetch first), with two steps of history (the last step's timings and total, the stream's count and average), and cleared when a run starts.
- The host panels from the run's setups, then bound (rows kept, `build_id`), then loaded (effective parameters, sensor keys, the lidar's toggle, the used privileged request marked, the switched-off one listed), with only the host's own timings, and replaced by another scenario's hosts. `QAbstractItemModelTester` watches the model.
- *Show in 3D* posting `set_lidar_shown`, sent again after the next load and not after it's turned off.
- The host's layer filter (only its rows, toggling through it, kept across rebuilds).
- `HostPanel.qml` loaded with a row's roles: one *Show in 3D* box and a box per layer.

`test_run_history.cpp` adds a case for `remote_logs`' telemetry (the latest per source, no wake, an undecodable sample dropped).

The manual checklist against the fake World and fake host wasn't done: this environment can't drive the window. It's still to do, with the end-to-end run of task 21.6.

## 12.27 Local processes
12 §13, D-241.

- [x] `simulation/local_processes.*` from `workbench.yaml → local_processes`: starts the World and the Driver Host with `--world-id local-world` and `--host-id` set to the scenario's first host id, waits for their liveliness tokens and binds them like scouted ones; collects their stdout and stderr into the log panel tagged by source; stops them with the session (after `disconnect`) on exit.
  - *As implemented:* `simulation/local_processes` starts each process suspended in a job object that kills it with the Workbench, then reads its stdout and stderr a line at a time; the Log panel shows them tagged by source, stderr as warnings. `workbench.yaml`'s new `local_processes` section has `enabled` and an `executable` and `configuration` per process, relative to the executable's directory (default `avis_world.exe` and `avis_driver_host.exe` next to it). Binding is the connection thread's new `bind_local`: it searches until the liveliness tokens are found (at most 15 s from the app), then binds them like the Connect dialog. The Driver Host starts once a scenario is open, since its id is the scenario's first host's; a newly opened scenario with another first host restarts it. At exit the connection thread disconnects first, then the processes are killed: a GUI process can't send them a console Ctrl event.
- [x] **Restart after a rebuild**: before every *Start*, compare each executable's last-write time and size with the running process's; if they changed, `unload`, stop, start the new one and rebind it. A local process that dies is reported like any lost peer, and *Start* restarts it.
  - *As implemented:* `local_processes::ensure`, which *Start* calls once local processes are in use: it starts what isn't running and restarts what changed (the executable's last-write time or size, or the host id), then *Start* waits for `bind_local`, which unbinds a process bound under the same id but another Zenoh id before binding the new one. There's no `unload` before a restart: *Start* is only possible while stopped, when nothing is loaded. A process that exits on its own is logged as an error ("it's lost; Start restarts it"); during a run the coordinator reports the lost peer as before.
- [x] *Simulation → Start Local Processes*.
  - *As implemented:* while stopped. It also marks local processes as in use, so later *Start*s check them.

**Tests** (`test_local_processes.cpp`, `[workbench]`, with a tiny test executable that declares a liveliness token): it's started, found and bound; touching its binary restarts it before the next start; killing it reports it lost.

*As implemented:* the test executable is `avis_local_process_fake`, built next to `avis_tests.exe`: with `--world-id` it runs the fake World, with `--host-id` the fake host, connecting to the endpoints its `--configuration` file lists. `test_local_processes.cpp` has 4 cases:
- Both started, their stdout and stderr lines tagged, then found and bound (the host's `build_id` read), nothing done by a second `ensure`, and no exit reported when they're stopped.
- A touched executable restarting both, with the World rebound under a new Zenoh id; another first host id restarting only the Driver Host.
- A killed World reported with its exit code, then started again.
- A missing executable failing to start.

A smoke run of the app with `local_processes.enabled` pointing at the fake started the World at startup and bound it. The real World and Driver Host weren't built here; the end-to-end run with them is task 21.6.

## 12.28 Capture and the lidar sensor check
12 §11.1, 02a §9, 05 §8.5.

- [x] *Capture* in the viewport's context menu sends a one-shot `capture` of a chosen lidar model from the current camera pose (a `world` pose); the points open in 3D as a temporary helper (never part of the run).
  - *As implemented:* a right click that doesn't drag opens the menu (`camera_controller::context_menu_requested`). *Capture ▸* lists the bound World's lidar models from its `describe`. The pose is the camera's position, turned by the yaw of its view direction, so the sensor is level (`ui::capture_pose`). The command is `capture_lidar`, and the run has to have committed a step.
  - `simulation/sensor_capture.*`: `request_capture` sends `capture` on the World endpoint, then fetches the sample from `sample_key`, and the recorded frame from `recorded_key` when the reply has one. A refusal completes with the reply alone and is logged as a warning. `capture_geometry` makes the helper's `belief_geometry` in world coordinates: the synthetic points as chunk 0, the recorded ones as chunk 1, in two colours. The helper is a root `helper` entity named *capture*, replaced by the next capture and removed when a run starts.
- [x] *Check sensors at recorded frame* steps along `recorded_drive` and sends `capture` with `recorded_frame` for a chosen lidar; the synthetic and recorded points are drawn together in two colours (05 §8.5). Camera checks come with task 22.
  - *As implemented:* *Check Sensors at Recorded Frame ▸* lists the lidars the hosts loaded, and has an *Off* entry. `set_sensor_check` carries the sensor's model, and the `parameters` block of its effective parameters (the whole text when there's no such block). The check doesn't step the run itself: after every committed step, the simulation thread captures from the host's lidar entity's world pose with `recorded_frame`. One capture is in flight at a time, so steps can be skipped while one is out. The result goes on a *sensor check* helper. A step without a recorded frame shows the synthetic points alone and logs it. The check stays on across runs until it's turned off.

**Tests:** against the fake World's scripted capture: the payloads are fetched from the capture keys and drawn; the check view shows both point sets.

## 12.29 Docs
- [x] Update [12](../design/12-workbench.md) wherever the implementation differs: the library targets and `gui_sink`, the endpoints, the run history's limits, the tile budget, the local-process rules.
  - *As implemented:* each Part B task added its **As implemented** notes to 12 as it went: the run history's limit and decimation (§11.3), the tile cache and its budget (§12), the local-process rules (§13), and the capture and sensor check (§11.1). This step brought the rest of the main text up to date: the code-placement table (the `AVIS_WORKBENCH_SIMULATION` and `AVIS_WORKBENCH_REPRESENTATION` libraries, the shared `yaml_reading`), the source layout of §2, `gui_sink`'s Part B calls in §4, and the endpoints' methods in §6.2.
- [x] Update 99's "existing code diverges" note and the [README](README.md); add an **As implemented** section here with the manual checklists' results. The end-to-end run with a real World and Driver Host is task 21.6.
  - *As implemented:* 99's note now says the Workbench follows 12, with the differences recorded there. The README's open points for task 12 (the library targets, UI testing) are marked resolved. The checklists are summed up in **As implemented** below.

## As implemented

**Tests.** Every Part B step has Catch2 tests against the fake World and fake host (`[workbench]`, `[workbench][unit]`, `[workbench][network]`), and Qt Test cases for its models in `AVIS_WORKBENCH_UI_TESTS`. The Catch2 tests pass in Debug, Release and ASan. The UI tests run in Debug, where all the Part B classes pass. Two Part A classes, `qt_interop_test` and `viewport_renderer_test`, fail in the session these steps were built in, because of its environment rather than the code. They need checking on a desktop session.

**Manual checklists.** Only partly done. The ones that were run are recorded in their steps:
- 12.5 and 12.7: the viewport, pacing, resizing and minimising, on an RX 7800 XT.
- 12.13 (the menus): partly. The layout and a QML-warning-free run were checked; the menus and tooltips weren't tried one by one.
- 12.15 (screenshots): partly. F12 and Ctrl+F12 were checked; the custom 3840 × 2160 screenshot, the debug view and the Alt inspector weren't, because Smart App Control blocked the rebuilt executable.
- 12.16 (errors and settings): done.

Part B's QML (the run editor, the World and host panels, the debug layers, the timeline and plots, local processes, the viewport's capture menu) was checked only by loading it in the app, with `--demo-scene`, with no QML warnings. This environment can't drive the window, so nothing was checked by hand against the fake World and fake host. That checking moves to the end-to-end run with a real World and Driver Host, task 21.6, together with what's left of 12.13 and 12.15.

## Acceptance criteria
- **Part A:**
  - The Workbench starts on Qt's adapter, renders the demo scene through the shared frame ring, and stays fluid when Qt stops rendering or the window is minimised.
  - It resizes without stalls and shuts down with no live GPU objects.
  - The representation turns every semantic component into meshes within the geometry budget, with the reduction order of 12 §9.1.
  - Labels, trails and staleness behave as 08 §8 specifies.
  - The tree, inspector, selection, picking, camera modes, frame selection, render debug panel, screenshots and error dialogs work as 12 §5–§7 describe.
  - Native D3D12 appears only in `viewport_renderer.cpp`.
- **Part B:** bound to a World and its hosts (the fakes in tests, the real processes in task 21.6), the Workbench runs a run in two-level lockstep with per-source commits, the clock, anchors, silent slowdown, pause on marker, the failure banner, the run editor across three file kinds, the world mesh from its tile cache, lidar in 3D, `ideal_objects` boxes, debug layers, signal plots, the timeline, the World and host panels, local processes and the lidar sensor check.
- All tests pass in Debug, Release and ASan, and the manual checklists are recorded.

## Open points
- **Prerequisite tasks.** Part B needs tasks 13 (network), 14 (simulation core) and 15 (run files), and 16 for the world tiles. Part A didn't need them.
- **Library targets.** Settled: `AVIS_WORKBENCH_REPRESENTATION` (with the tile cache) and `AVIS_WORKBENCH_SIMULATION` are static libraries without Qt or yaml-cpp, which CMake checks, so Catch2 tests and the stepper (task 21) link them.
- **UI tests.** Settled: Qt Test with `QAbstractItemModelTester` covers the models; QML and interaction are covered by manual checklists (see **As implemented**).
- **Interop spike outcome.** Settled by 12.2: on Qt 6.11.1, `afterFrameEnd` follows the submission, so rule 4's direct path is used.
- **Demo scene.** Settled by 12.6.
- **Follow camera pose.** Settled by 12.12.
- **Font.** Settled by 12.10: Noto Sans (OFL), baked by `dt font-atlas`.
- **Debug text and hidden entities.** The chunks' `labels` (02 §6.6) reach `belief_geometry` but nothing draws them, and `hidden_by_default` (02 §6.2) is kept but not applied: the loop's visibility and the scene tree's toggle must both know it. Proposed: both in 12.23, with the layers.
- **Vehicle proxy.** Hosted vehicles now come with their own glTF (`mesh_asset`, the host setup's display model or contact mesh); the procedural proxy stays for `display_shape: vehicle` without a mesh.
- **Representation change tracking.** Settled by 12.8: registry signals on `display_shape`.
- **World-tile budget.** The world mesh is static and large; counting it against the dynamic-geometry budget (12 §9.1) would evict lidar sweeps for tiles. Proposed: a separate `world_tiles.budget_mib` with its own LOD fallback (coarser LODs first), and the renderer's arena sized for both. *As implemented (12.24):* `representation.world_tiles.budget_mib`, which takes every tile a level coarser each time it's exceeded. The arena isn't sized for the tiles yet.
- **Shown lidars.** 12 §11.1 makes showing a lidar opt-in per sensor. Proposed default: every lidar of the followed vehicle shown, others hidden, so the first run shows points without a click.
