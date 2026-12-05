# 12 — Workbench Application

## Code placement

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| Workbench application (controller, UI models, QML) | `avis::workbench` | `AVIS_WORKBENCH` | `apps/workbench/` |
| Simulation thread, network side, run files, local processes (§4, §6.2, §11, §13) | `avis::workbench::simulation` | `AVIS_WORKBENCH_SIMULATION`, a static library without Qt or yaml-cpp, linked by `AVIS_WORKBENCH` and `AVIS_TESTS` | `apps/workbench/simulation/` |
| Scene representation (semantics → meshes + materials, §9) and the tile cache (§12) | `avis::workbench::representation`, `avis::workbench::world_tiles` | `AVIS_WORKBENCH_REPRESENTATION`, a static library without Qt or yaml-cpp, linked by `AVIS_WORKBENCH_SIMULATION` and `AVIS_TESTS` | `apps/workbench/representation/`, `apps/workbench/world_tiles/` |
| Scene renderer (scene-agnostic, [11](11-renderer.md)) | `avis::workbench::rendering` | `AVIS_WORKBENCH_RENDERING`, a static library without Qt, linked by `AVIS_WORKBENCH` and `AVIS_TESTS` | `apps/workbench/rendering/` |
| Scene renderer shaders (HLSL data) | — | `AVIS_WORKBENCH_RENDERING` (`avis_add_shaders`) | `data/shaders/workbench/scene/`, `include/` → `<bin>/data/shaders/workbench/` |
| Command line (`--configuration`, `--demo-scene`, §8) | `avis::workbench` | `AVIS_WORKBENCH` | `apps/workbench/command_line.{h,cpp}` |
| Configuration (`workbench.yaml`: loading, saving, the section readers, §8) | `avis::workbench::configuration` | `AVIS_WORKBENCH` | `apps/workbench/configuration/` |
| Renderer shader loading (the manifest parser and the startup load, §10) | `avis::workbench::shaders` | `AVIS_WORKBENCH` | `apps/workbench/shaders/` |
| Label fonts (the atlas types, header-only, and the atlas loader, §9, 08 §8.1) | `avis::workbench::fonts` | `AVIS_WORKBENCH` (the loader; the types are used by the representation and simulation libraries too) | `apps/workbench/fonts/` |
| YAML reading helpers (typed reads with positions and key paths), shared with the World and the Driver Host | `avis::yaml_reading` | an application library in `apps/shared/` | `apps/shared/yaml_reading/` |
| QML UI | QML module `Avis.Workbench` | `AVIS_WORKBENCH` (`qt_add_qml_module`) | `apps/workbench/qml/` |
| Qt-side blit shaders | — (GLSL → `.qsb`) | `AVIS_WORKBENCH` (`qt_add_shaders`) | `data/shaders/workbench/qt/` |

## 1. Purpose and scope
The Workbench is where a developer **works on a driving model** ([01 §2.1](01-system-architecture.md#21-workbench-purpose-and-tasks)): edits a run, runs it, pauses and steps, reads sensor views, debug layers and plots, changes parameters and runs again. Its tasks:
- open, edit and save run files: the scenario, the world setup and the host setups it references, as tabs, with worlds, routes and spawns from the World's catalogue and models from each host's (editing only while stopped, §6.1)
- discover Worlds and hosts with Zenoh scouting and bind them, or start a local World and Driver Host (§6.2, §13)
- own the virtual clock: start, pause, single step, stop, speed, and pause on marker ([03](03-simulation-core.md))
- keep the active scene, which starts empty and is filled by the World's and each host's scene streams, committed per step and source ([02 §6](02-communication.md#6-scene-stream))
- show the world the models drive through, from a local tile cache (§12)
- render the scene in real time (Avis renderer, [11](11-renderer.md)) in a Qt Quick UI
- inspect: a tree view of all entities, an entity inspector with synchronised selection, free-fly and follow cameras, sensor views, debug layers, signal plots and a timeline (§11)
- debug rendering: resource blit selection, GPU timings

It is **agnostic to the driving models**. It reads no recordings or packs, interprets no sensor data and doesn't know where a vehicle can drive: it shows what the World and the hosts publish.

UI technology: **Qt 6.11.1, Qt Quick / QML**. The 3D viewport uses **`QQuickRhiItem`**. Qt and the Avis RHI each create their D3D12 device, with their own queues, sharing frames through **shared handles and fences** (idea.md). In one process both get the same device object (§3.1).

## 2. Source layout
```
apps/workbench/
  main.cpp                         # arguments, configuration, avis::runtime, QGuiApplication, D3D12 backend selection
  workbench_root.{h,cpp}        # application controller: owns simulation thread, frame chain, network session
  command_line.{h,cpp}             # --configuration, --demo-scene (§8)
  configuration/                   # workbench.yaml (§8): the only YAML readers of settings
    workbench_configuration.{h,cpp}  # the file: load, parse, save; screenshots, ui, raw sections
    render_settings_yaml.{h,cpp}   # the `render` section ↔ rendering::render_settings (11 §14)
    representation_settings_yaml.{h,cpp}  # the `representation` section ↔ representation_settings (§9)
  shaders/                         # the renderer's shaders at startup (the HLSL sources are data/, below; the parser is shared, §10)
    renderer_shader_loading.{h,cpp}  # read, parse and load the renderer's shader library (§10.3)
  fonts/                           # the label font atlas (08 §8.1)
    font_atlas.h                   # metrics and texture: header-only, used by representation/ and simulation/
    font_atlas_loading.{h,cpp}     # reading the baked atlas: metrics and texture at 1x or 2x
  simulation/
    simulation_thread.{h,cpp}      # tick loop (03), apply_result, snapshot publish
    simulation_command.h, command_queue.h, gui_sink.h   # GUI ↔ simulation (§4)
    demo_scene.{h,cpp}             # --demo-scene: a local scene source for Part A, tests and offline UI work
    discovery.{h,cpp}              # scouting + describe of Worlds and hosts (02 §2)
    session_binding.{h,cpp}, last_binding.h  # what's bound: one World, a host per scenario host (§6.2)
    connection_thread.{h,cpp}      # both on a thread of their own, with the network session (§6.2)
    wait_for.h                     # blocking on a sender with a stop token, for that thread
    simulation_endpoint.h          # interfaces the coordinator depends on: world_endpoint, host_endpoint (§6.2)
    zenoh_endpoints.{h,cpp}        # their Zenoh implementations; fakes live in tests/
    lockstep_coordinator.{h,cpp}   # load order, step, unload, retries, failures (02 §7, §8; §6.2)
    lockstep_watches.{h,cpp}       # world_status, host_status and liveliness, for the coordinator
    lockstep_status.{h,cpp}        # the failures, the status lights and the banner's failure, as plain values
    lockstep_run.{h,cpp}           # one run's network side for the tick loop; run_provider for Start (§6.2)
    scene_stream.{h,cpp}           # stage scene streams per source, commit a step (02 §7.3)
    scene_applier.{h,cpp}, streamed_entity_index.h  # a committed step's messages → the scene (08 §3.1)
    sensor_observer.{h,cpp}        # observed sensor keys: lidar into the 3D view, frames for camera panels; object boxes (§11.1)
    run_history.{h,cpp}            # signal values and markers of the run so far (§11.3, §11.4)
    remote_logs.{h,cpp}            # the World's and hosts' log records, tagged by source (02 §5.12)
    run_file_model.{h,cpp}         # scenario, world setup and host setups: YAML load/save, validation, hashes (04)
    open_run_provider.{h,cpp}      # Start's run_provider over the open run files and the binding (§6.1)
    sensor_capture.{h,cpp}         # one-shot captures and the lidar sensor check's points (§11.1)
    local_processes.{h,cpp}        # starting, watching and restarting a local World and Driver Host (§13)
  world_tiles/                     # tile cache and tile loading (§12)
    tile_cache.{h,cpp}             # on-disk cache keyed by hash, size limit, LRU
    tile_fetcher.{h,cpp}           # asset queries to the World for tiles and textures (02 §5.10)
  representation/                  # streamed content → meshes + materials (§9); runs on the simulation thread
    scene_representation.h         # the step-4 interface the simulation thread calls
    presentation_state.{h,cpp}     # what the presentation commands set (§4.1)
    representation_system.{h,cpp}  # change tracking, step 4 (scene_representation)
    shared_assets.{h,cpp}          # the shared meshes and base materials (procedural vehicle proxy, grid)
    material_cache.{h,cpp}         # materials per role, colour and opacity
    helper_parts.{h,cpp}           # writing a helper's mesh, materials and options; the helpers group
    shape_representation.{h,cpp}   # box, vehicle, mesh_asset (a vehicle's glTF from the host setup), axes, frustum display shapes
    gltf_models.{h,cpp}            # the glTF files mesh_asset shapes name by hash, loaded once
    geometry_budget.{h,cpp}        # the budget's planner (§9.1)
    dynamic_mesh.{h,cpp}           # a budgeted mesh and its helper; the progressive shuffle
    geometry_representation.{h,cpp}  # belief geometry chunks
    lidar_representation.{h,cpp}   # lidar samples → point meshes
    world_tile_representation.{h,cpp}  # world tiles → meshes per LOD, debug colouring (§12)
    label_representation.{h,cpp}   # labels → glyph-quad meshes on the font atlas (08 §8.1)
    trail_representation.{h,cpp}   # trails → chunked world-space line meshes (08 §8.2)
    stale_representation.{h,cpp}   # dimmed material variants for stale entities (08 §8.4)
    helper_geometry.{h,cpp}        # grid, axes gizmo
  rendering/                       # scene-agnostic renderer (11)
    frame_loop.{h,cpp}             # sender-based frame chain (17 §4), RHI, render graph
    camera_rig.{h,cpp}             # the camera maths: free fly, follow, frame selection (§5); the frame loop owns one
    screenshot_capture.{h,cpp}     # capture pass, custom-resolution view, PNG encode (11 §12.1)
    scene_renderer.{h,cpp}         # pass setup
    draw_lists.{h,cpp}             # culling, (key, value) items, 64-bit sort keys, sorting, run building (11 §4)
    pipeline_variant_registry.{h,cpp}
    render_system.{h,cpp}          # the RHI and every graphics object, created and destroyed in order (§3.2, §3.4)
    shared_frame_ring.{h,cpp}      # interop ring (§3.3): textures, fences, the slot gate, resize
    ring_protocol.{h,cpp}          # the ring's CPU protocol, testable without a GPU (§3.3)
  ui/
    viewport_item.{h,cpp}          # QQuickRhiItem subclass (replaces viewport.{h,cpp})
    viewport_renderer.{h,cpp}      # QQuickRhiItemRenderer: imports shared textures, blits
    simulation_bridge.{h,cpp}      # gui_sink on the GUI thread: queued calls, latest values, signals
    renderer_bridge.{h,cpp}        # frame_sink on the GUI thread: debug information, picks, inspections, screenshots
    camera_controller.{h,cpp}
    selection_model.{h,cpp}        # the one selected entity (§6), resolving helpers to their owner
    scene_tree_model.{h,cpp}       # QAbstractItemModel: the entities, lazily paged, and the search filter
    inspector_model.{h,cpp}        # reflected component values + streamed properties + update stamps, updated in place
    statistics_model.{h,cpp}       # the statistics overlay's text: scene statistics, reduction level, GPU timings
    entity_key.h                   # entity ids as decimal strings for QML (a 64-bit id doesn't fit a QML number)
    render_debug_model.{h,cpp}     # render-graph passes and resources, memory, the debug blit's selection, the pixel inspector
    render_options_model.{h,cpp}   # the Render menu: AO, TAA, shadows, tonemapper, exposure → frame_loop::set_render_options
    screenshot_controller.{h,cpp}  # File → Screenshot: names, requests, window grabs, toasts (§6.3)
    error_reporter.{h,cpp}         # fatal errors (autosave, dialog, controlled exit) and the banner (§7)
    fatal_error_dialog.{h,cpp}     # the one dialog for startup failures and a lost device: a native message box (§7)
    configuration_store.{h,cpp}    # workbench.yaml while running: UI preferences written on change and on exit (§8)
    connection_model.{h,cpp}       # the Connect dialog: Worlds, hosts, the scenario's hosts (§6.2)
    log_model.{h,cpp}              # local, World and host logs: the spdlog sink, the ring, the panel's filters
    timeline_model.{h,cpp}         # markers for the timeline (§11.4)
    signal_plot_model.{h,cpp}      # plotted signals (§11.3)
    layer_model.{h,cpp}            # debug layers per host (§11.2)
    process_panels.{h,cpp}         # the World and host panels, and the viewport's capture and sensor-check menus (§6, §11.1)
    run_editor_model.{h,cpp}       # the run editor's forms, problems and undo (§6.1)
    parameter_yaml.{h,cpp}         # model parameters as rows and back
    simulation_status_model.{h,cpp}  # the simulation bar's text, from the simulation thread's status
    view_options.{h,cpp}           # the View menu's toggles → presentation commands
    commands/                      # QUndoCommand implementations (run_commands)
  qml/
    main.qml, SceneTree.qml, Inspector.qml, StatisticsOverlay.qml, SimulationBar.qml,
    RenderDebugPanel.qml, LogPanel.qml, ProblemsPanel.qml, RunEditor.qml, ConnectDialog.qml,
    WorldPanel.qml, HostPanel.qml, PanelSections.qml, Timeline.qml, SignalPlots.qml,
    ScreenshotDialog.qml, ExposureDialog.qml, Toast.qml, Banner.qml
    PendingMenuItem.qml, PanelPlaceholder.qml   # entries and panels whose backend comes later
```

> **As implemented** (task 12.29): the layout above is the code as of task 12.28. The viewport is `viewport_item`, registered as the QML type `Viewport`, so there's no `Viewport.qml`. The camera panels (`sensor_view_model`, `CameraPanel.qml`) come with milestone 2 (task 22). The simulation thread's side builds into `AVIS_WORKBENCH_SIMULATION`, which links `AVIS_WORKBENCH_REPRESENTATION` and `AVIS_WORKBENCH_RENDERING`, so the tests and the stepper (task 21) link the run's code without Qt; the tile cache and fetcher build into the representation library. CMake checks keep Qt and yaml-cpp out of it: the YAML side of the run files (`run_file_model`'s reading and writing) goes through the library's `avis::simulation` readers.

Shader sources aren't part of the application source tree. They're Workbench **data**, kept in the repository's `data/` folder ([11 §13](11-renderer.md#13-shaders-location-and-build)):

```
data/shaders/workbench/
  scene/                           # scene renderer HLSL (avis_add_shaders TARGET AVIS_WORKBENCH_RENDERING)
  include/                         # bindless.hlsli, brdf.hlsli, packing.hlsli, shared_types.hlsli, …
  qt/                              # fullscreen_triangle.vert, fullscreen_texture.frag (qt_add_shaders)
```

## 3. Viewport integration: QQuickRhiItem + shared handles

### 3.1 Why two devices
Qt Quick renders with its own QRhi D3D12 device on the Qt render thread. The Avis renderer keeps its own device, queues (including async compute and copy) and frame pacing. Separate queues and fences keep them decoupled, so a slow scene frame never stalls the UI. Frames cross over as **shared textures** synchronised by **shared fences**.

> **One device object in practice** (found in task 12.3): D3D12 devices are singletons per adapter in a process, so the Avis RHI's `D3D12CreateDevice` on Qt's adapter returns Qt's device. The decoupling still holds, because it comes from the queues and fences, and the shared-handle protocol works unchanged. What follows from it:
> - **The debug layer and GPU-based validation must be on before Qt creates its device.** Turning either on later removes every device in the process (`DXGI_ERROR_DEVICE_RESET`). `main.cpp` applies `render.debug_layer` and `render.gpu_validation` first, through `ui/viewport_renderer.cpp`, and the RHI's own calls then change nothing (§3.2 step 1).
> - The RHI's info-queue callback and storage filter, and its live-object report at shutdown, cover Qt's objects too.
> - A device removal affects both sides at once.
> - A test standing in for Qt (12.4) uses a second device on the same adapter, which is the same device object with its own queue and fences, as Qt is. A device on another adapter can't stand in: a texture shared with `D3D12_HEAP_FLAG_SHARED` opens only on its own adapter.

### 3.2 Setup sequence
1. `main.cpp` calls `QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D12)` **before** creating the window. It also turns on the D3D12 debug layer and GPU-based validation when the `render` settings ask for them, before Qt's device exists (§3.1).
2. When `QQuickWindow::sceneGraphInitialized` fires, read Qt's adapter from `QRhi::nativeHandles()` → `QRhiD3D12NativeHandles { dev, minimumFeatureLevel, adapterLuidLow, adapterLuidHigh, commandQueue }`. It's emitted on the render thread; the LUID goes to the controller on the GUI thread with a queued call.
3. Create the Avis `rhi::render_hardware_interface` with `adapter = {adapterLuidLow, adapterLuidHigh}` ([09 §4.5](09-rhi.md#45-adapter-selection)). Both devices are now on the same GPU, which shared NT handles require. `rendering::render_system` creates the RHI and the graphics objects of §3.4 in one call; its first failure, with the step that failed, is the startup error of §7.
4. The renderer creates the **shared frame ring** (§3.3) at the viewport's pixel size and exports the handles.
5. The `viewport_renderer` (Qt render thread) opens the handles on Qt's device: `ID3D12Device::OpenSharedHandle` for the textures and the fences. It wraps each texture with `QRhiTexture::createFrom({ quint64(resource), D3D12_RESOURCE_STATE_COMMON })`.

> Steps 2 and 5 are the **only** places native D3D12 types appear in the Workbench. They're isolated in `ui/viewport_renderer.cpp` and use Qt's public native-handle API, not Avis RHI internals. The Avis side sees only the opaque `rhi::shared_handle` ([09 §13](09-rhi.md#13-cross-device-sharing-rhisharedh)).

### 3.3 Shared frame ring
- **3 slots**, each a shared `RGBA8_UNORM` texture (sRGB-encoded values) at viewport resolution.
- Two shared fences, both created by Avis and opened by Qt:
  - `produced` (signalled by the Avis graphics queue): value `n` means frame `n` has been written into its slot.
  - `consumed` (signalled by Qt's command queue): value `m` means Qt has finished sampling frame `m`.
- Shared CPU state (atomics, written by one side each):

| State | Written by | Meaning |
|---|---|---|
| `latest_completed` = `{frame n, slot i}` | Avis frame chain | The newest frame whose `produced` signal has **completed** on the GPU |
| `picked[i]` | Qt render thread | Qt's last **use** of slot `i`: a count of Qt's renders that sampled a slot (0 = never). `consumed` carries these uses (see *As implemented* below). |
| `showing` | Qt render thread | The slot Qt's most recent `render()` sampled |

**Protocol:**

```mermaid
sequenceDiagram
    participant avis as Avis frame chain and queue
    participant slot as Shared slot i (any free slot)
    participant qt as Qt render and GUI threads
    avis->>avis: shared_slot_free(): pick slot i ≠ showing with consumed ≥ picked[i] (CPU check, never a GPU wait)
    avis->>slot: Render frame n, present_to_shared (final layout COMMON)
    avis->>avis: queue.signal(produced, n)
    avis->>avis: when_reached(produced, n) completes, then latest_completed = {n, i}
    avis->>qt: viewport_item update(), queued to the GUI thread, coalesced
    qt->>qt: render() reads m = latest_completed, sets picked[i] = m and showing = i
    qt->>qt: commandQueue Wait(produced, m), already complete, costs nothing
    qt->>slot: Draw fullscreen textured triangle into the QQuickRhiItem color buffer
    qt->>qt: afterFrameEnd: commandQueue Signal(consumed, m)
```

1. **Avis never waits on Qt on the GPU.** Slot reuse is gated on the CPU by `shared_slot_free()` (§3.4). A slot `i` is free when it isn't `showing`, and either `picked[i] == 0` or `consumed ≥ picked[i]`. If no slot is free yet, the sender completes later through `rhi::sharing::when_reached(consumed, picked[i])`, completed by the RHI's completion driver (§3.4) ([09 §13](09-rhi.md#13-cross-device-sharing-rhisharedh)). No thread and no queue blocks.
2. **Avis picks any free slot**, not `n % 3`, preferring the one released longest ago.
3. **Qt only sees completed frames.** `latest_completed` is set only once the frame chain has observed `produced ≥ n` complete. Qt's GPU `Wait(produced, m)` is kept for correctness but is always already satisfied, so a slow Avis frame never delays Qt's UI frame. The cost is about one frame of extra viewport latency.
4. **`consumed` is signalled after Qt's submission.** `QQuickRhiItemRenderer::render()` runs before Qt executes its command list in `QRhi::endFrame`, so a `Signal` there would land too early. `viewport_renderer` connects to `QQuickWindow::afterFrameEnd` with `Qt::DirectConnection` (it's emitted on the render thread after `endFrame`) and issues `commandQueue->Signal(consumed, m)` there, through `QRhiD3D12NativeHandles::commandQueue`. Verified on Qt 6.11.1 (task 12.2, below), so this direct path is the one used.
   - **Fallback**, kept in case a later Qt or another render loop stops emitting `afterFrameEnd` after submission: in the *next* `render()`, signal `consumed` for the *previous* pick before recording. That's one frame later, and the last pick stays pinned while Qt is idle, which is harmless with three slots (rule 6).
   - **The slot goes back in `COMMON`.** After sampling, Qt's D3D12 backend tracks the texture in `PIXEL_SHADER_RESOURCE` and leaves it there, but Avis writes the next frame from `COMMON`. So at the end of `render()`, `viewport_renderer` records a native transition to `COMMON` on Qt's command list (between `beginExternal` and `endExternal`), then tells Qt with `QRhiTexture::setNativeLayout(D3D12_RESOURCE_STATE_COMMON)`. In its next frame, Qt transitions the texture from `COMMON` again. The `consumed` signal follows this transition, since both are in the frame's submission.
5. **Avis wakes Qt.** `QQuickRhiItem` re-renders only after `update()`. When `latest_completed` advances, the frame chain posts `viewport_item->update()` to the GUI thread with `QMetaObject::invokeMethod(..., Qt::QueuedConnection)`. An `update_pending` atomic, cleared by `render()`, keeps at most one call in flight.
6. **No deadlock, and no stall when Qt stops rendering.** Qt holds at most two slots: the one it's `showing` and one still being sampled by its previous in-flight frame. So at least one slot is always free for Avis. When Qt stops rendering (window minimised or occluded, or nothing to update), its last pick simply stays pinned, and Avis alternates between the other two slots at its reduced rate (§3.4).
7. **The Qt side shows the newest completed frame.** If none is new, it re-shows the last one (no stall).
8. **Resize** without `wait_idle`: the item reports its new pixel size to the renderer (debounced 100 ms). The frame chain creates a new ring at the start of its next frame and publishes it with a generation number. The Qt side re-imports when the generation changes. The old ring is destroyed once `consumed` has reached every `picked[i]` of that ring, using the same CPU check and `when_reached` sender.

> **Verified on Qt 6.11.1** (task 12.2, `tests/workbench_ui/test_qt_interop.cpp`, run by `AVIS_WORKBENCH_UI_TESTS` so that a Qt upgrade re-checks it), with the threaded render loop on Windows and Qt's D3D12 debug layer on:
> - `afterFrameEnd` is emitted on the render thread after `QRhi::endFrame` has submitted. Each frame, `render()` writes the frame number into a buffer from Qt's command list; `afterFrameEnd` then signals a fence and makes Qt's queue wait on a CPU-opened gate before signalling `consumed`. When that fence completes, the number is already written in 100 of 100 frames. The same check from `afterRendering`, which Qt documents as running before submission, sees it in none, so the check can tell the two apart.
> - `QRhiTexture::createFrom({ resource, D3D12_RESOURCE_STATE_COMMON })` accepts a texture created by the Avis RHI and opened with `OpenSharedHandle`. Qt samples exactly what Avis cleared it to, after a GPU `Wait(produced, 1)` on its queue.
> - With the hand-back to `COMMON` of rule 4, both debug layers stay free of errors.

> **As implemented** (task 12.4, `rendering/ring_protocol.h`, `rendering/shared_frame_ring.h`). The protocol above, with these changes, which a model check of 100,000 random Avis and Qt operations covers:
> - **`consumed` counts Qt's uses, not frame numbers.** Each `render()` that samples a slot gets a new use `u` from `ring_protocol::qt_pick()`; Qt stores it in `picked[i]` and signals `consumed` with `u`. With frame numbers, a frame Qt re-shows (rule 7) would already have `consumed` at its number from the first render, and the slot would look free while Qt still samples it. Qt's GPU `Wait(produced, m)` still uses the frame number.
> - **Avis's own slots are busy too.** A slot is free when it isn't `showing`, isn't Avis's own (reserved by the gate, bound to a frame whose `produced` signal isn't complete, or holding `latest_completed`, which Qt may pick at any moment) and has `consumed ≥ picked[i]`. With two frames in flight this can be all three slots for a moment, so rule 6 holds only for Qt's two: the gate then waits on **`produced`** for Avis's oldest frame in flight, and before each decision publishes every bound frame that `produced` shows complete, which frees the slot it replaces. Otherwise it waits on `consumed` for the oldest use Qt still holds; that value is always one Qt has already submitted.
> - **Qt's pick re-checks.** `qt_pick` writes `picked[i]` and `showing`, then re-reads `latest_completed`; if Avis published a newer frame meanwhile, it picks that one. Avis reads `showing` and `picked` after writing `latest_completed`, so one of the two sides always sees the other.
> - **"Released longest ago"** is the slot holding the oldest frame: Qt always picks the newest, so it releases slots in frame order.
> - **Resize (rule 8).** `shared_frame_rings` keeps the current ring and the retired ones. Qt calls `qt_attach()` before importing a ring and `qt_detach()` when it moves to a newer generation; the detach returns one more use, which Qt signals on the old `consumed` after that render. A retired ring is released once `produced` has reached its last frame and either Qt never attached (a compare-exchange makes that final) or `consumed` reached the detach. Without the detach's signal, the release would wait on a fence nothing signals any more.
> - The gate and the release are one sender pattern (`detail::ring_wait_sender`): try, otherwise `rhi::sharing::when_reached` on the value the protocol names, then try again. A stop request ends the wait with `set_stopped`, and a slot taken by the gate but not signalled goes back to the ring when its `ring_slot` is dropped.

> **As implemented** (task 12.5, `ui/viewport_item.h`, `ui/viewport_renderer.cpp`), on the Qt side:
> - **The item reports its colour buffer's size** (`effectiveColorBufferSize`, item size × device pixel ratio) to `shared_frame_rings::request_resize`. The first size goes out at once; later ones after holding for 100 ms (rule 8's debounce).
> - **Rule 5's wake** is `viewport_item::make_wake()`: a function that may be called from any thread and posts `update()` to the GUI thread, with the application object as the context, so a call after the item is gone does nothing.
> - **Resize without a flash.** The renderer attaches to a new generation and opens it at once, but keeps drawing the previous ring until the new one has a published frame; then it detaches from the old one.
> - **Opened objects outlive their last use.** What Qt opened for a ring is kept until that ring's `consumed` reaches the detach's use: `createFrom` doesn't own the resource. When the scene graph destroys the renderer, it detaches from its rings, signals, and waits for Qt's queue before releasing them.
> - **The blit is upright.** `qt/fullscreen_triangle.vert` maps texture row 0 to the top of the target. On D3D12, clip-space y points up while texture v = 0 is the top row; the earlier shader drew frames upside down.

### 3.4 Frame pacing
The Avis renderer has **no dedicated render thread**. Frames are produced by a sender chain ([17 §4](17-graphics-frames-and-transfers.md#4-graphicsframe_schedulerh)) owned by `frame_loop`, inside an `async_scope`:

```text
when_all(begin_frame(), next_frame_tick(), shared_slot_free())
  → continues_on(parallel scheduler) → prepare (gpu_profiler::prepare_frame, extract snapshot, interpolate, residency uploads + upload_queue::flush, build + compile graph)
  → let_value: render_graph::execute (bulk recording, submit)
  → present_to_shared + signal produced fence → end_frame
  → re-arm the next frame (unless stop was requested)

in parallel, per frame: when_reached(produced, n) → publish latest_completed → post update() to the item
```

- `next_frame_tick()` is an `asio::steady_timer` sender on the IO context. It paces frames at the display refresh rate reported by the window's screen, or at `render.maximum_fps`, and at 5 fps when the window is minimised or occluded.
- `shared_slot_free()` is the **CPU-side gate** of the interop ring (§3.3, rule 1). It completes with a free slot index: inline when one is free (the normal case), otherwise through `when_reached(consumed, …)`, which completes from the RHI's completion driver (below). It never issues a GPU wait, so Qt not rendering can't stall the Avis queues.
- Publishing a frame to Qt is a separate small sender per frame (`when_reached(produced, n)`), spawned into the same async scope. The next frame doesn't wait for it.
- No stage blocks a thread: GPU completions resume the chain from the completion driver, timers from IO completions, and CPU work runs on parallel workers.
- **Driving GPU completions.** The RHI owns no thread ([09 §5.2](09-rhi.md#52-driving-completions)). A `QWinEventNotifier` on `rhi::completion_driver::completion_event()`, in Qt's GUI event loop, calls `poll_completions()` whenever the event fires (D-93). That completes every GPU wait of the Workbench: `begin_frame` (which doesn't drive the RHI itself, D-94), `shared_slot_free()`, the `when_reached` publishes, uploads and readbacks, and it frees destroyed objects. It covers waits on Qt's `consumed` fence while Avis renders nothing. Completions run on the GUI thread, so every continuation that does real work moves to the parallel scheduler with `continues_on` (each stage above already starts with one).
- **Who holds the RHI.** The renderer creates the `rhi::render_hardware_interface` and is its only holder (D-96): `rendering::render_system`, which the controller creates once Qt's adapter is known (§3.2). It builds the views each component takes ([09 §4.3](09-rhi.md#43-subsystem-views)): `completion_driver` for the notifier; `synchronization` and `transient_objects` for the frame scheduler; `transient_objects` and the queues for the GPU profiler; `resources`, `command_lists` and the queues for the render graph, which also gets the frame scheduler and the profiler; `memory` and `resources` for its transient pool; and the upload queue, readback queue and pipeline cache get theirs.
- The chain keeps running while the simulation is paused, so camera motion stays fluid.
- Errors (device lost) arrive on `set_error`, and `frame_loop` turns them into the fatal-error path (§7). The exception is `transient_memory_exhausted` from `render_graph::execute`: the frame's upload memory or descriptors ran out, so `frame_loop` ends the frame with no submissions, skips it and re-arms the next one ([17 §4](17-graphics-frames-and-transfers.md#4-graphicsframe_schedulerh), D-98). The log warning names the budget to raise. Stopping requests stop on the scope's stop source; the chain finishes its current frame and completes with `set_stopped`. A frame stopped before anything was submitted, including one whose token is still inside the opening `when_all`, ends with no submissions: the dropped token ends itself ([17 §4](17-graphics-frames-and-transfers.md#4-graphicsframe_schedulerh), D-102). The controller then waits for the scope to drain at shutdown. After that the controller destroys the notifier, and `render_system` waits for the GPU (`render_hardware_interface::wait_idle`, D-93, which also completes the senders still waiting on it), destroys the graphics-layer objects in the reverse creation order (renderer, shaders, pipeline cache, root signature registry, readback and upload queues, render graph, transient pool, GPU profiler, frame scheduler), then the RHI.

> **As implemented** (task 12.7, `rendering/frame_loop.h`):
> - **One frame at a time on the CPU**, up to F on the GPU (`begin_frame` waits for frame N − F). Each frame's tail spawns the next into the scope.
> - **Ending a frame:** `end_frame` with the frame's submissions, then `produced` is signalled on the graphics queue after `present_to_shared`. The snapshot is held until the frame is submitted.
> - **Without a ring** (no viewport size yet), the chain only ticks.
> - **Retired rings** are destroyed at the start of a frame (`destroy_released`) while no publish is in flight, not through a spawned `when_released`. The chain ticks at 5 fps or more, so polling is enough, and a publish completing on the completion driver's thread can't race with destroying its ring.
> - **Tick period:** `render.maximum_fps` replaces the refresh rate when it's set, 60 Hz until the window reports one, and 5 fps while the window is minimised, hidden or not exposed. Ticks are timed from the previous tick.
> - **GUI → renderer** is a set of setters on `frame_loop` behind one mutex. The pick, inspector and screenshot requests are one-shot. The viewport size goes through the rings (§3.3).
> - **Renderer → GUI** is a `frame_sink` interface, implemented on the GUI thread by `ui::renderer_bridge`. Its debug information owns copies of the graph's passes and resources.
> - **Errors other than device loss and exhausted transient memory** (a frame that can't be built) are counted and logged at most once a second, and the chain goes on.
> - **`stop()` polls the RHI's completions itself** while it waits for the scope to drain, since the GUI thread that normally drives them is the one waiting.

## 4. Threads (Workbench view)
See [01 §4.1](01-system-architecture.md#41-workbench). Communication paths:

| From → To | Mechanism |
|---|---|
| GUI → simulation | `command_queue<simulation_command>` (MPSC) + condition-variable wake. Carries both simulation and presentation commands (§4.1). |
| Zenoh → simulation | Queues of replies and scene stream messages, drained by `scene_stream` and the coordinator. `scene_stream`'s is a vector behind a mutex held for a push or a swap; the copy and the decoding are outside it |
| GUI → connections, and back | Posted commands; `connection_state` copies, announced by queued calls (§6.2) |
| Simulation → GUI | `gui_sink`, which `ui::simulation_bridge` implements with queued Qt calls (`QMetaObject::invokeMethod(..., Qt::QueuedConnection)`) carrying value types: tree diffs, the selected entity's values with its update stamp and world bounds at up to 20 Hz, the follow target's bounds, staleness changes, the clock's status for the simulation bar when it changes, and scene statistics at 2 Hz ([08 §7](08-scene-management.md#7-ui-synchronisation)). Part B adds the run history (a start, each committed step's samples and markers, markers between steps), the World's and hosts' logs and telemetry, the debug layers (a run's start state and newly known layers), the load's problems and the load replies (`run_details`), each with a default that does nothing |
| Simulation → renderer | `snapshot_buffer` ([08 §6](08-scene-management.md#6-simulation--render-synchronisation-snapshots)) |
| GUI → renderer | Latest-value atomics: camera state, viewport size, debug selection, render settings, screenshot requests |
| Renderer → GUI | Render-graph debug info and GPU timings, about 4 Hz via queued signal |
| Renderer → Qt render thread | Shared frame ring |

### 4.1 Presentation commands
UI commands sent to the simulation thread are of two kinds:
- **Simulation commands** drive the clock: start, pause, resume, single step, stop, set speed ([03 §3](03-simulation-core.md#3-clock-state-machine)).
- **Presentation commands** change only what's shown. The simulation thread applies them in any clock state, re-runs the representation where needed, and republishes the snapshot without a step (coalesced to at most one republish per 16 ms, [03 §4.4](03-simulation-core.md#44-presentation-only-republish)).

| Presentation command | Effect before the republish |
|---|---|
| Select / clear selection | Moves the `selected` instance flag (tree, inspector and viewport picking all send this) |
| Entity visibility, category visibility (*View* menu) | Updates `visibility` and therefore the `visible` instance flag |
| Helper toggles (grid, axes gizmo) | Adds or removes the helper instances |
| Representation settings (lidar colour mode, point size, box edge width) | Re-runs the affected representations, which produces new mesh or material versions. The lidar colour mode and point size are the scenario's `visualization.lidar`, sent as `set_lidar_view` (task 12.9). |
| Labels on or off, per category (*View* menu) | Adds or removes `label` components and their helper entities ([08 §8.1](08-scene-management.md#81-labels)) |
| Trail on or off, per category (*View* menu) or per entity (scene tree context menu) | Adds or removes `trail` components and their helper entities; a new trail starts empty ([08 §8.2](08-scene-management.md#82-trails)) |
| Staleness on or off (*View* menu) | Switches stale entities to or from their dimmed materials ([08 §8.4](08-scene-management.md#84-update-stamps-and-staleness)) |
| `visualization` edits while `stopped` (sun, sky) | Updates the light and `environment` |
| Debug layer on or off, per host ([§11.2](#112-debug-layers)) | Shows or hides the layer's entities; also sends `layers` to the host ([02 §5.9](02-communication.md#59-layers)) |
| World-tile debug colouring (filled, changed, other drive's lighting) | Re-runs the world-tile representation (§12) |
| *Reset* | Destroys all streamed entities, so the republished snapshot has only the helpers (and the world tiles while stopped) |

Camera motion, viewport size, debug-blit selection and render settings are **not** presentation commands: they go straight to the renderer as latest-value state (table above) and need no snapshot.

> **As implemented** (task 12.6, `simulation/simulation_thread.h`):
> - **The loop and the thread are separate.** `simulation_loop` does the work for a time it's given (`handle`, `update`, `next_due`), so tests drive it with a made-up clock. `simulation_thread` runs one on a pool thread, fed by `command_queue`. The scene is created on that thread, because `scene` checks its owner thread, so the controller keeps only the asset cache and the snapshot buffer.
> - **Step 7 of the tick sequence runs at the start of the next tick.** `end_tick` sets `previous_world = world`. Run straight after the publish ([08 §9.6](08-scene-management.md#96-tick-sequence)), it gave a republish between two ticks `world_previous == world_current`, against [03 §4.4](03-simulation-core.md#44-presentation-only-republish). Deferred, the next tick sees the same state, and republishes keep the tick's transforms.
> - **Coalescing** opens its 16 ms window at the first change, so a burst shorter than that gives one republish.
> - **The simulation thread applies the `selected` and `visible` flags** after the representation (step 4), on the entity and the helpers that `represent` it.
> - **The follow target is re-posted when its `display_shape` extent changes**, not its world bounds, which change whenever the target turns.
> - **The representation is reached through `representation::scene_representation`**, the interface 12.8's `representation_system` implements.
> - **The GUI side** is `ui::simulation_bridge`, which implements `gui_sink` with queued calls to the GUI thread.
> - **Part A without a Driver** publishes step 0 with the anchor `{0, start, 0}`. With `--demo-scene`, `demo_scene` ticks at 10 Hz as steps committed while running (anchor `{t_{k−1}, now, 1}`).

## 5. Camera
The camera is a **presentation concept**: it isn't part of the simulation state and doesn't affect determinism. Two modes:

| Mode | Controls |
|---|---|
| **Free fly** | Roams through the 3D world. RMB held + WASD/QE to move, mouse to look, Shift ×4 speed, wheel to adjust speed. |
| **Follow** (default while running) | Chase camera on a vehicle: a `primary` vehicle (a hosted vehicle; with several hosts a picker chooses, the scenario's `visualization.camera.follow.target` by default), or the selected vehicle entity. Offset and lag are configurable (`visualization.camera.follow`), and LMB drag orbits around the vehicle; the orbit offset is kept while following. |

- Following uses the interpolated vehicle pose at render rate, so the chase stays smooth between ticks. Lag is a critically damped spring on the camera position.
- **Follow distance from the target's size.** The configured offset is for a reference radius of 2.5 m (a car). It's scaled by the target's bounding radius ([08 §8.3](08-scene-management.md#83-world-bounds)) divided by that, clamped to 0.5–4×, so a truck and a cyclist are both framed well. The simulation thread posts the target's bounds when the target changes and when its extent changes.
- **Frame selection** (`F`, or double-click in the scene tree) switches to free fly and moves the camera along its current view direction until the bounding sphere of the selection's world bounds fills the view with a 1.2 margin, in 0.3 s with an ease-out. An entity with nothing drawn is framed as a 2 m sphere around its position.
- Switching from follow to free fly keeps the current viewpoint. When the followed entity is deleted, the camera switches to free fly at its last viewpoint.
- **Picking:** clicking the viewport makes the renderer write a 64-bit `picking_id` target (`R32G32_UINT`) in the G-buffer, forward-transparent and overlay passes on that frame, and read back a small window around the cursor ([11 §5.1](11-renderer.md#51-picking)). Opaque geometry, translucent boxes and overlay lines are all pickable. The returned `object_id` maps back to the entity (through `identity`), which is then selected in the tree and inspector.

> **As implemented** (task 12.12, `rendering/camera_rig.h`, `ui/camera_controller.h`):
> - **The frame loop owns the camera** as a `camera_rig`, Qt-free maths that it advances once per frame. The GUI changes it through `frame_loop::update_camera`, under the controls' lock: the mode, the held motion keys, mouse deltas, the follow subject and frame selection. `ui::camera_controller` only maps Qt's input onto those calls.
> - **The follow camera reads the target's drawn pose.** The simulation thread's follow target names a drawn instance that moves rigidly with the target (the target's own mesh, or its display shape's first part, `scene_representation::pose_part`) and where the target sits relative to it. Each frame, the loop finds that instance in the snapshot it renders and interpolates it as extraction does (`drawn_target_world`), so the camera and the vehicle never disagree. That settles the task list's open point.
> - **Follow** places the offset in the target's heading frame (yaw only, so a pitching vehicle doesn't tilt the view), scaled by half the posted bounds' diagonal over 2.5 m. The eye and the point looked at, 1 m above the target's origin (scaled), each follow an exact critically damped spring with ω = 2 / lag. The orbit adds an azimuth and an elevation, clamped to −5°–85°. Without `visualization.camera` (the scenario comes with Part B), the defaults are 04 §2.2's.
> - **Switching to follow keeps the viewpoint** because both springs start from the current camera, the look point along its view direction. Losing the follow target switches to free fly; following before there's a target holds the camera.
> - **Free fly** also takes over from follow on an RMB drag or a motion key, so the camera can always be grabbed. The speed starts at 10 m/s, and each wheel notch multiplies it by 1.25 (0.5–500 m/s).
> - **Frame selection** fits the narrower of the vertical and horizontal fields of view. An entity with nothing drawn is framed as a sphere 2 m across around its position, which `reflected_entity::world_position` now carries.
> - **A click** is an LMB press and release that moved less than 4 logical pixels. Its pixel × the device pixel ratio goes to `frame_loop::request_pick`. The pick result selects through the selection model (§6), or clears it when nothing was hit.
> - **Frame selection waits for the selection's values** (task 12.14). A double-click in the scene tree selects and frames at once, before the simulation thread has posted the new selection's bounds, so `frame_selection` remembers the request and frames when they arrive, unless the selection changed meanwhile.

## 6. Panels and controls

```
┌──────────────────────────────────────────────────────────────────────────────────────┐
│ File  Edit  Simulation  View  Render  Help                                           │
├──────────────────┬───────────────────────────────────────────┬───────────────────────┤
│ Scene Tree       │                                           │ Inspector             │
│  ▸ world (412)   │                                           │  identity             │
│  ▸ routes        │              3D viewport                  │  transform            │
│  ▾ host-a vehicle│            (QQuickRhiItem)                │  vehicle              │
│     roof_lidar   │                                           │  control.steering     │
│  ▸ actors (37)   │                                           │  collision.state      │
│  ▸ host-a belief │                                           │                       │
├──────────────────┴───────────────────────────────────────────┴───────────────────────┤
│ timeline  ──●────────◆──────▲───────────────│──────────────────────────────          │
│ ▶ ❚❚ ⏭ ■  speed [1.0x ▾]  t = 12.340 s  step 617/6000  effective 0.93x  World ● host-a ● │
├──────────────────────────────────────────────────────────────────────────────────────┤
│ [Log] [Plots] [Cameras] [World] [host-a] [Render Debug]                              │
└──────────────────────────────────────────────────────────────────────────────────────┘
```

| Panel | Content |
|---|---|
| **Menus** | File: New, Open, Save, Save As, Export Run, Recent, Screenshot ▸, Exit. Edit: Undo, Redo, Run Settings. Simulation: Connect, Start Local Processes, Start, Pause, Step, Stop, Reset, Speed ▸, Pause On ▸ (marker kinds). View: panels, camera mode, frame selection, helpers, visibility, labels and trails per entity category, stale entities, debug layers ▸ per host, world tiles ▸ (LOD bias, debug colouring). Render: debug view, AO/TAA/shadows toggles, tonemapper, exposure, statistics overlay. Help: About, Open logs folder. |
| **Scene tree** | `scene_tree_model` over all entities, with hierarchy, name, category icon and a visibility toggle; world tiles under one collapsed `world` group. Stale entities get a marker when staleness is on. Context menu: *Frame selection*, *Show trail*. Search filter, lazily populated large groups. Entities appear and disappear as the World and the hosts create and delete them. |
| **Inspector** | Read-only view of the selected entity: reflected component values ([08 §3](08-scene-management.md#3-components)) and its properties grouped by their dotted keys, with units, and when its source last created or changed it ([08 §8.4](08-scene-management.md#84-update-stamps-and-staleness)). Numeric properties have a *Plot* button (§11.3). Values refresh at 20 Hz while running. |
| **Timeline** | Under the viewport: markers of the run so far, the current step, pause-on-marker kinds (§11.4) |
| **Simulation bar** | Start/Pause/Step/Stop, speed (0.1× … 10×, max), simulation time, step index / `step_count`, effective speed ([03 §5.1](03-simulation-core.md#51-effective-speed-s_effective)), one status light for the World and one per host (connected, *busy* with the phase and duration from `world_status` after `long_step_notice`, *waiting for host-a*, unresponsive, faulted, disconnected, *waiting (debug mode)*, *suspended?*, [02 §8](02-communication.md#8-failure-handling)), with a tooltip |
| **Run editor** | Tabs for the scenario, the world setup and each host setup (§6.1). Worlds, windows, routes and spawns come from the World's catalogue; models and their schemas from each host's; sensor models and their schemas from the World's. Without a bound World or host the values can still be edited as text but aren't checked. |
| **Plots** | Signal plots (§11.3) |
| **Cameras** | One panel per camera sensor, and the sensor check view (§11.1) |
| **World** | Connection details, debug-mode indicator, the world catalogue, GPU and its features, the run frame (anchor cell, WGS84 origin), tile residency and prefetch, per-step timing breakdown (actors, advance wait, compose, contacts, sensors, observe wait, publishing), scene stream rate |
| **Host panel** (one per host) | Connection, `build_id`, debug-mode indicator, the model and its effective parameters, the sensors with their effective parameters and keys, privileged requests used this run (marked) and switched off, actuation delay when not 0, debug layers (§11.2), per-step timings (advance, observe, publishing) |
| **Render debug** | The render graph's passes and resources; the debug blit ([11 §11](11-renderer.md#11-debug-blit-pass)); memory statistics |
| **Log** | Local, World and host logs, tagged by source and step, with level, logger and source filters and text search. Faults are highlighted. Clicking a marker on the timeline filters to that step. |

**Selection is shared** by the scene tree, the inspector and viewport picking: one selected entity id lives in a `selection_model`, and all three follow it. Selecting in the tree shows that entity in the inspector, and picking in the viewport selects it in the tree (expanding its parents). When its source deletes the selected entity, the selection clears.

> **As implemented** (task 12.13, `qml/main.qml`, `ui/selection_model.h`, `ui/log_model.h`):
> - **The window** is an `ApplicationWindow`: the menu bar, a horizontal `SplitView` (scene tree, viewport, inspector) above the simulation bar, and a vertical `SplitView` with the bottom tabs. *View → Panels* shows and hides the scene tree, the inspector, the simulation bar and the bottom tabs. The window's geometry, which panels are shown, the splitters (`SplitView.saveState`) and the bottom tab persist with `QSettings` (§8). The Driver tab is a placeholder until Part B.
> - **Entries without a backend** are drawn disabled with a tooltip saying when they come: Part B for the scenario, the Driver and the clock (including *Speed*), "not available yet" for screenshots and the *Render* menu's rendering entries until 12.15, which gave them a backend. A disabled item gets no hover, so `PendingMenuItem` stays enabled for the pointer, looks disabled and does nothing; the simulation bar's controls sit in an enabled wrapper with a hover handler.
> - **The View menu** posts presentation commands through `ui::view_options`, which starts from the simulation thread's own start (`presentation_state::from_settings`). *Simulation → Reset* posts `reset_scene`.
> - **The selection model resolves helpers itself.** It keeps the hierarchy from the tree changes, which now carry a hidden helper's `owner` (08 §7), so a pick on a label selects its vehicle as `selection_target` would, and selecting the vehicle again sends nothing. An id the tree doesn't have clears. It doesn't read the simulation thread's selected-entity updates back: a late update from before a newer selection can't undo it. When the selected entity or an ancestor is removed, it clears without sending anything, since the simulation thread cleared its own.
> - **The tree changes reach every receiver:** `simulation_bridge` emits each batch (`tree_changes_received`) instead of keeping them for one taker.
> - **The simulation bar** reads `simulation::simulation_status`, a new `gui_sink` message the simulation thread posts at startup and whenever the clock changes: the state (03 §3), whether it's local, the step, the step count, the time and the effective speed. In Part A it's local, running at 1× with the demo scene and stopped without it, and the Driver's status reads "local scene".
>   Part B (12.21) adds a status light per process (the World, then each host: green, amber while loading, busy or waiting, red when unresponsive or faulted, grey when disconnected, suspended or stale, with the detail as its tooltip), what a long step waits for, what paused the run on a marker, and the banner's failure. The controls follow the clock's state (*Start* doubles as *Resume*), and *Simulation → Pause On* keeps its marker kinds in `workbench.yaml`'s `inspection.pause_on`; a scenario's `visualization.pause_on` replaces them for its run, and the menu's change applies to the run at once.
> - **The Log panel** is fed by `ui::log_sink`, an spdlog sink added to every logger with `avis::log::add_output` (13 §7). It keeps the records between two takes and wakes the model once per batch; `log_model` is a ring of 10,000 records, oldest first, and `log_filter_model` filters by minimum level, logger and text (ignoring case). Faults are error and critical records, drawn on a red band in bold. What's logged before the controller exists (the configuration's messages) isn't in the panel; it's in the file.

> **As implemented** (task 12.14, `ui/scene_tree_model.h`, `ui/inspector_model.h`, `ui/statistics_model.h`):
> - **The scene tree** (`SceneTree.qml`, a `TreeView`) is built from the same tree changes as the selection model. Each row has a category badge, the name, a *stale* marker and a visibility check box (`set_entity_visibility`, the entity's own flag, not its category's). Hidden entities aren't in it, and neither is anything under them. Children are in the order they appeared (added, moved in or unhidden). The context menu has *Frame Selection*, *Show Trail* (`set_entity_trail`, checked from the entity's own choice, otherwise its category's) and *Visible*. A click selects, a double-click selects and frames, and a click left of the name expands. A selection made elsewhere expands the row's parents and scrolls to it (`indexOf`, `expandToIndex`, `positionViewAtRow`).
> - **Large groups are paged:** a parent shows its first 500 children, and `fetchMore` adds 500 at a time. A child that arrives while every earlier one is shown and there are fewer than 500 is shown at once; later ones wait for a fetch. The last row shown of a parent with more has the `more` role, and its delegate asks for the next page when it's created, so scrolling to the end of a group loads the rest. Reaching an entity (`index_of`) fetches the pages up to it. The search (`scene_tree_filter_model`, names containing the text, ignoring case, with their ancestors) makes the tree show every child while it's active, so it searches the whole scene.
> - **The stale marker** comes from the simulation thread's stale changes, which the bridge now also emits as they arrive (`stale_changes_received`).
> - **The inspector** (`Inspector.qml`) shows the posted `reflected_entity` as sections: *updates* (created, pose, properties, geometry and latest, as *"1.2 s ago (step 1234)"* relative to the simulation bar's time, or *never*), each reflected component with its fields and units, *properties* grouped by their dotted keys, and *bounds* (minimum, maximum, size, world position). The reflected `update_stamp` component is left out: the updates section shows it relative to the time. Values are formatted with three decimals (vectors as `(x, y, z)`, durations in seconds).
> - **Updates keep the rows.** A new value for the same entity is a `dataChanged` on its row; rows that come or go are inserted or removed by their key, so the view's expansion state survives the 20 Hz refresh. The stamps re-format in place when the time changes. Another entity, or none, resets the model, and a new entity starts fully expanded.
> - **Entity ids reach QML as decimal strings** (`ui/entity_key.h`): ids use all 64 bits (the source is in the top byte, so the demo scene's and the helpers' ids are above 2^56), and a QML number is exact only below 2^53. The selection's `selectedId`, the tree's `entityId` role and the inspector's `entityId` are strings, and QML selects with `selectId`.
> - **The statistics overlay** (*Render → Statistics Overlay*, kept with the layout) sits over the viewport's top-left corner and takes no input. It shows the scene statistics (08 §8.5), the geometry budget's use and reduction level (§9.1), and the frame loop's counters with the GPU time of the last timed frame and its six slowest passes (`frame_debug_information`, about 4 Hz).

> **As implemented** (task 12.15, `ui/render_debug_model.h`, `ui/render_options_model.h`):
> - **The Render Debug panel** (`RenderDebugPanel.qml`) lists the last frame's passes (a queue colour: graphics blue, compute orange, copy green; the GPU time; culled passes struck through) and resources (qualified name, format, size, imported or aliased), with the frame's totals and the transient memory: the heap, the resources in it, aliased and not, and what aliasing saves. The rows refresh in place (`dataChanged`) while the graph keeps its passes and resources, about 4 Hz.
> - **A click on one of the main view's resources** selects it for the debug blit: the ones `scene_renderer` can show (its debug resources and `cluster_lights`, not `ldr_color` nor the histories). Each starts with a mode and range that fit it (`debug_defaults`: linear depth over 0 to 200 m, the octahedral normal, velocity over 16 texels, the cascade index, the cluster light count over 0 to 32, luminance over 0 to 10 for HDR colour). The mode, the channels (raw only), the range, the mip and slice (within the resource), and fullscreen or picture-in-picture (corner, scale) then change it; each change sends `frame_loop::set_debug_blits`. *Render → Debug View* shows or hides the selection, and opens the panel when there is none.
> - **The pixel inspector:** hovering the viewport with Alt held sends `frame_loop::request_inspection` at the cursor in device pixels; the value (RGBA, integer channels, the stored and linear depth, or the cluster's lights) shows next to the cursor and in the panel. A late result for an earlier selection is dropped.
> - **The Render menu** toggles AO (an intensity of 0, which leaves GTAO out; on restores the configured intensity), TAA and shadows, and picks the tonemapper and the exposure (*Exposure…*: automatic, or a manual EV100 from −6 to 20). They're `rendering::render_options` (§4.1), which gained `shadows`: `scene_renderer::set_shadows_enabled(false)` gives every view no cascades, as a sun that casts none. They start from `render` and go back into it (§8).

> **As implemented** (task 12.26, `ui/process_panels.h`, `qml/WorldPanel.qml`, `qml/HostPanel.qml`, `qml/PanelSections.qml`):
> - **The tabs.** The Driver placeholder became a *World* tab (titled *World — {world_id}* once bound) and a tab per scenario host (*host-a (unbound)* until one is bound), after *Render Debug*. Every panel is a list of sections of label and value rows (`panel_section`), which one QML component draws, so the panels differ only in what `process_panels` puts in them.
> - **What feeds them.** The bindings' `describe` replies (connection, versions, `build_id`, debug mode with its lease, the world catalogue, the GPU with a marked row when a required feature is missing); the open run's host setups (the model and its parameters, the sensors, the privileged switches that are off, the actuation delay when not 0); a successful load's replies, through the new `gui_sink::run_details_received` (the run frame's anchor cell, WGS84 origin, epoch and step count; each host's effective parameters, loaded sensors with `sensor_id` and key, and the privileged requests switched on, which are marked); the telemetry, through `remote_logs`, which now also subscribes to each process's telemetry key and keeps only the latest sample per source (`gui_sink::telemetry_received`, counters with `tiles.*` and `prefetch.*` first); and the run history. Before a load, a host panel shows its setup's values; after, the host's.
> - **Timings and stream rate** are read from the run history: the last step's `timing.<process>.<phase>` samples with their total, and the new `stream.<source>.messages` samples (the step result's source ranges), shown as the last step's count and the average over the last 100 steps. The panels rebuild at most 4 times a second while steps and telemetry arrive.
> - **Show in 3D** is a check box on each lidar's row, sent as the new `set_lidar_shown` command, which shows it from the first step not sent yet (`sensor_observer::show`). The observer belongs to a run, so the panels keep the choices and send them again after each load. No lidar is shown by default; the open point's proposal (the followed vehicle's lidars) isn't implemented.
> - **Debug layers** in a host panel are a filter of the layer model (12.23) on the host's rows, without its host row; its `setChecked` forwards to the layer model, so the panel and *View → Debug Layers* stay the same state.

### 6.1 Editing workflow
- Editing is available only in `stopped`. Controls are disabled otherwise, and a banner explains why.
- The run editor shows the **scenario, the world setup and each host setup as tabs** ([04 §2.7](04-scenario-and-dataset.md#27-editing-rules)). Every edit is a `QUndoCommand` on the run-file model, across tabs; each tab shows its dirty flag. *Save* writes every changed file. Files whose pinned hash differs on open are marked **changed** and need accepting before *Start* ([04 §2.6](04-scenario-and-dataset.md#26-hashes-and-changed-files)).
- *Start* validates the run files ([04 §2.5](04-scenario-and-dataset.md#25-validation)). Errors open the problems list, and clicking an entry jumps to the field in its tab. The World's and hosts' `load` diagnostics land in the same list.
- **Parameter forms**: the model's parameters and each sensor's model parameters are edited in a form generated from their schema ([05a §4](05a-driver-host.md#4-parameter-schemas)): type-appropriate controls, default, range, unit and description, checked as you type. YAML a schema doesn't cover falls back to the raw YAML editor.
- **Rebuilding a model**: the model is part of the Driver Host binary. After a rebuild, *Start* restarts a local Driver Host whose binary changed (§13) and rebinds it; a remote host is restarted by the user and rebound at the next load. The World stays up.
- **Window and spawns**: the window's frame fields show the approximate time next to each frame and accept seconds; spawns and routes are chosen from the world setup, and a spawn can be picked by clicking on the world mesh while stopped (it becomes a `pose` spawn on the ground below the click).

> **As implemented** (task 12.25, `simulation/run_file_model.h`, `simulation/open_run_provider.h`, `ui/run_editor_model.h`, `ui/commands/run_commands.h`):
> - **Files.** `run_file_model` wraps `run_document` with the File menu:
>   - *Open* reads the run with `load_run`, and *Save* writes every changed file with `save_run`. A new setup without a path gets one next to the scenario (`<scenario>.world.yaml`, `<host id>.host.yaml`). A scenario never saved needs *Save As*.
>   - *Save As* saves the current tab's file at a new path. `run_document::set_path` rewrites the references to it, or a host setup's to its meshes, relative to their new folders, and the file is written even when unchanged.
>   - *Export Run* and *Revert* work on the whole run. *New*, *Open* and *Recent* ask before dropping unsaved edits.
>   - Opening, saving and exporting wait on the GUI thread, since the files are small.
>   - The autosave writes `<file>.autosave` for each dirty file. It runs two minutes after the first edit since the last autosave, and on a fatal error (12.16's hook).
> - **Changed files** are listed above the form with *Accept Changes*. That runs `run_document::accept_changes`: each changed or unpinned pin takes its file's hash, and the files holding those pins become dirty, so the next save writes them. *Start* is refused until then. It's also refused while the run has local errors.
> - **Undo.** Every edit is a `QUndoCommand` on one `QUndoStack`:
>   - `setter_command<V>` wraps one setter. Since each setter returns the previous value, redo and undo both apply the value held.
>   - `insert_command<V>` pairs an add with its remove.
>   - A setter that refuses makes its command obsolete, so the stack drops it. Undo and redo are edits too, so they're refused while the simulation isn't stopped.
> - **The form** is a list of typed rows per tab, each keyed by the path its diagnostics use, in sections. `RunEditor.qml` draws them as text fields, check boxes, editable combo boxes and the raw YAML. The rows cover the values `run_document` has setters for, apart from these:
>   - Added actors and routes are shown read-only.
>   - The follow camera, the debug layers and the plots stay in the file.
> - **Parameter forms.** A model's or a sensor's schema gives a row per leaf field, with its type, unit, range, default and description as the hint. Each value is checked as you type with `validate_value`. An edit rewrites the block with yaml-cpp (`ui/parameter_yaml.h`), and an empty value removes the key, so the default applies. The raw block is always the section's last row.
> - **Frames.** A frame field takes seconds (`12.5s`) and rounds them to the nearest frame. Its hint shows the approximate time. Both need the World's frame count, which `world_entry` doesn't carry yet (15.8), so in practice frames are typed.
> - **Spawn picking.** *Pick* on a pose row, or *Pick New Spawn*, arms the next viewport click. The camera controller casts the ray through the cursor, and the spawn becomes a `pose` spawn where the ray meets the plane z = 0, facing the view. The pose has no z, so the World puts it on the ground (02a §6.2). The ray isn't cast against the mesh.
> - **The problems list** (the *Problems* tab) collects these diagnostics:
>   - the files' parse diagnostics and `validate_local`
>   - the catalogue checks once a World is bound, with the hosts in scenario order up to the first one without a bound process
>   - the last load's diagnostics, located with `from_world_diagnostics` and `from_host_diagnostics`. A problem whose process is a scenario host id is that host's. They're reported through the new `gui_sink::load_problems_received`, and an edit clears them.
>
>   A click shows the run editor at the row with that path, or the nearest one.
> - **Start.** `open_run_provider` turns the open run and the connection thread's bindings into a `network_run`:
>   - It refuses without a run, with the run file model's refusal, without a bound World, or when a scenario host has no bound host in its slot.
>   - The load requests come from `run_files_protocol.h`, with the debug modes from the describes.
>   - The meshes go by content hash, with the scenario's `pause_on` and plots.
>   - `workbench.yaml`'s `lockstep` section isn't read yet, so the communication timeout and the long-step notice keep their defaults (5 s, 2 s).

### 6.2 Connecting a World and hosts
- *Connect* runs Zenoh **scouting**, connects to the peers that reply and sends `describe` to each ([02 §2](02-communication.md#2-zenoh-topology-discovery-and-binding)). The dialog lists every World and host found, with id, machine, version, catalogue (worlds, or models), debug mode and whether it's bound to another session; the user picks one World and, for each host id the scenario names, a host. Two peers reporting the same World or host id are shown as a conflict and can't be bound until one is restarted with another id ([02 §2](02-communication.md#2-zenoh-topology-discovery-and-binding)). *Refresh* scouts again.
- Choosing runs `connect` on each, telling each host the scenario id it takes for the session (`as_host_id`, [02 §5.4](02-communication.md#54-connect--disconnect)); a host's own id can differ. *Start* requires a bound World and every host the scenario names, with matching World–host API majors.
- At startup the Workbench scouts once in the background and rebinds the last used World if it's available and unbound, or starts local processes when configured (§13). It doesn't open a scenario, so hosts are connected once one is opened: for its host ids, the last used hosts are picked when they're available and unbound.
- **A host's slot is fixed while it's bound** (A-98). When the open scenario names a bound host differently (another scenario opened, or the id edited), the Workbench disconnects it and connects it again with the new `as_host_id`; this happens only in `stopped`, like any edit. Opening another scenario, a displaced host takes the slot it had there last, else the one at its old position, else the first free one; without a free slot it's disconnected.
- **A thread of its own.** Scouting, links and requests block, so the network session, discovery and binding run on the *connections* thread (`connection_thread`), which takes the dialog's commands in order and publishes a `connection_state`: the peers found, what's bound with its endpoints, and what couldn't be done. The session opens with the first command that needs it; without a last used World, and with `--demo-scene`, that's when *Connect* is opened. A network that can't be opened is a message in the dialog, not a fatal error. At exit everything is disconnected, within 2 s.
- **A refresh and what's bound.** A bound process that answers without this session has restarted, and is dropped. One that doesn't answer stays bound: a process paused in a debugger is the coordinator's to judge ([02 §8.1](02-communication.md#81-with-a-process-in-debug-mode)). Binding a World of another World–host API major disconnects the hosts that don't match.
- **Dependency direction**: the lockstep coordinator, the run-file validation and the panels depend on two small interfaces, `world_endpoint` (describe, connect, disconnect, load, step, unload, asset, and capture with its payloads, 12.28) and `host_endpoint` (describe, connect, disconnect, load, unload, layers), not on Zenoh. `zenoh_endpoints` implements them; tests use fakes (the fake World and fake host of [13 §6](13-build-and-quality.md#6-testing-strategy)). The coordinator holds one `world_endpoint` and a list of `host_endpoint`s, so a second host is a second list entry, not new code.
- **The coordinator** is a plain object on the simulation thread. It carries out `tick_controller`'s `send_load`, `send_step` and `send_unload`, and reports what came of them as events, which the loop hands back to the controller: the load finished (with every diagnostic), the step completed (its messages are in the scene stream), the step failed (02 §8's failure, the process, whether a retry can mend it), the unload finished. Replies and heartbeats are queued by the threads that receive them. It owns the inactivity timer (02 §7.2 rule 5) and the per-process status the simulation bar shows.
- **The tick loop** (`simulation_loop`, 03 §4.2) drives `tick_controller` with the simulation commands and the coordinator's events, and carries out its actions through a `lockstep_run`: the coordinator with its scene stream, sensor observer and watches (`network_run`), or a scripted one in tests. *Start* asks a `run_provider` for a run, which checks the run files and the binding first; its refusal goes on the banner. *Reload run* keeps the run: the controller stops without the unload and starts again, and the World's `load` restarts it at step 0. A committed step is applied in 03 §4.3's order before the controller hears of the commit, and published with the anchor it gives. The loop keeps its own coalescing of presentation republishes (03 §4.4), which also covers the representation's deferred work, and republishes with the controller's anchor.

### 6.3 Screenshots
Available in every clock state, from *File → Screenshot* and a toolbar button over the viewport:

| Command | Shortcut | What it captures |
|---|---|---|
| *Viewport* | F12 | The 3D viewport at its current pixel size, rendered by the Avis renderer ([11 §12.1](11-renderer.md#121-screenshot-capture)). No Qt UI. The debug blit is included only if *Include debug view* is ticked. |
| *Custom resolution…* | Shift+F12 | A dialog with width and height (presets 1920×1080, 2560×1440, 3840×2160, 7680×4320, or the last used value) and *Include debug view*. Rendered offscreen with 8-sample accumulation ([11 §12.1](11-renderer.md#121-screenshot-capture)). |
| *Window with UI* | Ctrl+F12 | The whole window, panels included, through `QQuickWindow::grabWindow()` on the GUI thread. The viewport shows the frame Qt is currently displaying. The `QImage` is saved as PNG on a parallel worker. |

- When the file is written, a toast shows the file name with *Open* and *Show in folder*. Errors (VRAM limit, disk) appear as a toast and in the log.
- Configuration (`workbench.yaml` → `screenshots`):
  ```yaml
  screenshots:
    folder: ""                       # empty = %USERPROFILE%/Pictures/Avis
    custom: { width: 3840, height: 2160 }   # last used custom resolution
    include_debug_view: false
  ```
- **Video capture** of the viewport is out of scope for this iteration ([00 §3](00-overview.md#3-scope-of-iteration-2)).

> **As implemented** (task 12.15, `ui/screenshot_controller.h`):
> - **The commands** are *File → Screenshot* actions with the shortcuts, also in a *Screenshot* menu over the viewport's top-right corner. *Include Debug View* is a checkable entry there too, kept as `screenshots.include_debug_view`; F12 sends it with the viewport request. Shift+F12 opens `ScreenshotDialog.qml` (the presets, or the last used size, up to 7680 × 4320); its size and tick are written back to `workbench.yaml` as `screenshots.custom` and `screenshots.include_debug_view` when they change.
> - **File names** are `avis-<scenario>-step<k>-<yyyyMMdd-HHmmss>.png`, the scenario's characters outside `[A-Za-z0-9._-]` replaced by `_`. Two in the same second get `-2`, `-3`, …, also against names given but not written yet. The folder is `screenshots.folder`, or the Pictures known folder's `Avis` (`%USERPROFILE%/Pictures/Avis` unless the user moved Pictures), created on demand.
> - **The metadata** comes from the controller: in Part A the scenario is `demo` with `--demo-scene` and `local` without, the step and time are the simulation bar's, there is no Driver id, and the render settings are the `render` section with the Render menu's changes, as flow YAML. The renderer fills the camera for its own screenshots; a window screenshot records the frame loop's camera (`rendering::screenshot_camera_text`, now public).
> - **Window with UI** grabs the window on the GUI thread, then encodes it on a parallel worker with the renderer's `encode_png` (the same text chunks) and writes it with the IO layer's atomic replace. The controller's destructor waits for those writes.
> - **The toast** (`Toast.qml`) sits at the bottom of the viewport: *"Viewport screenshot saved: <file>"* with *Open* and *Show in folder* (Explorer with the file selected), or the failure on a red band. Every result is logged too, failures as errors.

## 7. Error presentation
- Startup capability failure ([09 §4.4](09-rhi.md#44-capability-gate)): a modal dialog naming the missing feature (for example *"Shader Model 6.6 is required; your GPU/driver reports 6.5"*), then exit.
- Startup shader failure (§10): a missing or malformed `manifest.yaml`, a missing blob, a hash mismatch or a missing shader. A modal dialog with the message (file, line and key path for manifest errors) and the log path, then exit (§10.3).
- Lockstep failures and faults ([02 §8](02-communication.md#8-failure-handling)), meaning silence or a fault, not slowness: the simulation pauses, a non-modal banner over the viewport names the World or host and offers *Retry step*, *Reload run* (re-sends `load` to the World and every host, restarting at step 0) or *Stop*, and the detail goes to the log. A `host_fault` also puts a marker on the timeline, so the step stays inspectable. With a process in debug mode, timeouts and liveliness loss don't pause ([02 §8.1](02-communication.md#81-with-a-process-in-debug-mode)).
- A World without DXR 1.1: *Start* is refused with the World's `gpu_unsupported` diagnostic.

> **As implemented** (task 12.21): the simulation thread puts the failure in the status (`simulation::run_failure`: the failure, the process, the step, the message, and which of the three actions apply), and the GUI shows or hides the banner when it changes. *Retry step* only after a failure while paused; after a fault (a `host_fault`, a lost process, a refused load) only *Reload run* and *Stop*. A fault between steps (a process lost while nothing is in flight) pauses the clock the same way. A refused load stops the clock and shows the World's or host's message with its error diagnostics, `gpu_unsupported` among them. *Stop* takes the banner down.
- Unrecoverable render error (device lost): a modal dialog with the log path, then a controlled exit. The scenario is autosaved first if dirty.

> **As implemented** (task 12.16, `ui/error_reporter.h`, `ui/fatal_error_dialog.h`, `qml/Banner.qml`):
> - **One dialog** for every fatal error: the configuration (before the runtime starts, from `main()`), the capability gate, the shaders, any other startup failure, and a lost device. Each has its own title (*"The renderer's shaders could not be loaded"*, *"The graphics device was lost"*, …); the text is the error's message (which carries the file, line and key path for `workbench.yaml` and `manifest.yaml`), the log's path when there is one, and that the Workbench closes. `ui::classify_graphics_failure` sorts `render_system::create`'s errors: the RHI's gate kinds are *capability*, the `rendering::shader_loading_step` prefix is *shaders*.
> - **It's a native message box**, not a QML dialog. Qt Quick renders on the renderer's D3D12 device, since D3D12 keeps one device per adapter in a process (§3.1), so a forced removal takes Qt's device too, and a QML dialog may not draw then. Qt 6.11 has no native `MessageDialog` on Windows. A configuration error also comes before the QML engine exists. `main.qml`'s `startupError` dialog is gone.
> - **The fatal path** is `ui::error_reporter::report_fatal`. The first error is logged as critical and wins. For a lost device, the autosave hook runs first (a no-op until the scenario model, 12.20). Then, from the event loop, the dialog is shown over the window, then `QCoreApplication::exit(1)`. `main()` tears down in the order of §3.4. `render_system`'s destructor treats `rhi::device_lost` from `wait_idle` as done, since nothing more runs on a lost device. Debug builds have *Debug → Remove Graphics Device* (`rhi::render_hardware_interface::remove_device_for_testing`) and *Show Test Banner*.
> - **The banner** (`Banner.qml`) sits across the top of the viewport. It shows the message and one button per action, plus ✕. A new banner replaces the one shown. An action hides the banner, then runs. The message is logged as a warning. A fatal error takes the banner down. Part B's lockstep failures (12.19) are its first users.

## 8. Settings persistence
`workbench.yaml` ([01 §7](01-system-architecture.md#7-configuration)) holds the render settings, Zenoh configuration (scouting timeout), the tile cache, local processes, inspection defaults (pause-on-marker kinds, signal history limit), the last used World and hosts and recent files. Window geometry and panel layout are kept with `QSettings` (registry), since they're per-user UI state.

> **As implemented** (task 12.16, `ui/configuration_store.h`):
> - **The store** owns the configuration `main()` loaded. Every change goes through `update()`, and a change that makes a difference starts a 500 ms timer, so a burst (the exposure slider) is one write. `QCoreApplication::aboutToQuit` and the store's destructor flush what's left. Writes use `save_workbench_configuration` (a temporary file renamed over the old one). A failed write is logged once until one succeeds, and the change stays pending.
> - **The Render menu** goes back into `render`: `ao.enabled` and `shadows.enabled` (new keys, default `true`, 11 §14), `taa.enabled`, `tonemapper` and `exposure`. The AO intensity stays the configured one, and `render_options::from_settings` turns `ao.enabled: false` into an intensity of 0.
> - **The View menu** goes into `ui.view`: `{ grid, axes_gizmo, hidden, labels, trails, stale_entities }`, the three lists being entity category names. `ui.view` is absent until a toggle changes. Then `presentation_state::apply(view_toggles)` sets the View menu and the simulation thread's first state from it (`simulation_settings::view`). Per-entity choices (the scene tree's check boxes and trails) aren't kept.
> - **Recent files** are `ui.recent_files`, most recent first, at most 10. A file opened again moves to the front, matched lexically normalised and without case (`add_recent_file`, `same_recent_file`). A hand-edited list is capped and de-duplicated on load. *File → Recent* lists them, with *Clear Recent Files*. Opening one, and adding to the list, come with the scenario model (12.20). `ui.last_world` and `ui.last_hosts` (`{ scenario id: host id }`) are what was bound last (§6.2). The `zenoh` section is read ([02 §2](02-communication.md#2-zenoh-topology-discovery-and-binding)) and written back as it was.
> - **Screenshots** write `screenshots.custom` and `include_debug_view` through the same store.

## 9. Scene representation
The **scene representation** (`avis::workbench::representation`, `apps/workbench/representation/`) is the layer between the streamed scene (World and hosts) and the scene-agnostic renderer ([11 §2.1](11-renderer.md#21-scene-agnostic-boundary)). It runs on the simulation thread at the end of `apply_result` ([03 §4.3](03-simulation-core.md#43-apply_resultk)). For each streamed component it ensures the entity, or helper child entities, carry `mesh`, `material` and `render_options` components. The snapshot then picks those up like any other mesh. It never interprets what an entity *means*: it only looks at display shapes, geometry and sweeps.

| Streamed content | Representation | Draw layer |
|---|---|---|
| `display_shape` `box` | Instance of the shared unit-cube mesh scaled to `extent`, with a translucent material in the entity's colour and opacity (`alpha_mode = blend`), **plus** a child instance of the shared unit-cube **edge line mesh** with an unlit material in the same colour | faces: `world`; edges: `overlay` |
| `display_shape` `vehicle` | The proxy glTF mesh (`data/assets/vehicle_proxy.glb`) scaled to `extent`. Opacity below 1 (for example a ghost host's vehicle) uses a translucent "ghost" material. | `world` |
| `display_shape` `mesh_asset` | The glTF with that hash, one instance per node with a mesh, in the entity's frame and not scaled; the vehicle proxy while it loads and when it can't be loaded (`gltf_models`) | `world` |
| `display_shape` `axes` | Small shared axes line mesh | `overlay` |
| `display_shape` `frustum` | Line mesh built from the horizontal and vertical field of view and range | `overlay` |
| `belief_geometry` chunk | One mesh per chunk, created or rewritten through `asset_cache::create_mesh` / `update_mesh` with the chunk's topology, vertex colours and normals; material from the chunk `style` (colour, opacity, lit or unlit, line width, point size). `points` chunks are progressive point meshes. | `world` or `overlay` from the style |
| `lidar_points` sweep | One progressive point mesh per kept sweep, placed at the sweep's sensor pose; colour by intensity, height, ring or uniform (`visualization.lidar.color_mode`); lit point material with `point_size` | `world` |
| `label` | A child helper entity at the label's anchor with a glyph-quad mesh on the font atlas, plus a background quad; rebuilt only when the text changes, at most every 250 ms. `screen_aligned`, with the style's `maximum_view_distance`, not pickable ([08 §8.1](08-scene-management.md#81-labels)) | `overlay_on_top` |
| `trail` | A helper entity under `helpers` with world-space line meshes in blocks of 128 samples; only the newest and oldest blocks change per tick ([08 §8.2](08-scene-management.md#82-trails)) | `overlay` |
| Stale entity (when enabled) | The entity's instances switch to dimmed variants of their materials (opacity × 0.4, desaturated), created once per material ([08 §8.4](08-scene-management.md#84-update-stamps-and-staleness)) | unchanged |
| World grid and axes gizmo | Workbench helpers: static line meshes | `overlay` (grid), `overlay_on_top` (axes gizmo) |
| Selection | The `selected` instance flag on the selected entity's instances | — |

- The representation owns a small library of shared meshes (unit cube, unit-cube edges, axes, vehicle proxy) and materials, created once through the asset cache.

> **As implemented** (task 12.8, `representation/representation_system.h`):
> - **Change tracking** uses the registry's `on_construct`, `on_update` and `on_destroy` signals for `display_shape` (EnTT 4 has no `observer`), so a tick visits only what changed. A change of the box settings re-runs every shape.
> - **Every shape is drawn by helper children** with `represents { entity }`, created through `entity_description::represents` (08 §9.5), so the extent is the child's scale. A box has two (faces, edges), the other shapes one.
> - **The vehicle proxy is procedural** (body, cabin, wheels), standing on the ground with its body 0.3 × length forward of the rear axle. `data/assets/vehicle_proxy.glb` doesn't exist yet.
> - **The selection and visibility flags** are set by the simulation loop after step 4 (§4.1, task 12.6), not by the representation.
> - The loop calls `scene_representation::detach` before its scene is destroyed, which drops the signal connections.
>
> **As implemented** (task 12.9, `representation/geometry_representation.h`, `lidar_representation.h`):
> - **Belief geometry chunks** are helper children at the chunk's origin. Changes are found by an XXH3 hash of each chunk, so rewriting one chunk rebuilds only that one. Vertex colours replace the style's colour.
> - **Lidar sweeps** are helpers under `helpers` at their capture pose, so they stay put while the vehicle moves, and represent the lidar. They're lit points without shadows.
> - **The lidar colour mode and point size** are `presentation_state::lidar`, the scenario's `visualization.lidar`, changed by the `set_lidar_view` presentation command (§4.1) in any clock state.
>
> **As implemented** (task 12.10, `fonts/font_atlas.h`, `label_representation.h`):
> - **The font is Noto Sans** (OFL), baked by `dt font-atlas` into `data/assets/fonts/labels*` at 14 px, the default `pixel_height`. The controller loads the atlas at startup, 2× above a device pixel ratio of 1.25, and hands it to the representation, which makes its texture and one material for every label (unlit, blended, the atlas times vertex colours). Without the atlas, labels aren't drawn.
> - **The representation owns Driver entities' `label` components**, adding and removing them by category from the templates and the *View* toggles.
> - **A label sits above its anchor**, centred, with the background from the descender to the cap height. Text and background colours are vertex colours.
> - **Throttled text** waits at most 250 ms; `scene_representation::next_due()` makes the simulation loop republish when it's due, so a paused scene shows the last value.
> - **Labels beyond `maximum_count`** lose `instance_flags::visible` on their helpers; the nearest to the primary vehicle stay.
>
> **As implemented** (task 12.11, `representation/trail_representation.h`, `stale_representation.h`):
> - **A trail's helper holds no mesh:** each block of 128 samples is a child helper with its own mesh, aligned to the trail's sample sequence, so only the blocks whose samples changed (the newest and the oldest) are rebuilt. The representation owns Driver entities' `trail` components, as it does their labels. Blocks count against the budget as `budget_kind::trail`.
> - **Staleness is measured against the snapshot's simulation time**, which `scene_representation::update` now takes, and runs after every other part, swapping materials for cached variants (labels excluded). The stale entities reach the GUI through `gui_sink::stale_changed`, which `simulation_bridge` keeps as a set for the tree's marker and the inspector.
- All visual choices that the World and the hosts don't specify (edge widths, lidar colouring, which helpers are visible from the *View* menu) live here, so changing how something looks never touches the renderer.
- Configuration (`workbench.yaml` → `representation`):
  ```yaml
  representation:
    boxes: { edge_width: 2.0 }
    lidar: { maximum_points_per_sweep: 200000 }
    geometry: { budget_mib: 512 }       # CPU-side budget for dynamic meshes (belief geometry, lidar sweeps, trails), §9.1
    labels:
      enabled: true
      maximum_count: 200                # nearest to the primary vehicle first
      font: data/assets/fonts/labels    # atlas and metrics, 1x and 2x (08 §8.6)
      style: { pixel_height: 14.0, maximum_view_distance: 80.0 }
      templates:                        # per entity category; "" = no label
        vehicle: "{name}"
        object: "{name} · {property:perception.speed:.1f}"
        sensor: ""
    trails:                             # per entity category; 0 = off
      vehicle: { duration_seconds: 30.0, minimum_spacing: 0.25 }
      object: { duration_seconds: 0.0 }
    stale: { enabled: false, after_seconds: 2.0, categories: [object] }
  ```

### 9.1 Geometry budget and eviction
The representation creates all dynamic geometry, so it is the place that knows what matters and enforces the budget. The renderer stays agnostic ([11 §3.6](11-renderer.md#36-gpu-residency)): it only uploads what it receives, and sizes its GPU arena at about 1.5 × this budget, so superseded versions fit while they retire.

- The budget counts the vertex and index bytes of the **current** version of every dynamic mesh the representation owns, trails included; trails are thinned with belief geometry, in step 3. Label meshes are small and capped by `labels.maximum_count` instead. The shared static meshes (unit cube, edges, axes, vehicle proxy) are excluded.
- Before a `create_mesh` / `update_mesh` that would exceed `representation.geometry.budget_mib`, the representation frees space in this order:
  1. **Drop the oldest lidar sweeps first.** Each lidar sensor's kept sweeps are lowered below their `retention` count, oldest first, down to a minimum of the newest sweep per sensor. The `lidar_points` component keeps its configured retention, and the reduction is undone as soon as there's room again.
  2. **Shrink progressive point meshes.** Progressive meshes (lidar sweeps, belief point chunks) are stored in random order, so their vertex lists are truncated to a prefix, largest mesh first, down to 25% of their points. That's still a uniform subsample, so the picture thins out evenly instead of losing regions.
  3. **Skip new geometry.** If that's still not enough, the new mesh or chunk isn't created (an update keeps the previous version), and a rate-limited warning goes to the log and the statistics overlay.
- The current reduction level (sweeps dropped, prefix fraction, chunks skipped) is shown in the statistics overlay, so a thinned-out picture is never mistaken for missing streamed data.
- These choices are presentation only: they never change what the World or the hosts send, so determinism is unaffected.

> **As implemented** (task 12.9, `representation/geometry_budget.h`):
> - **One plan for every dynamic mesh**, whenever one changes: a pure function that takes each mesh's full size and current version and returns what to build, keep or release. Each plan starts from the full sizes, so the reduction is always the smallest that fits, and it's undone in reverse order as room returns.
> - **Step 2 is one vertex cap** for every progressive mesh (largest first), moving in steps of 1024 vertices so steady pressure doesn't re-version every mesh each tick.
> - **Step 3 is decided first:** a new version is skipped only when steps 1 and 2 taken all the way still don't fit, and steps 1 and 2 then go only as far as the rest needs. Chunks and trails are skipped before sweeps.
> - **Execution order** is releases, then shrinking builds, then growing builds, so the budget holds at every step. A budget lowered under what's there releases previous versions too.
> - The reduction level goes to the GUI with the scene statistics (`gui_sink::statistics_changed`).

## 10. Shader loading

The Workbench owns where its shaders come from. The graphics layer loads a `graphics::shader_library` from a `graphics::shader_manifest` and creates pipelines from it through its pipeline cache [18](18-graphics-shaders-and-pipelines.md); the RHI only sees bytecode. Neither knows the build's `manifest.yaml` (D-73). The applications read and parse that file themselves, with one parser shared by the Workbench and the World in a small application library, `AVIS_SHADER_LOADING`. This section was designed as 12a and folded in here once task 11 had built it.

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| Manifest parser | `avis::shader_loading` | `AVIS_SHADER_LOADING` (static library for applications; linked by `AVIS_TESTS` too) | `apps/shared/shader_loading/shader_manifest_parser.{h,cpp}` |
| Loading a shader directory (read the manifest, verify the blobs, load a `graphics::shader_library`) | `avis::shader_loading` | `AVIS_SHADER_LOADING` | `apps/shared/shader_loading/shader_directory_loading.{h,cpp}` |
| Startup load | `avis::workbench::shaders` | `AVIS_WORKBENCH` | `apps/workbench/shaders/renderer_shader_loading.{h,cpp}` |
| Shader ids and directory | `avis::workbench::rendering` | `AVIS_WORKBENCH_RENDERING` | `apps/workbench/rendering/renderer_shaders.{h,cpp}` |

The parser depends only on `AVIS_LIB` (`avis::error`, `graphics::shader_manifest`, [18](18-graphics-shaders-and-pipelines.md)) and yaml-cpp. The renderer doesn't read YAML: `render_system::create` takes the loaded `graphics::shader_library`. The Workbench isn't the only application with shaders: the World loads its lidar shaders ([19 §4](19-rhi-ray-tracing.md#4-use-in-shaders)) and, for camera sensors, its copy of the renderer's ([11 §16](11-renderer.md#16-sensor-views)). So the parser lives in `AVIS_SHADER_LOADING`, a small application library that links yaml-cpp, and the Workbench's `renderer_shader_loading` uses it for the renderer's directory. `AVIS_LIB` and `AVIS_WORKBENCH_RENDERING` stay free of the format.

### 10.1 The manifest format
`avis_add_shaders` writes `manifest.yaml` next to the blobs, through `dt shader-manifest` from `tools/data-trace` ([13 §3](13-build-and-quality.md#3-shader-build-pipeline)). The build writes **format 2**, which adds `bindings` per entry ([18 §6](18-graphics-shaders-and-pipelines.md#6-reflection-data-sources)). The parser also reads format 1.

```yaml
avis_shader_manifest: 2
shaders:
  - id: lighting.main.cs
    file: lighting.main.cs.cso
    stage: cs
    entry: main
    defines: []
    xxh3: 8e4016d2ad80d9e1
    bindings:
      constant_buffers:
      - {register: 0, space: 0, size: 64}
      buffers: []
      samplers:
      - {register: 1, space: 0}
```

| Key | Required | Type and rule | Maps to `graphics::shader_manifest_entry` |
|---|---|---|---|
| `avis_shader_manifest` (top level) | yes | integer, `1` or `2` | — (checked) |
| `shaders` (top level) | yes | sequence, may be empty | `shader_manifest::entries`, in file order |
| `id` | yes | non-empty string, unique in the file | `id` |
| `file` | yes | relative path: no root, no drive, no `..` component | `blob` |
| `stage` | yes | `vs`, `ps` or `cs` (the DXC target prefixes of 13 §3) | `stage`: `vertex`, `pixel`, `compute` |
| `entry` | no | string | `entry` (informational) |
| `defines` | no | sequence of strings | `defines` (informational) |
| `xxh3` | yes | string of exactly 16 hexadecimal digits, case-insensitive, no `0x` | `content_hash` |
| `bindings` | format 2: yes; format 1: an error | `constant_buffers` (`register`, `space`, `size`), `buffers` (`kind`, `register`, `space`), `samplers` (`register`, `space`) | `bindings` |

- **The parser is strict**, because the manifest is generated. An unknown key is an error at the top level, in an entry and in `bindings`, and so is a version other than 1 or 2. An unknown key means the writer and the parser drifted apart, so an additive change bumps the format.
- **`xxh3` is required.** The loader's integrity check is the only protection against a stale or half-copied deployment. Tests that want no hashes build a `graphics::shader_manifest` directly instead of writing YAML.
- **`file` is checked for path traversal**, because the loader joins it to the shader directory.
- **Duplicate ids** are reported with both line numbers. `shader_library::create` would reject them too, but without positions.
- The parser doesn't check that ids follow `<name>.<entry>[.<permutation>].<stage>`, or that the file name matches the id. The build guarantees both, and nothing at run time depends on them.

### 10.2 The parser
```cpp
namespace avis::workbench::rendering
{
    // Errors are error_domain::parse: "<source_name>:<line>:<column>: <key path>: <message>", for example
    // "manifest.yaml:14:12: shaders[1].stage: expected vs, ps or cs, got 'gs'". Pure: no file access, no logging,
    // no global state; safe on any thread.
    result<graphics::shader_manifest> parse_shader_manifest(std::string_view yaml_text,
                                                            std::string_view source_name = {});
}
```

- **One function, no class**, and **the first error wins**. A malformed manifest means a broken build, and one precise message helps more than a list.
- **Positions** follow `runtime_configuration::parse` ([14 §3](14-library-runtime.md#3-configuration)): yaml-cpp's 0-based marks become 1-based `line:column`, and `0:0` without a mark. Key paths are `shaders[<index>].<key>`.
- yaml-cpp's exceptions become the error with their mark. Every value is read by small typed readers that return `result` and carry the key path. The hash is parsed with `std::from_chars` after a length check. Paths are UTF-8 (`std::filesystem::path(std::u8string_view)`), so non-ASCII file names survive on Windows.

### 10.3 Startup
The renderer starts after the RHI exists (§3.2 step 3) and before the first frame. The controller loads the shaders with the sender `shaders::load_renderer_shaders(directory)` (`shaders/renderer_shader_loading.h`), waited for on the GUI thread by `load_renderer_shaders_now`, which puts `shaders::shader_loading_step` in front of a failure. It passes the library to `render_system::create`, which ends with `scene_renderer::create` ([11 §2.4](11-renderer.md#24-renderer-interface)):

1. **Resolve the directory** with `resolve_shader_directory(settings, executable_directory)`: `render.shader_directory` when set (relative to the executable's directory), otherwise `<executable directory>/data/shaders/workbench` ([11 §13](11-renderer.md#13-shaders-location-and-build)).
2. **Read** `manifest.yaml` with `io::read_file`.
3. **Parse** on a parallel worker with `parse_shader_manifest`, with the path as `source_name`.
4. **Load** with `graphics::load_shader_library(manifest, directory)` ([18 §4](18-graphics-shaders-and-pipelines.md#4-graphicsshader_loadingh)): it reads every blob, checks each `xxh3` and creates the library.
5. **Create the pipelines.** `scene_renderer::create` creates the base pipeline sets in a `bulk` through `graphics::pipeline_cache` ([18 §11](18-graphics-shaders-and-pipelines.md#11-graphicspipeline_cacheh)).

`renderer_shaders.h` also holds the `constexpr` ids of the renderer's compute and fullscreen shaders (`shader_ids`). The pipeline variant registry builds the ids of the scene passes' vertex and pixel shaders from a pipeline set's key.

**Errors.** Any failure is a startup error (§7): a modal dialog with the message and the log path, then exit.

| Failure | Message shape |
|---|---|
| Manifest missing or unreadable | IO error with the directory: *"manifest.yaml not found in <directory>; was the Workbench built and deployed with its shaders?"* |
| Malformed manifest | Parse error: *"<path>:14:12: shaders[1].stage: expected vs, ps or cs, got 'gs'"* |
| Blob missing or hash mismatch | From `load_shader_library`, naming the entry's id and file |
| Duplicate id or hash collision | From the parser (with lines) or `shader_library::create` (`duplicate_shader_id`) |
| Missing shader for a pipeline | `shader_not_found` from `graphics::pipeline_cache`, naming the pipeline's debug name |

*As implemented* (tasks 11.22 and 12.3), until `frame_loop` exists:
- `rendering::render_system::create` runs these steps once Qt's adapter is known (task 12.3, §3.2), waiting for the load on the GUI thread. The failures of the RHI and of every graphics object are startup errors too.
- The message is prefixed with the step that failed, for example *"the renderer's shaders could not be loaded: manifest.yaml not found in …"*, and logged in full.
- `main.qml` shows it in a `QtQuick.Dialogs` `MessageDialog`, then exits with code 1. Since 12.16, the native fatal-error dialog of §7 shows it instead.
- The log is `workbench.log` next to the executable until `workbench.yaml`'s `logging` section is read.

### 10.4 Testing
`tests/shader_loading/test_shader_manifest_parser.cpp` (`[renderer][unit]`):
- hand-written cases in formats 1 and 2 parse into the expected entries (stages, hashes, defines, bindings, order), and an empty `shaders` sequence gives an empty manifest;
- each rule of §10.1 fails with the expected key path and position, unknown keys included, and a duplicate id names both lines;
- malformed YAML reports yaml-cpp's position;
- **build round trip:** the manifest the build wrote for the renderer's shaders parses, so the build's writer and this parser can't drift apart.

`[renderer]` tests also load every id of `renderer_shaders.h` with `load_renderer_shaders` from the built directory, and check that a missing manifest is an IO error naming the directory ([tasks/11](../tasks/11-renderer.md) 11.1).

## 11. Inspection

This is what the Workbench adds for a developer judging a model by watching it. Nothing here is a score: everything is put in front of a human (D-201).

| Question | What shows it | Source |
|---|---|---|
| Where did the vehicle go, and how? | Vehicle, trail ([08 §8.2](08-scene-management.md#82-trails)), speed and steering plots | World (`vehicle_state`), host (`control.*`) |
| What did the model get as input? | Lidar points in 3D, camera panels, the objects it got from `ideal_objects`, sensor frustums | Observed sensor keys and `objects/{host_id}` ([02a §2](02a-world-host-protocol.md#2-key-expressions)) |
| What did it believe? | Perceived objects and belief geometry next to the world's actors and mesh | Host stream, World stream |
| What did it intend, and why? | Planned trajectories, candidates, debug layers, labels, signals, log lines at that step | Host stream, logs |
| When did something notable happen? | Timeline markers | World, hosts, Workbench |

Showing belief and world together is the most useful single view: a missed pedestrian or a phantom car is obvious at a glance. There's no matching and no error metric.

### 11.1 Sensor views
- **Lidar**: the `sensor_observer` listens on each subscribed lidar key the World reported in the host's `load` reply ([02 §5.8](02-communication.md#58-load--unload-host)) and fills the sensor entity's `lidar_points` ([08 §3.1](08-scene-management.md#31-streamed-entities)), coloured by intensity, height, ring or label (`visualization.lidar`). Lidar samples **hold the commit**: step `k` is committed only when the lidar ranges of `step_result.sensor_ranges` are in, so the 3D view always shows exactly step `k` ([02 §7.3](02-communication.md#73-stream-sequencing-and-commit-per-source)). Showing a lidar is opt-in per sensor; one not shown doesn't hold the commit. The choice is kept by host and sensor name across loads. A lidar shown during a run holds from the next step sent, since the sample of a step already sent may have gone before its subscriber; hidden, its sweeps leave the view at once. The `label` mode colours by the class table's group, one hue per group.
- **Cameras** (milestone 2): a panel per camera sensor, showing the frames of its key as they arrive (decoding raw, QOI, PNG or JPEG on a parallel worker); camera frames **don't hold the commit**, so while playing a panel may be a frame behind the 3D view and catches up when paused (D-238). The panel shows the frame's step, and dims while it lags. The frustum is drawn in 3D.
- **Objects**: the `ideal_objects` answers on `objects/{host_id}` are drawn as boxes around the vehicle, part of the World's commit range. Showing them is a Workbench-side toggle per host (host panel, *View → Debug layers*), not a host layer: the World publishes them, so the toggle sends nothing. The boxes are the last committed step's, on a helper that represents the host's vehicle (under it for answers in the vehicle frame), coloured by origin: recorded actor, stationary actor, hosted vehicle.
- **What would it see from here**: *Capture* in the viewport's context menu sends a one-shot `capture` ([02a §9](02a-world-host-protocol.md#9-capture)) of a chosen sensor model from the current camera pose; the result opens in the Cameras tab, or as points in 3D. It never changes the run.
- **Sensor checks**: *Check sensors at recorded frame* steps along the recorded drive and sends `capture` with `recorded_frame`; the synthetic and recorded lidar points are drawn together in two colours, camera images side by side or as a blend ([05 §8.5](05-world.md#85-sensor-checks)).

> **As implemented** (task 12.28, `simulation/sensor_capture.h`, `ui/process_panels.h`):
> - **The menu.** A right click that doesn't drag opens the viewport's context menu. It has *Capture ▸* with the bound World's lidar models, and *Check Sensors at Recorded Frame ▸* with the lidars the hosts loaded, plus *Off*. Cameras come with task 22.
> - **Capture.** It's taken from the camera's position, level, facing the camera's heading. The World's reply gives the payload keys, and the Workbench fetches them. The points go on a *capture* helper at the root, which the next capture replaces and the next run removes. A capture needs a run that has committed a step.
> - **The check.** It follows the run rather than stepping on its own: after each committed step, the host's lidar is captured from its committed world pose, with its model and the `parameters` block of its effective parameters, and with `recorded_frame`. One capture is in flight at a time. The synthetic points are cyan and the recorded ones orange, on a *sensor check* helper. When the World has no recorded frame, only the synthetic points show. The check stays on across runs until it's turned off.

### 11.2 Debug layers
Every entity a host creates may name a layer ([02 §6.2](02-communication.md#62-entity_update)). The host panel and *View → Debug layers* list each host's known layers (from `layers` replies and the stream) as toggles, grouped by their `/`-separated prefix. Turning a layer on or off is a presentation command (§4.1) and sends `layers` to the host, which starts or stops publishing it from the next step; a layer off costs nothing on the wire. The scenario's `visualization.layers` sets the start state.

> **As implemented** (task 12.23):
> - **The list.** *View → Debug Layers* has a row per host, its *ideal objects* (§11.1), then its layers in name order, with a row for each `/` prefix above the layers under it (`planner` above `planner/candidates`). A name can be both a layer and a prefix. A host or group row turns every layer under it on or off, and reads *(some)* when only part of them are on. The host panel (12.26) uses the same model, filtered to its host.
> - **Where layers come from.** A run starts with the scenario's layers on and known. The scene applier reports the layer of each entity it creates, and the simulation thread passes on the ones the GUI hasn't seen. Since a layer a model has only asked about never shows in the stream, each host is also sent `layers`, with the layers it already has on, after step 0 and at each pause, and the reply's `known_layers` are added. Layers become known turned off.
> - **A toggle.** `set_debug_layers` carries the host's layers on and its known layers off. The simulation thread hides the entities of the layers that are off at the next republish (they stay in the scene) and sends the layers that are on. The run keeps them, so a reload loads them. A load that is under way sends them in the host's load. A reply that fails is logged as a warning.
> - **Ideal objects** are a row of their own that sends `set_objects_shown`. The boxes come from the World, so nothing goes to the host. A run starts with them off.
> - Hiding goes by the entity's own layer; a helper follows the entity it represents. A new run starts with nothing hidden. *Reset* keeps the toggles.

### 11.3 Signal plots
Every numeric property is a signal ([02 §6.5](02-communication.md#65-entity_properties)). The `run_history` keeps each signal's `(step, value)` pairs for the run so far, up to `inspection.signal_history_limit` values per signal (default 1 M, then the oldest half is decimated by 2). The Plots tab shows plots of chosen signals over simulation time, several per plot with their units, with the current step as a cursor; clicking a plot moves nothing (no rewinding) but shows the value at that step and its marker context. The World's and hosts' per-step timings are signals too (`timing.*`). The scenario's `visualization.plots` opens plots at start.

> **As implemented** (task 12.22):
> - **Where the history lives.** The simulation thread doesn't keep it. For each committed step it posts a `history_step` (the step's numeric properties and timings as samples, and its markers) to the GUI, which keeps the `run_history` that the timeline and the plots read. A start posts `history_start` (the timestep, the scenario's plots), and the history starts over.
> - **Signal names.** A property of a host's own vehicle is `<host>/<key>` (`host-a/control.steering`, as `visualization.plots` writes it). Any other entity's is `<source>/<entity name>/<key>`, with the id when it has no name. A timing is `timing.<process>.<phase>` (`timing.world.advance_wait`), in milliseconds. The history also maps an entity's property to its signal, for the inspector's *Plot* button, which numeric property rows show.
> - **Decimation.** When a signal reaches the limit, every other value of its oldest half is dropped, so it holds ¾ of the limit again. A plot draws at most two points per pixel (the minimum and maximum under it), so spikes stay visible. A click rounds to the nearest step and shows each signal's last value at or before it, with that step's markers.
> - **Plots.** A scenario with `visualization.plots` replaces the open plots when its run starts. A scenario without them keeps the plots that are open, including names the new run hasn't sent yet.

### 11.4 Timeline
- A strip under the viewport with the markers of the run so far, by kind (contacts, leaving and entering the drivable area, `no_ground`, host faults and warnings, long steps, sensor `degraded`/`no_data`, `privileged_use`, model events), coloured per kind and source.
- Clicking a marker shows what happened, when and in which host, selects the entity it concerns and filters the log to that step.
- **Pause on marker**: *Simulation → Pause On* chooses the marker kinds (and model-event names) that pause the run as soon as they're committed ([03 §5.3](03-simulation-core.md#53-pause-on-marker)); defaults from `workbench.yaml`, overridden by the scenario's `visualization.pause_on`.
- The Workbench adds its own markers: `host_fault` from `step_result`, and long steps (a step over `long_step_notice`).

> **As implemented** (task 12.22):
> - **The strip.** It sits between the viewport and the simulation bar (*View → Panels → Timeline*). Each source gets a lane: the World first, then the hosts in the order their first marker came, and the Workbench's own markers last. The colour is the marker's kind. Kinds in *Pause On* are drawn taller. The current step is a line across the strip.
> - **Clicking a marker.** The text under the strip shows what happened, the marker's entity (if any) is selected, and the Log tab comes forward, filtered to that step for every source. A *step N ✕* button clears the filter.
> - **Long steps.** A step counts as long when the time from sending it to its commit is over the run's `long_step_notice`. Its `long_step` marker (source `workbench`) goes to the controller with the step's other markers, so *Pause On* can pause on it.
> - **Logs.** The World's and hosts' `log_record`s come from a best-effort subscriber per process (`remote_logs`, part of the run). Each record shows in the Log panel tagged `<source @step>`.

### 11.5 Iterating on a model
The loop the Workbench makes short: watch → the run pauses on a marker, or the developer pauses → inspect → change a parameter, or rebuild the Driver Host → *Start* again from step 0 → the same marker pauses at the same step, because the run is deterministic ([03 §6](03-simulation-core.md#6-determinism-rules)).

## 12. World mesh and tile cache

The world mesh is large, static and shared by every run in an area, so it never travels in the scene stream (D-270). The World publishes the world's tile list once, at step 0 (`world_tiles`, [02 §6.7](02-communication.md#67-world_tiles)); the Workbench loads tiles **by hash** from a local cache and fetches missing ones from the World (`asset`, [02 §5.10](02-communication.md#510-asset)). It never opens pack files and needs no asset root: it reads no recordings, and world assets only through the World.

- **Cache**: `tile_cache` under the data folder (`workbench.yaml → tile_cache: { path, size_limit }`, default 8 GiB), one file per glTF and texture, keyed by hash, least-recently-used eviction. A hash identifies content, so a cached tile is valid for every world and run that uses it.
- **Loading**: the `world_tile_representation` chooses a LOD per tile by its screen-space size (level 20 near, down to 17 far, with a configurable bias) and loads it through the asset cache ([08 §5](08-scene-management.md#5-assets-gltf)) on parallel workers; missing tiles, and then the textures they name that the cache lacks, are fetched in priority order (visible and near first), at most 4 fetches in flight. Until a tile is loaded, its bounds are drawn as a faint box.
- **Frames**: each tile is placed with its anchor's `anchor_to_run` transform from `world_tiles`, so tiles stay in their anchor frame in the cache and land in the run frame on screen.
- **While stopped** the tiles of the last run stay visible, so a spawn can be picked on the mesh (§6.1).
- **Debug colouring** (*View → World tiles*): faces flagged `filled` or `changed`, tiles textured from another drive than the main drive, and the actors' height offsets ([04a §7](04a-mesh-world.md#7-actors-routes-and-spawns)), so what was invented or differs is always visible.
- **Sun**: the run's sun from `world_tiles`, unless `visualization.environment.sun` overrides it.

> **As implemented** (task 12.24):
> - **Cache.** `world_tiles/tile_cache` keeps `<hash>.glb` files in one folder: `tile_cache: { path, size_limit_gib }`, the path relative to the executable's directory (`tile_cache` next to it by default), 8 GiB by default. A stored file's XXH3-64 must be its hash, and it's written atomically through the IO layer. The least recently used order is the files' last-write times, so it survives a restart. Textures join with milestone 2.
> - **Fetching.** `world_tiles/tile_fetcher` asks the World with `asset` for the tiles the representation wants, most wanted first, at most 4 in flight. A tile whose fetch failed isn't asked for again until the next run. The fetches go to the run's World, also while stopped; before the first run only cached tiles load.
> - **LOD.** Each `world_tiles` entry is one cell's mesh (02 §6.7), so a coarse LOD is a cell in its own right, with the finer cells under it. From the coarsest cells down, a cell is drawn as its children while its bounding sphere is over 512 px on screen: about 200 m for level 20 and 1 km for 17 with a 60° view, 1080 px high. *View → World Tiles → LOD* moves the threshold a level at a time, −3 to +3, starting from `representation.world_tiles.lod_bias`. The frame loop reports the main view's camera through `rendering::view_feedback`, and the simulation thread checks it at 10 Hz. It republishes only when the chosen cells change.
> - **Swapping LODs.** A drawn cell stays while a chosen cell above or below it is still loading, and the loaded cells it covers wait. So two levels never overlap. A chosen cell with nothing in its place shows its bounds as a faint box.
> - **Drawing.** The mesh comes from `world_asset::detail::take_tile_mesh`, the World's own loader. Each face gets three vertices of its own, coloured by class (the lidar label colours, by class group), lit, with the file's normals. The parts are children of the tile entity, so the anchor's transform places them.
> - **Debug colouring.** *View → World Tiles → Debug Colouring* draws `filled` faces magenta and `changed` faces orange, filled first. Every actor whose `actor.height_offset` is over 10 cm gets a magenta line from its box's bottom to the ground. Tiles textured from another drive come with the textures, in milestone 2.
> - **Budget.** `representation.world_tiles.budget_mib` (1 GiB) is apart from the dynamic geometry's. Over it, every tile goes a level coarser, at most three, until the next world. Meshes no tile draws are released at once. The renderer's geometry arena isn't sized for the tiles yet.
> - **Sun.** The sun from `world_tiles` becomes the environment's sun direction. When the scenario overrides it, the override's azimuth and elevation are used instead, the way the World computes them, and its illuminance too. A scenario's `visualization` sent later keeps the run's sun.
> - **While stopped.** Neither a stop nor *Reset* removes the tiles; the next run's `world_tiles` replaces them.

## 13. Local processes

For the single-machine case the Workbench starts a local World and Driver Host itself (D-241), so the rebuild loop of §11.5 needs no terminal:

```yaml
# workbench.yaml
local_processes:
  enabled: true                                   # start them at startup and with Simulation → Start Local Processes
  world:       { executable: ../world/avis_world.exe,             configuration: ../world/world.yaml }
  driver_host: { executable: ../driver_host/avis_driver_host.exe, configuration: ../driver_host/driver_host.yaml }
```

- `local_processes` spawns each with `--world-id` / `--host-id` set to `local-world` and the scenario's first host id, waits for its liveliness token and binds it like a scouted one (§6.2).
- Their stdout and stderr are collected into the log panel, tagged by source; the World's and host's own `log` keys carry the structured records.
- **Restart after a rebuild**: before every *Start*, the Workbench compares the Driver Host executable's last-write time and size with those of the running process; if they changed, it stops the process (after `unload`), starts the new one and rebinds it. The World is restarted only when its own binary changed.
- They're stopped with the session (on exit, after `disconnect`); a local process that dies is reported like any lost peer, and *Start* restarts it.
- Remote Worlds and hosts are still found by scouting. There's no launcher script and no combined World-and-host build.

> **As implemented** (task 12.27, `simulation/local_processes.h`, `connection_thread::bind_local`):
> - **Configuration.** `executable` and `configuration` are relative to the Workbench's directory; the defaults are `avis_world.exe` and `avis_driver_host.exe` next to it, with no `--configuration`. An empty `executable` isn't started.
> - **When they start.** At startup when `enabled`, and from *Simulation → Start Local Processes*; either way local processes are then in use, and every *Start* checks them first. The Driver Host starts once a scenario is open (its id is the scenario's first host's), and restarts when a scenario with another first host is opened.
> - **Restart.** Before *Start*, a process that isn't running, whose executable's last-write time or size changed, or (the Driver Host) whose host id changed is started again, and *Start* waits until it's rebound. There's no `unload` first: *Start* only happens while stopped, when nothing is loaded. The World and the Driver Host are checked alike, so a World rebuild restarts the World only.
> - **Binding.** The connection thread searches until both liveliness tokens are found (at most 15 s), then binds them as the Connect dialog would; one bound under the same id but another Zenoh id (the process before a restart) is unbound first.
> - **Output and exit.** Each line of stdout and stderr goes to the Log panel tagged with the source (`world` or the host id), stderr as warnings. A process that exits on its own is logged as an error. The processes run in a job object that kills them with the Workbench; at exit they're killed after the connection thread's disconnect, since a GUI process can't send them a console Ctrl event.
