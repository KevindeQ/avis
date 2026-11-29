# Task 22 — Milestone 2: cameras

| | |
|---|---|
| Milestone | **2** (cameras): stage **R4** of [04b §12](../design/04b-world-conversion.md#12-stages-of-work). Covers textured mesh tiles, the rasterised camera sensor model with the deterministic render profile, camera samples for models, and camera panels and checks in the Workbench. Needs KITTI-360's `data_2d_raw`. |
| Design | Textures and small holes: [04b §8.1](../design/04b-world-conversion.md#81-textures), [§6.3](../design/04b-world-conversion.md#63-what-solid-means-per-use).<br>Textures by hash, appearance, holes and the sun: [04a §6.2, §8](../design/04a-mesh-world.md#8-appearance).<br>`AVIS_texture_ktx2`, the KTX2 reader and the texture resolver: [08 §5, §5.3](../design/08-scene-management.md#53-texture-formats).<br>BC uploads and sensor views: [11 §3.6, §16](../design/11-renderer.md#16-sensor-views).<br>Far ring, `rasterized_camera`, recorded frames and sensor checks: [05 §5.2, §8.3–§8.5](../design/05-world.md#83-rasterized_camera-milestone-2).<br>Camera payloads, kind-level parameters and encodings: [02a §4.1, §4.2, §5.4, §9](../design/02a-world-host-protocol.md#54-image-encoding).<br>Sample decoding in the host: [05a §5.1, §10.1](../design/05a-driver-host.md#101-threads).<br>Camera panels and textured tiles: [12 §11.1, §12](../design/12-workbench.md#111-sensor-views).<br>Image checks and determinism: [13 §6](../design/13-build-and-quality.md#6-testing-strategy), [03 §6](../design/03-simulation-core.md#6-determinism-rules).<br>Decisions D-234, D-238, D-243, D-246, D-257, D-261, D-269, D-271, D-272, D-304, D-305 ([99](../design/99-decisions-and-open-questions.md)). |
| Namespace | `avis::scene` (KTX2, texture resolver), `avis::workbench::rendering` (sensor views), `avis::network` (image codecs), `avis::world::sensors`, `avis::driver_host`, `avis::workbench`; Python `data_trace`, `avis_world` |
| Targets | No new targets. `AVIS_WORLD_COMPONENTS` links `AVIS_WORKBENCH_RENDERING`, and the World deploys `<bin>/world/data/shaders/workbench/`. |
| New sources | **Scene:** `include/avis/scene/assets/texture_resolver.h`; `lib/avis/scene/assets/ktx2_reader.*`, `avis_extensions.*`.<br>**Network:** `include/avis/network/image_codecs.h`, `lib/avis/network/image_codecs.cpp` (WIC PNG and JPEG next to QOI).<br>**Renderer** (`apps/workbench/rendering/`): `sensor_view.*`, `sensor_projection.*`, `passes/camera_warp_pass.*`, `passes/sensor_output_pass.*`; `data/shaders/workbench/scene/camera_warp.cs.hlsl`, `sensor_output.cs.hlsl`.<br>**World** (`apps/world/`): `sensors/camera_scene.*`, `sensors/camera_renderer.*`, `sensors/rasterized_camera.*`, `sensors/image_encoding.*`, `pack_texture_resolver.*`.<br>**Driver Host:** the camera view in `model/sensor_sample_view.h`.<br>**Workbench:** `world_tiles/texture_fetcher.*`, `world_tiles/cache_texture_resolver.*`, `ui/sensor_view_model.*`, `ui/camera_image_provider.*`, `qml/CameraPanel.qml`, `qml/CamerasTab.qml`, `qml/SensorCheckView.qml`. |
| New files (Python) | **`tools/data-trace/`:** camera streams in `adapters/kitti360/` (`cameras.py`), image blobs in `formats/format_pack.py`, `types/camera_index`.<br>**`tools/world-builder/`:** `src/avis_world/stages/texturing.py`, `stages/small_holes.py`, `textures/` (`ktx2_writer.py`, `bc7.py`, `mips.py`), `privacy.py` (the switch only). |
| Data | Textured `tests/data/worlds/synthetic/`; camera images in `tests/data/dataset/` (a few small PNGs); KTX2 fixtures in `tests/data/scene/ktx2/`; the textured first KITTI-360 world under the user's world root (not checked in, D-09). |
| Tests | **C++:** `tests/scene/test_scene_ktx2.cpp`, `test_scene_texture_resolver.cpp`; `tests/network/test_network_image_codecs.cpp`; `tests/renderer/test_renderer_bc_upload.cpp`, `test_sensor_view.cpp` (`[gpu]`); `tests/world/test_far_ring.cpp`, `test_rasterized_camera.cpp` (`[gpu]`), `test_image_encoding.cpp`; `tests/driver_host/test_camera_samples.cpp`; `tests/workbench/test_texture_fetcher.cpp`, `test_sensor_view_model.cpp`.<br>**Python:** pytest in both packages.<br>**CTest:** `system_determinism_synthetic` extended. |
| Prerequisites | Milestone 1 done ([tasks 13–21](README.md#milestones)), in particular [task 21.7](21-stepper-and-milestone-1.md)'s review. Specifically: the extension hook (16.4); tiles, the pack reader and the sequence-pack readers (16.5–16.8); the pack writer and the synthetic world (18.7, 18.9); the sensor interface, conformance suite and sample publisher (19.11–19.13); `capture` and `asset` (19.14); the sample receiver (20.6); the tile cache (12.24); capture and the check view (12.28). |

Milestone 2 adds **cameras** end to end:
- The world builder textures the mesh from camera images: BC7 KTX2, one drive per tile, small holes filled.
- The scene library reads those textures by hash.
- The World renders camera samples headless with the Workbench's renderer in a deterministic profile.
- The Driver Host hands camera samples to models.
- The Workbench shows textured tiles and camera panels, and checks synthetic images against recorded ones.

The renderer is scene-agnostic (D-32). It draws the world mesh for a camera exactly as it does for the Workbench; the World feeds it a snapshot built from its own state.

**Not in this task.**
- The compute path and the `kitti360_raw` configuration (task 23).
- Fusion of several drives (task 25). That includes the debug colouring of tiles textured from another drive, which needs a second drive to show anything.
- Photoreal appearance layers (D-257); the index's appearance slot stays empty.
- Rolling shutter and motion blur. Cameras are rendered at `capture_time_ns` as a global shutter.
- Privacy blurring itself. Only its switch exists here, a no-op for KITTI-360; the blurring comes with own recordings.

```mermaid
flowchart LR
    s1[22.1 KTX2 reader] --> s2[22.2 AVIS_texture_ktx2,<br/>texture resolver]
    s2 --> s3[22.3 Renderer:<br/>BC uploads, tile materials]
    p1[22.4 data_trace:<br/>camera streams] --> p3[22.6 Texturing stage]
    p2[22.5 BC7 spike,<br/>KTX2 writer] --> p3
    p3 --> p4[22.7 Small holes,<br/>pack writer, first world]
    p2 --> p5[22.8 Synthetic world<br/>textures]
    s3 --> r1[22.9 Sensor views,<br/>deterministic profile]
    r1 --> r2[22.10 Camera models,<br/>outputs]
    w0[22.11 World: far ring] --> w1[22.12 World: camera scene,<br/>rasterized_camera]
    r2 --> w1
    p5 --> w1
    w1 --> w2[22.13 World: encodings,<br/>recorded images, capture]
    c1[22.14 Network:<br/>image codecs] --> w2
    c1 --> h1[22.15 Driver Host:<br/>camera samples]
    w2 --> h1
    s3 --> v1[22.16 Workbench:<br/>textured tiles]
    c1 --> v2[22.17 Workbench: camera panels,<br/>capture, check]
    w2 --> v2
    p4 --> e[22.18 Determinism, cost,<br/>milestone-2 run]
    h1 --> e
    v1 --> e
    v2 --> e
```

**Order.** Three strands can start at once:
- **C++ textures** (22.1–22.3). 22.1 also gives 22.5 a reader to check the written files against.
- **Python** (22.4–22.8). **The BC7 spike (22.5) goes first**: it decides the encoder, and both the synthetic world (22.8) and the first world (22.7) depend on it. 22.8 follows 22.5 straight away, before texturing is any good, because every C++ camera test runs on the synthetic world.
- **GPU camera** (22.9, 22.10). It starts on the untextured synthetic world, with class colours.

The World (22.11–22.13) joins the strands. The network codecs (22.14) are independent and small, and unblock the host and the Workbench. The KITTI-360 world (22.7) is needed only for the milestone run (22.18).

## Conventions for this task
- **Dependency direction.** The renderer stays free of Qt and of the ECS (11 § Code placement). The World includes `rendering/` headers but never `representation/` or `ui/`. `camera_scene` builds a `scene::snapshot` itself; it doesn't reuse the Workbench's representation.
- **Determinism.**
  - Texture bytes repeat for the same input, configuration and lock file, regardless of thread count (04b §10).
  - A camera sample repeats bit for bit on the same GPU and driver (03 §6, D-261).
  - Hashes are taken over decoded pixels, never over encoded bytes (02a §5.4).
- **One render profile for sensors.** Every sensor view and every camera test uses `render_settings::sensor_profile()` (22.9). Nothing in a sensor view reads a Workbench setting.
- **Image checks** by measured properties where possible, as in task 11: a known colour at a known pixel, a label at a known direction, a depth against a CPU ray. Reference images are used only for the determinism comparisons, which compare against the same build's own output.
- **Tags.**
  - `[scene][unit]` and `[network][unit]` for readers and codecs.
  - `[renderer][gpu]` for renderer tests on a hardware GPU (they also run on WARP where they don't depend on bit identity).
  - `[world][gpu]` for camera rendering in the World (skipped without DXR 1.1, D-303, since the World needs it anyway).
  - `[driver_host]` and `[workbench]` as in milestone 1.

## 22.1 KTX2 reader
08 §5.3, D-304.

- [ ] `lib/avis/scene/assets/ktx2_reader.*` (no dependency): `read_ktx2(bytes, description) → result<texture_data>`.
  - It reads the identifier, header and level index.
  - It reads only KTX2 without supercompression, in four formats: `VK_FORMAT_BC7_SRGB_BLOCK`, `BC7_UNORM_BLOCK`, `BC5_UNORM_BLOCK` and `BC4_UNORM_BLOCK`, mapped onto `scene::texture_format`.
  - It needs the full mip chain down to 1 × 1, with each level's byte length checked against its block count.
  - The result has `generate_mips = false` and the mips in level order, mip 0 first.
  - Anything else fails with `gltf_unsupported`, naming the cause: supercompression, a Basis Universal DFD, another format, a missing or truncated level, an array or cube texture, or a depth above 1.
- [ ] Non-multiple-of-four sizes are accepted. Block counts round up, as BC requires.

**Tests** (`test_scene_ktx2.cpp`, `[scene][unit]`, fixtures written by 22.5's writer and one by `toktx` for cross-checking):
- [ ] BC7 sRGB, BC7 linear, BC5 and BC4 files with full chains read with the expected sizes.
- [ ] A 100 × 60 texture has the right block counts per level.
- [ ] The following are refused: a Zstandard-supercompressed file, a Basis Universal file, an RGBA8 KTX2 file, a file missing its last level, and a file cut in the middle of level 0.

## 22.2 `AVIS_texture_ktx2` and the texture resolver
08 §5, D-305; task 16.4's extension hook.

- [ ] `include/avis/scene/assets/texture_resolver.h` defines the interface the importer resolves textures through:
  - `texture_resolver { virtual sender_of<std::vector<std::byte>> resolve(std::uint64_t hash) = 0; }`. The caller supplies it.
  - It fails with `texture_missing` when the hash isn't there.
  - The importer checks the xxh3 of the returned bytes against the hash (`hash_mismatch`).
- [ ] `lib/avis/scene/assets/avis_extensions.*` registers the `AVIS_texture_ktx2` handler on task 16.4's hook.
  - An `AVIS_texture_ktx2` object on a glTF texture names `{hash}` as 16 hex digits. The layout is fixed here and written into 04a §6.2's extension appendix.
  - The handler resolves the hash, reads the bytes with 22.1, and uses the result in place of the texture's `source`.
  - The extension is listed as used, never as required.
  - A file without a resolver loads, with the textures missing and one warning per file.
- [ ] DDS and Basis Universal images (`MSFT_texture_dds`, `KHR_texture_basisu`) are ignored with a warning, or fail with `gltf_unsupported` when they're required (08 §5.3).
- [ ] The asset cache keys a resolved texture by its hash. Two tiles or two LODs naming the same texture share one `texture_data`.

**Tests** (`test_scene_texture_resolver.cpp`, `[scene][unit]`):
- [ ] A tile glTF with two `AVIS_texture_ktx2` textures resolves both through a fake resolver.
- [ ] Two glTFs sharing a hash call the resolver once.
- [ ] A missing hash is `texture_missing`, and wrong bytes are `hash_mismatch`.
- [ ] A glTF that lists `AVIS_texture_ktx2` as required still loads, with a warning: the extension is never meant to be required.

## 22.3 Renderer: block-compressed uploads, tile materials
11 §3.6.

- [ ] `texture_residency` uploads a `texture_data` without `generate_mips` level by level. There is no downsample request, and each level's row pitch is computed in blocks.
  - `to_rhi_format` maps `bc7_srgb`, `bc7_unorm`, `bc5_unorm` and `bc4_unorm` (the RHI formats already exist).
  - A BC format the adapter lacks is a startup error, since D3D12 feature level 12 has all four.
- [ ] Optional **mip skipping** (`skip_levels`) uploads from level *n*. The Workbench's texture budget uses it (22.16); the World never does.
- [ ] Materials of world tiles:
  - Base colour comes from the tile's texture.
  - A face whose primitive has no texture coordinates uses its class colour.
  - Per-face class goes into a per-triangle buffer, indexed by `SV_PrimitiveID` plus the draw's first triangle. The G-buffer pass reads it for the label target (22.10) and the debug colouring. The vertex format doesn't change.

**Tests** (`test_renderer_bc_upload.cpp`, `[renderer][gpu]`):
- [ ] A BC7 texture with 10 levels, each a solid colour, samples the expected colour at each level within the BC7 error.
- [ ] `skip_levels = 2` gives a resident texture of a quarter size.
- [ ] A tile material resolves its texture index once the texture is resident.
- [ ] A primitive without UVs draws its class colour.

## 22.4 `data_trace`: camera streams
04 §4, 04b §2.2, §2.3; task 18.2–18.3.

- [ ] The `kitti360` adapter (`cameras.py`) packs `data_2d_raw`:
  - The perspective cameras `image_00` and `image_01`, rectified, with the rectified pinhole intrinsics.
  - The fisheyes `image_02` and `image_03` with MEI intrinsics from `image_02.yaml` and `image_03.yaml`.
  - Extrinsics chained from `calib_cam_to_pose.txt` into the vehicle frame, in Avis's axis convention (04a §2.2).
- [ ] Images are stored as **PNG blobs, unchanged** (`recorded_frames` forwards them as stored, 05 §8.4). Each camera has a `camera_index` stream (timestamp, frame number, blob offset and length), plus exposure and gain where the source has them (KITTI-360 has neither: empty columns).
- [ ] The rig (`rig.yaml`) gains the four cameras with model, intrinsics, resolution, extrinsics and time source.
- [ ] The C++ sequence-pack reader (task 16.8) gains `camera_frames(sensor_id)` (index and blob access) for `recorded_frames` (22.13).

**Tests:**
- [ ] On the tiny fixture: a packed image's bytes equal the source PNG.
- [ ] On a KITTI-360 window (skipped without the data): `image_00`'s extrinsic matches a hand-computed chain, and a projected lidar point of a known pole lands within 3 px of the pole in `image_00` (a rig check).
- [ ] A C++ test reads the fixture's camera index and blobs.

## 22.5 BC7 spike and the KTX2 writer
04b §8.1, §10, D-304.

- [ ] **Spike first.** Find a BC7 encoder callable from Python 3.14 on Windows that gives identical bytes for identical input with fixed settings. Candidates:
  - bc7enc_rdo through a small `pybind11` or `cffi` binding built in the package;
  - an existing wheel;
  - `compressonator`'s CLI as a subprocess.

  Measure the speed on a 2048 × 2048 texture. Record the choice and the settings in 04b §8.1.
- [ ] `textures/mips.py`: the mip chain, downsampled **before** encoding.
  - A box filter in linear light for sRGB colour (decode, average, re-encode), in `float64` with numpy.
  - The order is fixed, so bytes repeat.
- [ ] `textures/bc7.py`: the encoder binding with fixed settings. It runs one thread per texture and parallelises only across textures.
- [ ] `textures/ktx2_writer.py`: KTX2 with a BC7 sRGB DFD, no supercompression, the full chain, and no key-value data except `KTXwriter = avis_world <version>`, so bytes don't depend on the machine.
- [ ] The texture's hash is the xxh3 of the KTX2 bytes, and the file is `textures/<hash>.ktx2`.

**Tests:**
- [ ] A written file reads back through 22.1's C++ reader (a pytest that runs a small C++ check tool, or the C++ test reading the fixture this writes).
- [ ] Two encodings of the same image give identical bytes, with one worker and with eight.
- [ ] The decoded level 0 has a PSNR above a fixed threshold against the source.

## 22.6 Texturing stage
04b §8.1, 04a §8, D-269.

- [ ] `stages/texturing.py` runs after LODs (task 18.7), per tile, from **one drive** per tile. In milestone 2 that is the only drive, so the rule's interface is in place for task 25.
  - **View selection per face**: among the drive's camera frames, the one maximising a score of projected area, viewing angle and distance, with a visibility test against the tile's own mesh and its neighbours (no texturing through walls). Ties are broken by frame number.
  - **Seam levelling**: a global colour adjustment per patch, mvs-texturing's approach.
  - **Exposure compensation** between frames, from overlapping patches.
  - Only the perspective cameras are used for texturing; the fisheyes' wide angles blur.
- [ ] Atlas packing per tile, with a texel density of about 1 cm at level 20 and coarser for LODs. Each LOD gets its own atlas and UVs; shared textures between LODs come from the same tile atlas where LODs reuse it (04a §6.1).
- [ ] Faces no camera saw keep no UVs and render in their class colour (22.3).
- [ ] The privacy switch `privacy.blur` (default on; a no-op with a log line for `kitti360` inputs, whose images are released as they are) is in the configuration. It is applied **before** view selection, so no unblurred pixel reaches a texture (04b §8.1).
- [ ] Parallel only across tiles. Within a tile, frames are processed in frame order on one thread (task 18's convention).

**Tests:**
- [ ] On a synthetic scene (a textured plane and wall rendered from three known poses into the fixture): the wall's texture comes from the most frontal view; a face hidden behind the wall from one view takes another; the seam between two views has a mean colour step below a threshold after levelling.
- [ ] The same tile textured with one and with eight workers is byte-identical.

## 22.7 Small holes, the pack writer, the first textured world
04b §6.3, 04a §6.1, §6.2, §8, D-271.

- [ ] `stages/small_holes.py`, before texturing:
  - Boundary loops in facades and objects (not ground: ground holes are filled in task 18.6) with an area up to `small_hole_area` (default 1 m², recorded in the manifest) are filled with **Poisson patches**.
  - The patches are flagged `filled`, take the surrounding class, and are textured from neighbouring texels by the texturing stage.
  - Larger gaps stay open, for the backdrop.
- [ ] Pack writer (task 18.7):
  - It writes `textures/`, with tiles referencing textures through `AVIS_texture_ktx2` (22.2's layout).
  - Each index entry lists its texture hashes and its source drive.
  - The manifest gains the `textures` capability, `small_hole_area` and the texturing settings; each drive already has its sun.
- [ ] `configurations/kitti360_provided.yaml` turns `textures: on` and names the cameras to texture from. Rebuild the first world and record its size and build time.
- [ ] The inspect tool (task 18.10) gains texture statistics: textured face ratio, texel density per LOD, and total texture bytes.

**Tests:**
- [ ] On the synthetic scene: a 0.5 m² facade hole is filled and flagged; a 3 m² one stays open; a ground hole is left to task 18.6's fill.
- [ ] Every texture hash in the index exists in `textures/`, and the C++ reader resolves every texture of the pack (22.2).
- [ ] A textured tile's bytes are stable across thread counts.

## 22.8 Synthetic test world: textures
13 §6; task 18.9.

- [ ] A small procedural texture per class (a checker or a stripe in the class colour, 256 × 256), written through 22.5's writer. Its manifest then lists every capability, and every sensor model runs on it.
- [ ] One wall gets a **checker of known texel size**, and the road a **painted arrow**, so camera tests can measure positions in images.
- [ ] A small facade hole (filled, flagged) and a large one (open), for the backdrop test.
- [ ] Recorded camera frames in the synthetic sequence fixture, for `recorded_frames` and the camera check. They are rendered once from the textured world and stored as PNGs, so the "recorded" image is known.
- [ ] Regenerating the pack is byte-identical, and it stays well under 5 MB.

## 22.9 Renderer: sensor views and the deterministic profile
11 §16, 13 §6, D-261.

- [ ] `render_settings::sensor_profile()`:
  - No TAA and no jitter.
  - Fixed exposure (`exposure_mode::fixed`, a fixed EV100 chosen for daylight).
  - GTAO without temporal accumulation, and no progressive LOD.
  - No async-compute overlap whose timing could change results; all passes on the graphics queue.
  - A fixed tonemapper.

  The golden-image tests of 13 §6 switch to it.
- [ ] `rendering/sensor_view.*`: a `sensor_view_request { name; world_from_sensor (f64 → f32 in the run frame); projection (22.10); size; outputs[] (rgb8, rgba8, gray8, depth_f32, label_u16) }`. The renderer builds one render-graph view per request at the sensor's resolution, with no history (`view_options::taa = false`, `reset_history = true`).
- [ ] **One graph per step.** `scene_renderer::render_sensor_views(snapshot, requests) → sender of sensor_view_result[]` records every request of the step into one graph and one submission, with readback through the transfer queues (task 7's readback queue). In the World this is "one frame" of the renderer: frame-index-based retirement works unchanged with one frame in flight.
- [ ] The World can create the renderer without a swap chain or Qt. `renderer_dependencies` takes only what the World has: device views, frame scheduler, pipeline cache, upload and readback queues, shader library. `render_system`'s Workbench-specific setup stays in the Workbench.

**Tests** (`test_sensor_view.cpp`, `[renderer][gpu]`, synthetic world):
- [ ] A 640 × 480 view of the checker wall renders the checker's corner at the expected pixel within 0.5 px.
- [ ] Two renders in one process and in two processes give bit-identical `rgb8` on the development GPU (on WARP only the first is checked).
- [ ] Changing a Workbench render setting doesn't change a sensor view.

## 22.10 Renderer: camera models and outputs
11 §16, 02a §4.1, 04a §2.2, §8.

- [ ] `rendering/sensor_projection.*`:
  - **Pinhole**: the intrinsics (`fx`, `fy`, `cx`, `cy`, image size, near 0.1 m, far at `max_distance`) as an off-centre reverse-Z projection. The optical-axis permutation (camera +z forward, +x right, +y down) lives in the view matrix (04a §2.2).
  - **Brown–Conrady**: render an undistorted pinhole with a margin, then warp.
  - **MEI**: render a **cube map** and warp it. The face size is chosen so the warp never undersamples: the fisheye's pixels per radian at its centre × π/2, rounded up to a multiple of 8.
- [ ] `passes/camera_warp_pass.*` and `camera_warp.cs.hlsl`: per output pixel, the unprojected direction (Brown–Conrady by fixed-point iteration, MEI in closed form), sampled from the pinhole or cube map with bilinear filtering for colour and nearest for depth and labels. Pixels outside the model's valid area get the backdrop colour and `void`.
- [ ] **Outputs** (`passes/sensor_output_pass.*`, `sensor_output.cs.hlsl`), packed tightly into the readback buffer with the row stride reported:
  - `rgb8` and `rgba8` from the tonemapped colour, sRGB.
  - `gray8` with Rec. 709 weights.
  - `depth_f32` as **metric range along the ray** (not view z), with +∞ where nothing was hit.
  - `label_u16` from a class-id target written by the G-buffer pass: the face's class (22.3's buffer), the actor's or the vehicle's class, and the class table's `void` id where nothing was hit.
- [ ] **Sky and backdrop** (04a §8, D-271): pixels whose ray leaves upward see the sky model from the run's sun; large holes, the world's edge and anything beyond the far ring show a neutral backdrop colour (`render.sensor.backdrop`, mid grey), with `void` labels. Baked lighting in textures is accepted; hosted vehicles cast shadows into it.
- [ ] The **effective calibration** (what was rendered, after any clamping) is returned with each result for the payload (02a §4.1).

**Tests** (`test_sensor_view.cpp`, `[renderer][gpu]`):
- [ ] A pinhole with KITTI-360's `image_00` intrinsics projects the checker corner where the CPU projection says, within 0.5 px.
- [ ] The MEI warp maps 20 known directions (including beyond 90° off-axis) to the expected pixels within 0.5 px.
- [ ] `label_u16` gives the wall's class on the wall, the actor's class on an actor box, and `void` through the large hole and on the sky.
- [ ] `depth_f32` matches the CPU BVH's ray distance within 1 cm on 100 pixels.
- [ ] `gray8` equals the luminance of `rgb8`.

## 22.11 World: far ring
05 §5.2, D-246.

- [ ] At `subscribe` (task 19.6), cameras add their `max_distance` (capped at `R_active_max`, 200 m) to `R`, and `R_far` becomes the largest camera `max_distance` (default 500 m). Both are fixed once every host has subscribed.
- [ ] The world store keeps a **far ring** per camera-bearing vehicle and `world`-bound camera: tiles between `R` and `R_far` at level 18 to 500 m and level 17 beyond, chosen by the distance from the tile's centre to the nearest pose. Prefetch covers it as for the active set. A step waits for a missing far-ring tile like an active one.
- [ ] Only camera rendering reads far-ring tiles. Lidar, contacts, `ideal_objects` and the CPU BVH ignore them. Far-ring tiles are welded to each other and to the active set only along matching LODs, so a border between levels may show a small crack (accepted, see Open points).

**Tests** (`test_far_ring.cpp`, `[world]`, synthetic world with a long route):
- [ ] The far ring for a pose equals a brute-force selection.
- [ ] A world without cameras has no far ring.
- [ ] A step waits for a far-ring tile that isn't resident, and the composed set is the same as with everything preloaded.
- [ ] A far-ring tile never appears in a lidar hit or a contact.

## 22.12 World: camera scene and `rasterized_camera`
05 §8.3, 11 §16, D-243, D-272.

- [ ] `pack_texture_resolver.*`: the World's `texture_resolver` over the pack's `textures/` (through the IO layer); textures shared between tiles stay resident once.
- [ ] `sensors/camera_scene.*` builds a `scene::snapshot` from the composed state `k`, deterministically and in id order:
  - The active tiles at full detail and the far-ring tiles at their LODs, placed in the run frame.
  - Recorded and stationary actors as boxes in their class colour.
  - Hosted vehicles with their display models, or else their contact meshes in the class colour (D-243).
  - The run's sun and sky.

  Tiles keep their mesh versions across steps, so the residency cache uploads each tile once.
- [ ] `sensors/camera_renderer.*` owns the renderer instance, created by `world_root` (22.9). Per step it collects every camera request of every host and every `capture`, renders them in **one submission together with the lidar dispatches** (05 §3), and waits for both before `observe`.
- [ ] `sensors/rasterized_camera.*`, a `sensor_model`:
  - Parameters by schema: `width`, `height`, `format`, intrinsics or a `preset` per KITTI-360 camera (`kitti360_image_00` … `_03`), `distortion`, `max_distance`, `rate_hz`, `see_own_vehicle` (default false).
  - Per visibility group: its own vehicle only with `see_own_vehicle`, and other hosts' vehicles only in its visibility group, through per-view instance masks in the snapshot.
  - It reports the effective calibration, and passes the conformance suite (19.11).
- [ ] The **sun**: the main drive's from the manifest. A scenario's `visualization.environment.sun` overrides it and raises one `warning` marker at load ("baked shadows won't match", D-272).

**Tests** (`test_rasterized_camera.cpp`, `[world][gpu]`, synthetic world):
- [ ] The camera conformance cases.
- [ ] The own vehicle is invisible without `see_own_vehicle` and visible with it.
- [ ] A ghost host's vehicle is invisible to another group.
- [ ] A recorded actor appears at its interpolated pose, its class in `label_u16`.
- [ ] The sun override raises one warning marker.
- [ ] A step with a lidar and two cameras makes one submission (counted through the RHI's statistics).

## 22.13 World: encodings, recorded images, camera `capture`, hashes
02a §5.4, §9, 05 §8.4, §8.5, D-234.

- [ ] `sensors/image_encoding.*`: the encoding per host and sensor.
  - `raw` when the host's session peer is local (`session::is_local_peer`, task 13.2, overridable by `world.yaml → zenoh.local_peers`). *19.13 has the rule (`image_encoding_for` in `sensors/sample_publisher.h`). The World doesn't know a host's Zenoh id yet: append it to `register_vehicle`, or take it from the query.*
  - `qoi` across a LAN for `rgb8` and `rgba8`.
  - `raw` for `gray8`, `depth_f32` and `label_u16`.
  - `jpeg` when the host setup's kind-level parameter asks for it (22.14's WIC encoder, quality from the parameter; the header says lossy).
  - QOI and JPEG encoding run on parallel workers, joined before the step continues.
- [ ] `recorded_frames` serves camera images of the main drive's sequence pack as stored (PNG, `encoding: png`) without decoding, with the recorded calibration. A pose more than 5 cm off is `degraded`. *The model is a `lidar` one in the catalogue (19.13), and an entry has one kind.*
- [ ] `capture` for cameras (02a §9): a one-shot camera sample at a `world` pose against the committed state, rendered in its own submission outside the step. With `recorded_frame`, it also returns the recorded image of that camera at that time. Both payloads go on the capture keys. It logs a simple number to point at bad tiles: the mean absolute difference of the two images over non-`void` pixels.
- [ ] `--record-hashes` hashes **decoded pixels** (and the effective calibration), so raw, QOI and PNG deliveries of the same pixels hash the same. JPEG samples hash their decoded pixels too, reproducible on the same OS and WIC version.

**Tests** (`test_image_encoding.cpp`, `[world]`):
- [ ] A local host gets `raw` and a remote-looking one (forced by configuration) `qoi`; both decode to identical pixels with identical hashes.
- [ ] `depth_f32` stays `raw` for a remote host.
- [ ] A recorded image is forwarded byte for byte.
- [ ] A camera `capture` with `recorded_frame` on the synthetic fixture returns both images, with a mean difference below a small threshold (the fixture's "recording" was rendered from the same world, 22.8).

## 22.14 Network: image codecs
02a §5.4; resolves task 13's open point on PNG and JPEG.

- [ ] `network/image_codecs.h` gives one decoder for host and Workbench:
  - `decode_camera_image(const camera_payload&) → result<camera_image>` covers `raw`, `qoi` (task 13.12) and `png`/`jpeg` through WIC, keeping the payload's format (`gray8` stays one channel, `rgb8` three).
  - `encode_jpeg(image, quality)` through WIC for the World.
  - WIC is used directly, as the scene library's `wic_decoder` does; `avis::network` doesn't depend on `avis::scene`.
- [ ] Decoding checks `width`, `height`, `format` and `row_stride` against the payload's header (`payload_invalid`).

**Tests** (`test_network_image_codecs.cpp`, `[network][unit]`):
- [ ] Raw, QOI and PNG encodings of the same `rgb8` image decode to identical pixels.
- [ ] `gray8` PNG stays one channel.
- [ ] A JPEG round trip has a PSNR above a threshold, and two encodings of the same image give identical bytes.
- [ ] A header that disagrees with the pixels is `payload_invalid`.

## 22.15 Driver Host: camera samples for models
05a §5.1, §10.1; task 20.6.

- [ ] `sample_receiver` decodes camera samples on parallel workers with 22.14, joined before the model is called.
- [ ] `sensor_sample_view` gains `camera_view { width; height; format; row_stride; std::span<const std::byte> pixels; calibration }`. The pixels live until the model call returns.
- [ ] The host's `--record-hashes` hashes decoded camera pixels like the World does.
- [ ] `model_testing`'s `fake_world` and the conformance suite (task 20.10) can feed scripted camera images.
- [ ] `example_lane_follower` declares an optional front camera in its host setup (`kitti360_image_00` preset). It doesn't use it, so its outputs stay bit-identical with and without the camera; the camera exists for the milestone run and the determinism test.

**Tests** (`test_camera_samples.cpp`, `[driver_host]`, against task 13.13's fake World):
- [ ] Raw, QOI, PNG and JPEG samples reach a test model with the expected format and size, and the lossless ones as identical pixels.
- [ ] A test model that hashes its input gives the same output for raw and QOI deliveries.
- [ ] A truncated sample is a `host_fault` naming the sensor, not a crash.

## 22.16 Workbench: textured world tiles
12 §12, 02 §5.10.

- [ ] `world_tiles/texture_fetcher.*`: after a tile's glTF arrives, the textures it names that the cache lacks are fetched with `asset` in the same priority order, sharing the four-in-flight limit with tile fetches (12 §12).
- [ ] `world_tiles/cache_texture_resolver.*`: the Workbench's `texture_resolver` over the tile cache. The tile cache stores textures by hash beside glTFs, already specified in 12.24.
- [ ] `world_tile_representation` draws tiles **textured** by default, and *View → World tiles → Class colours* switches back to milestone 1's colouring. The debug colouring of `filled` and `changed` faces draws over textures.
- [ ] **Texture budget**: a texture share of the world-tile budget (see Open points). Over budget, far tiles' textures are uploaded with `skip_levels` (22.3) before near ones lose detail. The *Statistics* overlay shows resident texture bytes.

**Tests** (`test_texture_fetcher.cpp`, `[workbench]`, fake World):
- [ ] A tile naming two textures fetches both once, and a second tile sharing one fetches only the other.
- [ ] Fetches never exceed four in flight.
- [ ] Over budget, the farthest tile's texture is the first to lose levels.

## 22.17 Workbench: camera panels, camera capture and check
12 §11.1, 05 §8.5, D-238.

- [ ] `ui/sensor_view_model.*`: one entry per camera sensor of every host, from the hosts' `load` replies (the sensor keys, 02 §5.8). The `sensor_observer` (task 12.20) subscribes to each camera key, decodes on a parallel worker with 22.14, and keeps the **latest** frame per sensor with its step.
- [ ] Camera frames **don't hold the commit** (D-238). A panel shows the frame's step and dims while it lags behind the committed step; when paused it catches up.
- [ ] `ui/camera_image_provider.*` (a `QQuickImageProvider`, or a texture through the shared ring if copies prove too slow, see Open points) feeds `qml/CameraPanel.qml`.
- [ ] `qml/CamerasTab.qml`: a grid of panels. Per panel there's a format switch for multi-output sensors: colour, depth with a colour map, labels with class colours.
- [ ] The camera's frustum is already drawn in 3D (`display_shape: frustum`).
- [ ] *Capture* (task 12.28) offers camera models. The result opens in the *Cameras* tab as a pinned panel.
- [ ] *Check sensors at recorded frame* for a camera (`qml/SensorCheckView.qml`): the synthetic and recorded images side by side, or as a blend with a slider, stepping along `recorded_drive`. The World's logged mean difference is shown under the images.

**Tests** (`test_sensor_view_model.cpp`, `[workbench][unit]`):
- [ ] The model shows the latest frame per sensor and its lag state.
- [ ] A frame for a step that was rolled back by *Reset* is dropped.
- [ ] Decoding errors show in the panel and the log, not as a crash.
- [ ] A manual checklist covers the panels, the format switch, capture and the check view (22.18).

## 22.18 Determinism, cost and the milestone-2 run
03 §6, 13 §6, D-261.

- [ ] `system_determinism_synthetic` (task 21.3) gains a pinhole and an MEI camera on the lane follower's vehicle. Two runs must give identical hashes per process on the same GPU and driver, also with `zenoh.shared_memory.enabled` toggled (raw vs. raw over shared memory) and with the host forced remote (QOI).
- [ ] Measure the camera cost per step on the development machine and record it in **As implemented**. The setup is one 1408 × 376 perspective camera and one 1400 × 1400 fisheye at 10 Hz, alongside the 64-beam lidar. Record the render, warp, readback and encoding times separately (the World's `timings`).
- [ ] **Milestone-2 checklist** in the Workbench, recorded with screenshots:
  - The textured first KITTI-360 world, with LODs and textures streaming in.
  - Camera panels for `image_00` and `image_02` while the lane follower drives. They lag while playing and catch up when paused.
  - The camera check against recorded images along the drive, side by side and blended, with bad tiles noted.
  - Holes, backdrop, sky and the main drive's sun as 04a §8 describes.
  - The scenario's sun override with its warning marker.
  - Label and depth outputs in the panel's format switch.
- [ ] Update the designs where the implementation differs: the BC7 encoder and settings in 04b §8.1; `AVIS_texture_ktx2`'s layout in 04a §6.2; the sensor profile in 11 §16; the image codecs in 02a §5.4. Add rows to the [README](README.md) and an **As implemented** section here.

## Acceptance criteria
- The world builder produces textured tiles (BC7 KTX2, byte-identical across thread counts), with small facade holes filled and flagged. The synthetic world carries textures and recorded camera frames.
- The scene library reads KTX2 and resolves `AVIS_texture_ktx2` by hash. The World and the Workbench load textured tiles, the Workbench from its tile cache.
- The World renders camera samples headless in the sensor profile, in one submission with the lidar, for pinhole and MEI cameras, with `rgb8`, `gray8`, `depth_f32` and `label_u16` outputs. They are bit-identical on the same GPU and driver, and pass the conformance suite and the measured-property tests.
- Camera samples reach models as identical pixels whatever the lossless encoding, and hashes don't depend on the encoding.
- The Workbench shows camera panels that never hold the commit, camera captures, and the camera check against recorded images.
- All tests pass in Debug, Release and ASan; `[gpu]` tests pass on the development machine. The milestone-2 checklist passes.

## Open points
- **BC7 encoder.** A Python binding to bc7enc_rdo (or another encoder) with deterministic output at fixed settings, to be checked on Windows and Python 3.14 (22.5, D-304).
- **Fisheye rendering.** A cube map warped per pixel (exact, six views) or a wide pinhole (cheaper, limited to under 180°). Recommended: the cube map for MEI, since KITTI-360's fisheyes exceed 180°. The cost of six views per fisheye is measured in 22.18.
- **Texture memory in the Workbench.** Textured tiles raise GPU memory. Proposed: the world-tile budget of task 12's open points gets a texture share (`world_tiles.texture_budget_mib`), with far tiles' finest levels skipped first (22.16).
- **Cracks between far-ring LODs.** LODs share border vertices only with full detail (task 18.7), so a level-18 tile next to a level-17 tile may show a hairline gap at 500 m. Accepted for cameras. If it shows, the writer can keep level-18 border vertices in level 17.
- **Camera panels in QML.** A `QQuickImageProvider` copies each frame through the CPU. At two cameras at 10 Hz that's about 75 MB/s, probably fine. If not, upload frames as textures into the Workbench's device and show them through the shared ring.
- **JPEG reproducibility.** WIC's JPEG encoder is deterministic for the same input, quality and OS build, but not guaranteed across Windows versions. Hashes of JPEG runs are compared only on one machine.
