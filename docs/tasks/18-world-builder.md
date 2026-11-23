# Task 18 — World builder: the first world (R0, R1)

| | |
|---|---|
| Milestone | **1** (the first end-to-end run): stages **R0** and **R1** of [04b §12](../design/04b-world-conversion.md#12-stages-of-work), plus the **synthetic test world** that the run-time tests use ([13 §6](../design/13-build-and-quality.md#6-testing-strategy)). Textures (R4) are milestone 2 ([task 22](22-milestone-2-cameras.md)); the compute path (R5) milestone 3 ([task 23](23-milestone-3-compute-path.md)). |
| Design | [04b — World Conversion](../design/04b-world-conversion.md) §1–§7, §8.2, §8.3, §10, §11; [04a](../design/04a-mesh-world.md) (the pack format, classes, frames); [04 §3, §4, §5](../design/04-scenario-and-dataset.md#3-kitti-360) (KITTI-360, the sequence pack, data-trace). Decisions D-09, D-203, D-251 to D-256, D-263, D-265, D-266, D-267, D-268 ([99](../design/99-decisions-and-open-questions.md)). |
| Packages | `data_trace` (`tools/data-trace/`, extended: ingest, adapters, canonical recording, blob files), `avis_world` (`tools/world-builder/`, new: plan step, stages, pack writer, `avis_world.geo`) |
| New files | `tools/world-builder/`: `pyproject.toml`, `uv.lock`, `src/avis_world/` (`geo.py`, `class_table.py`, `plan.py`, `stages/` — `trajectory.py`, `dynamic_removal.py`, `surface.py`, `tiling.py`, `classes.py`, `reflectivity.py`, `lods.py` — `actors.py`, `routes.py`, `pack.py`, `gltf_writer.py`, `cli.py`), `configurations/kitti360_provided.yaml`, `scripts/make_golden_vectors.py`, `tests/`<br>`tools/data-trace/`: `src/data_trace/canonical/` (rig, manifest, products), `src/data_trace/adapters/kitti360/`, blob writer and lidar sweep payloads in `formats/format_pack.py`, `types/` (`frame`, `pose`, `ins`, `camera_index`, `lidar_index`) |
| Data | `tests/data/geo/golden_vectors.json`, `tests/data/worlds/synthetic/` (the synthetic test world pack), `tests/data/dataset/` (a tiny synthetic sequence pack); the first KITTI-360 world under the user's world root (not checked in: CC BY-NC-SA, D-09) |
| Tests | pytest in `tools/data-trace/tests/` and `tools/world-builder/tests/`; the C++ side reads the output in task 16.9 |
| Prerequisites | Python ≥ 3.14 with `uv` (13 §5); KITTI-360's `data_poses`, `data_poses_oxts`, `calibration`, `data_3d_raw` (Velodyne), `data_3d_semantics`, `data_3d_bboxes` for one training sequence (04b §11). No C++ task is needed to start; [task 16](16-geo-and-world-assets.md) fixes the binary layouts (16.4, 16.5, 16.7) that 18.7 writes, and reads what this task produces. |

The world builder turns a recording into a **world asset pack**: geo-referenced triangle-mesh tiles on the quadtree with classes, reflectivity and a drivable surface, plus recorded and stationary actors, routes and spawns. Milestone 1 needs the **first world**, built from KITTI-360 with its provided products (`kitti360_provided`): provided poses, boxes and labels, TSDF tiles from the fused static points, no textures. The compute path is built later on the same stage interfaces. This task also writes the synthetic test world, so the World and the Workbench are tested without a dataset.

**Not in this task.**
- Textures and camera ingestion (R4, task 22); the compute path, `refine` modes and the degraded variants (R5, task 23); actors from a detector and tracker (R6, task 24); fusion (R7, task 25).
- The `raw_files` and own-recording adapters (04b §2.3); `raw_files` comes with task 23.

```mermaid
flowchart LR
    r1[18.1 world-builder skeleton,<br/>avis_world.geo, golden vectors] --> r4[18.4 Canonical recording<br/>in, stage modes, plan step]
    r2[18.2 Sequence pack v3:<br/>blobs, lidar channels, manifest] --> r3[18.3 kitti360 adapter, rig]
    r3 --> r4
    r4 --> r5[18.5 Trajectory, removal,<br/>actors]
    r5 --> r6[18.6 Surface: TSDF,<br/>tiling, holes]
    r6 --> r7[18.7 Classes, reflectivity,<br/>LODs, pack writer]
    r7 --> r8[18.8 Determinism]
    r7 --> r9[18.9 Synthetic test world]
    r8 --> r10[18.10 The first world,<br/>inspect tool, docs]
    r9 --> r10
```

**Order.** 18.1 and 18.2 are independent. 18.1's golden vectors unblock task 16.1; 18.2's tiny sequence fixture unblocks task 16.8; 18.9's synthetic world unblocks task 16.9 and every World test. So 18.9 should follow 18.7 straight away, even before the first KITTI-360 world is good.

## Conventions for this task
- **Python-first** (D-263): heavy numerics come from native libraries called from Python (Open3D or VDBFusion for TSDF fusion, numpy, scipy). The **dependency policy** (D-254) allows heavy dependencies here only; they never reach `avis::*` or the applications.
- **`uv`-managed**, versions pinned by `uv.lock`; the manifest records the tool version, the configuration and the lock file's hash (04b §10).
- **One axis convention** (04a §2.2) from ingest on: adapters convert source frames; no stage sees a source frame.
- **Deterministic regardless of thread count** (04b §10): parallelism only across tiles; within a tile, sweeps in timestamp order on one thread; fixed orders for reductions and sorting. Every test that writes a pack checks it with two thread counts.
- **Tests** run on small fixtures (a synthetic mini-sequence, a short KITTI-360 window when the data is present, skipped otherwise). No score: the tool prints a few numbers only to point at where to look (04b §11).

## 18.1 World-builder skeleton, `avis_world.geo`, golden vectors
04a §4, 04b Code placement, 13 §5.

- [x] `tools/world-builder/` as a `uv` project like data-trace, with a `world-builder` entry point (`avis-world` CLI: `plan`, `build`, `inspect`). *As implemented: the package is `world-builder` (`numpy`, `pyyaml`; `pyproj` and `pytest` in the `dev` group, since only the golden-vector script uses PROJ). The three commands parse their arguments and exit with code 2, naming the task that implements them (18.4, 18.4–18.8, 18.10).*
- [x] `avis_world/geo.py`: the twin of `avis::geo` (16.1): geodetic ↔ ECEF, cell ids (Morton, `z/x/y`), anchor frames, `anchor_to_run`, tile corners, owning tile, yaw ↔ heading, epoch shift. numpy only; `pyproj` only for map projections at the boundary. *As implemented, the choices 16.1 must reproduce:*
  - *ECEF → geodetic iterates `latitude = atan2(z + e²N sin φ, p)` to a fixed point and takes the height along the normal (`p cos φ + z sin φ − N(1 − e² sin² φ)`), stable at the poles.*
  - *Cell ids: the level in bits 59–63; bit `i` of `x` at bit `2i + 1`, bit `i` of `y` at bit `2i`; so levels 0–29. Children in id order: `(x0, y0), (x0, y1), (x1, y0), (x1, y1)`. `containing` is half-open like `floor`, clamps latitudes beyond the Mercator square (±85.0511°) to the edge rows and maps longitude 180° to −180°.*
  - *A cell's centre (the anchor origin) is the centre of its Mercator square, `(x + ½, y + ½)`, on the ellipsoid. Corners come from integer grid positions in the order south-west, south-east, north-east, north-west, so neighbours share bit-identical corners.*
  - *Border planes are built from their corners in one fixed order (meridian edges north to south, parallel edges west to east), with the up direction at the chord midpoint; neighbours use the same plane bit for bit. A tile owns its west and north borders (like `containing`). `owning_tile` decides the column by the meridian planes first, then the row by that column's parallel planes, so ownership is a partition; columns wrap at the antimeridian.*
  - *`anchor_frame` accepts level-16 cells only; `make_run_frame` takes any cell at or below level 16. `distance_from_run_anchor` is horizontal. Headings are in [0, 360), yaws in (−π, π].*
  - *`shift_epoch(point, from, to, plate = "eurasia")` moves the point by `ω × X` per year with ITRF2020-PMM's Euler pole for Eurasia (−0.085, −0.519, 0.753 mas/yr); the model's origin rate bias is left out (a common sub-mm/yr offset). Karlsruhe moves 19.0 mm/yr east and 15.5 mm/yr north, as published velocities say.*
  - *`Datum` has `Realisation.itrf2020 = 1`.*
- [x] `scripts/make_golden_vectors.py` writes `tests/data/geo/golden_vectors.json` from **independent references** where one exists (`pyproj` for ECEF and geodetic, published Web Mercator tile formulas for cells) and from `avis_world.geo` for the Avis-specific parts (anchors, corners, ownership), each vector with its source. Points: Karlsruhe, the equator, 60°N, near the antimeridian, a pole-ward cell at level 20. *As implemented: tile corners come from an independent reference too (the inverse slippy-map formula, then PROJ), and the Morton values from a bit-by-bit interleave in the script. Added: both sides of the antimeridian, Sydney at 8848 m, the poles and points below the ellipsoid for the inverse, points beyond the Mercator square, level 29. PROJ's ECEF → geodetic loses about a millimetre at satellite altitudes (1.4 mm at 358 km), so the highest point is at 11 km and the script checks each PROJ reference by its round trip (within 1 µm). Ownership vectors are 1 mm either side of borders, 30 m above a border, and in the four quadrants around a corner, inside an anchor, at its corner and across the antimeridian. The file also carries the tolerances. `--check` compares instead of writing.*
- [x] `avis_world/class_table.py` reads `data/world/class_table.yaml` (task 16.3). *As implemented: this task wrote the YAML (16.3's first checkbox), with 04a §5's classes, ids grouped by tens (0 `unknown`, 1–6 ground, 10–15 structures, 20–23 street furniture, 30 vegetation, 40–49 movable), `null` friction and rolling resistance where nothing drives, and starting values for rolling resistance and reflectivity. `unknown` is neither ground nor obstacle by class: its faces take the geometric fallback (04b §8.2). The reader rejects duplicate ids or names, unknown keys, a drivable class that isn't ground and a ground class without friction.*

**Tests:** `tests/test_geo.py` checks `avis_world.geo` against every golden vector with the same tolerances as C++ (16.1); regenerating the vectors from a clean checkout gives the same file. *As implemented: also the round trip at 500 random points, Morton parents and ancestors, string and level bounds, ordering, neighbouring anchors 0.0055° apart at Karlsruhe, `anchor_to_run` there and back within 1e-12, shared corners and planes, exactly one owner for 400 points around a corner, headings, the plate velocity; `tests/test_class_table.py` checks the table against 04a §5 and rejects invalid tables. 39 tests: `uv run pytest` in `tools/world-builder`.*

## 18.2 Sequence pack v3: blobs, lidar channels, manifest
04 §4, §5.

- [x] `format_pack.py`: **variable-size records**: an index stream of `{timestamp, offset u64, size u32}` (plus optional `exposure_us f32`, `gain f32` for cameras) and the companion `.avd` blob file (`"AVBL"`, version, payload count; 04 §4.2). The page layout and version 3 stay as they are. *As implemented: `write_pack_file(path, streams)` writes any streams of records (mappings by field name) with `struct` layouts; `PackFormat`, the YAML `pack` command's writer, now goes through it. A value out of its field's range is an error and leaves no file. `BlobWriter` writes blob version 1; an index record's offset counts from the start of the blob file (the first payload is at 16). `formats/pack_reader.py` reads both back (for tests and the world builder) and checks a stream's layout against a type.*
- [x] Payloads: camera images as the source's encoded bytes unchanged (A-14); **lidar sweeps** with `u32 point_count`, `u8 channel_mask` (`intensity`, `ring`, `time_offset`), positions as one `f32x3` block in the sensor frame, then one block per present channel in bit order. *As implemented: `LidarSweep` (numpy arrays) with `encode` and `decode`; the mask bits are 1 intensity, 2 ring, 4 time offset, and a decoder refuses unknown bits and wrong lengths. Every sweep of a stream has the same channels, and the manifest lists them.*
- [x] Stream types in `types/`: `frame` (`u8 has_pose`), `pose` (`f64[12]`, `quality u8`, `sigma f32[6]`), `ins` (the 30 OXTS fields, 228 bytes with the timestamp), `camera_index`, `lidar_index`. *As implemented: arrays are one scalar field per element (`transform_00` … `transform_23`, `sigma_x` … `sigma_yaw`), so the descriptors stay as they are; `ins` uses the oxts reader's field names, so the YAML packer can write it too. Cameras with exposure and gain use a sixth type, `camera_index_exposure` (28 bytes; a reader tells it by the field count). `camera_index` and `lidar_index` have the same layout.*
- [x] The manifest of 04 §4.7 (`avis_pack: 2`, adapter, `time_base_ns`, epoch, `geo_frame`, frames, split, products, streams with records, rate, channels, `xxh3` and `blob_xxh3`, `content_hash` over the sorted file hashes) and idempotence (files whose hashes match are skipped). *As implemented: `data_trace/canonical/` has `manifest.py` (metadata, hashing, `verify_sequence_pack`) and `sequence_pack.py` (`SequencePackWriter`: frames, streams, camera and lidar streams, boxes, then `finish` writes the manifest). Each file is written as `<name>.partial` and replaces the old one only when its hash differs. `content_hash` is the xxh3 of the sorted 16-digit hashes concatenated. Added to 04 §4.7: a `boxes` entry, the `local_enu` geo frame, the time base for sources without frames, the allowed splits and products.*
- [x] A **tiny synthetic sequence fixture** (a straight drive of 20 frames: frames, poses, ins, one camera of 8 × 8 PNGs, one lidar with all channels, two boxes) written by a test helper and copied to `tests/data/dataset/` for task 16.8. *As implemented: `data_trace/testing/straight_drive.py` writes `tests/data/dataset/straight_drive/` (via `scripts/make_sequence_fixture.py`, `--check` to compare): 20 frames at 10 Hz eastwards at 10 m/s in a local ENU frame at 49°N 8.4°E, poses with a gap at frame 7 (`has_pose = 0`, 19 poses), 191 INS records at 100 Hz, `image_00` as uncompressed 8 × 8 RGB PNGs with exposure and gain, `velodyne` with 64 points per sweep and all three channels, a parked car (static) and a car driving ahead (dynamic, 20 frames). Every value is exact or computed without trigonometry, so the bytes don't depend on the machine; a `.gitattributes` keeps git from converting the manifest's line endings. The `.avb` layout wasn't fixed yet; this task fixed it (04 §4.3): the object table holds every object with a `dynamic` flag, so tracks have their class. `rig.yaml` comes with 18.3.*

**Tests:** a round trip of every stream type and both payload kinds (with and without channels); the fixture's manifest hashes verify; packing twice skips unchanged files; the C++ reader reads the fixture (task 16.8). *As implemented: `tests/pack/test_stream_types.py` (record sizes, round trips over several pages, layout matching, blobs, sweeps with every channel combination and the block order, invalid sweeps, boxes with corners) and `tests/canonical/test_sequence_pack.py` (the manifest's fields, hashes that verify and a changed byte that doesn't, every stream read back, packing twice rewrites nothing and keeps file times, a changed file is rewritten, the checked-in fixture is what the generator writes, invalid streams and metadata). 98 tests: `uv run pytest` in `tools/data-trace`. The C++ side is task 16.8.*

## 18.3 `kitti360` adapter and the rig
04b §2.2, §2.3, 04 §3, §4.4, §4.8.

- [x] `data_trace/canonical/`: the **canonical recording** (04b §2.2): `rig.yaml` (per sensor id, kind, model and intrinsics — `pinhole` with Brown–Conrady, `mei`, `kannala_brandt` — extrinsics to the vehicle frame in Avis's convention, time source and latency, kind-specific properties such as the lidar beam layout, range compensation and intensity model), streams in sequence-pack format on one time base, provided products with their source and caveats, and the recording manifest. *As implemented: `canonical/rig.py` (`avis_rig: 1`; extrinsics sensor → vehicle as translation and `w, x, y, z` quaternion, optional uncertainty; each sensor names its pack `stream`; time sources `sensor`, `host`, `gnss`, `unknown`; every intrinsic of a model is required). The manifest's `products` became a mapping of `{source, caveats}` and gained `rig` and `pointcloud` entries and `frames.source` (04 §4.7). `canonical/fused_points.py` and `formats/format_point_tiles.py` write the fused points as 04 §4.6 tiles, whose byte layout this task fixed. The packs hold no projection: `geo_frame` is `local_enu`, with `converted_from` naming the source frame. `data_trace/geo.py` has the little geodesy ingest needs and is tested against 18.1's golden vectors. The synthetic fixture gained a rig.*
- [x] `adapters/kitti360/` (moving `formats/kitti_360/` here): reads the KITTI-360 layout; writes `frames.avs` (the `image_00` reference timeline, 04 §4.2a), `poses.avs` (provided poses with quality), `ins.avs` (OXTS at 100 Hz), `velodyne.avs` + `.avd` (sweeps with intensity), `boxes.avb` (static and dynamic, 04 §4.3), the provided fused points (`pointcloud/`, 04 §4.6); converts KITTI-360's Mercator pose frame to WGS84 and then to Avis frames; derives the rig by chaining `calib_cam_to_pose.txt`, `calib_cam_to_velo.txt` (and `calib_sick_to_velo.txt`) with the fixed IMU-to-vehicle offset; maps KITTI-360's labels onto Avis's class table (04 §3.2, a mapping table in the adapter's configuration). *As implemented, `dt ingest <configuration>` (`resources/kitti360_ingest.yaml`) runs `Kitti360Adapter`, with its fixed settings in `adapters/kitti360/kitti360.yaml`:*
  - *Frames: every sequence shares one local ENU frame at KITTI-360's Mercator origin (48.9843445°N, 8.4295857°E), on the ellipsoid. Positions go Mercator → latitude and longitude → ECEF → ENU exactly. OXTS altitudes are above mean sea level, so one geoid undulation (47.7 m) is added. Rotations and box axes go through the projection's Jacobian, because Mercator's metre is 1.0019 m of the ground east-west at 49°N.*
  - *KITTI-360's pose frame (the IMU; `poses.txt`) is x forward, y right, z down. Vehicle → pose frame turns 180° about x and moves by the IMU position. That position is 0.91 m up (the Velodyne is 1.75 m above the ground in the sweeps and 0.84 m above the IMU) and assumed above the rear axle.*
  - *Poses: quality 1 (provided), sigma NaN.*
  - *Timestamp repeats in OXTS and the sweeps are dropped with a warning; missing sweep files are skipped.*
  - *Boxes: the object id is KITTI-360's global id (label id · 1000 + instance), `semantic_id` its label id. A dynamic object's instances are its per-frame entries within the window, and every window frame gets an index entry.*
  - *Fused points: the static PLYs whose frame range overlaps the window, binned to disk per tile so a whole sequence never sits in memory; normals from 16 neighbours.*
  - *The label table (`labels.py`) carries both ids: point clouds use `id`, box files `kittiId`. It was checked against every label in the nine training sequences' box files. The class mapping lists every label.*
  - *`formats/kitti_360/format_oxts.py` moved to `adapters/kitti360/`.*
- [x] The switch `products: none` (04b §2.3) declares nothing as provided and uses each stream's own timestamps; it's implemented now (cheap) and exercised by task 23. *As implemented: no poses, boxes or fused points; `has_pose` is 0 throughout. No stream is ever resampled onto the frames, so every stream keeps its own timestamps in both modes.*
- [x] Camera streams (`data_2d_raw`) are optional in milestone 1; the adapter packs them when present, for task 22. *As implemented: `image_00` and `image_01` from `data_rect` (rectified pinholes from `P_rect`), `image_02` and `image_03` from `data_rgb` (MEI); PNG bytes unchanged. The rig always lists the four cameras, with `stream` only when they're packed. `data_2d_raw` isn't on the development machine, so the frames there come from the frame-synchronised OXTS timestamps (`frames.source: oxts_sync`, 04 §4.2a).*
- [x] The local-time-as-UTC timestamp rule and the epoch (04 §4.2, §4.7). *As implemented: `parse_timestamp_ns` as before; the epoch is the first frame's decimal year to two digits (2013.40).*

**Tests:** on a short KITTI-360 window (skipped without the data): the rig's lidar-to-vehicle extrinsic matches a hand-computed chain; a known frame's pose converted to WGS84 lies on the street (within 1 m of a reference point recorded in the test); the class mapping covers every KITTI-360 label; `products: none` produces a manifest with no products. *As implemented: `tests/adapters/test_kitti360.py`.*
- *Most of it runs on a synthetic KITTI-360 layout written by `tests/adapters/kitti360_layout.py`, so no dataset is needed: poses, the rig's chain, boxes, fused points (tiling, deduplication, labels, normals), timestamp repeats, missing sweeps, `products: none`, a window, and a second run that rewrites nothing. Geodesy is checked against the golden vectors.*
- *On the real data: the Velodyne extrinsic equals the hand-computed chain and sits 1.75 m up, and every box label is known.*
- *The pose-on-the-street test needs `data_poses`, which isn't on the development machine, so it is skipped. Its reference is frame 100's OXTS position.*
- *A manual check on frames 0–100 of sequence 0000 put the sweeps on the fused cloud by the raw OXTS poses and the rig: a median of 0.24 m to the nearest cloud point, a mean offset under 2 cm horizontally and ±9 cm vertically. That pack took 78 s (101 sweeps, 1186 INS records, 95 boxes, 3.0 M points in 33 tiles).*
- *115 tests: `uv run pytest` in `tools/data-trace`.*

## 18.4 Stage modes, configuration, the plan step
04b §1, §2.4, §2.5, §11.

- [ ] `avis_world/plan.py`: a **pipeline configuration** (04b §11's YAML) names the adapter output, the rig mapping and a mode plus parameters per stage. Modes: `provided`, `refine`, `compute`, `auto` (default: `provided` if it exists, else `compute`). Each stage declares the channels and products it needs and its fallbacks (04b §2.5).
- [ ] `avis-world plan <configuration>` prints, before anything runs, what every stage will do and why (provided product used, fallback taken, stage unavailable), and fails on a `provided` stage whose product is absent. `build` runs the same plan.
- [ ] A stage interface (`Stage.inputs`, `Stage.run(context)`, `Stage.mode`), so milestone 3 adds `compute` implementations without changing the pipeline. In milestone 1 `compute` implementations exist only where the first world needs them (free-space carving, 18.5); the others raise "not implemented until milestone 3" from the plan step, not mid-build.
- [ ] `configurations/kitti360_provided.yaml` (04b §11): time sync, calibration and trajectory `provided`; removal `auto` with `boxes` and `free_space`; TSDF surface with the voxel bands; semantics `provided`; **textures off** for milestone 1.

**Tests:** the plan step names the right mode per stage for `kitti360_provided` on the fixture, and the fallbacks for a fixture with no boxes; a `provided` stage without its product fails in `plan`.

## 18.5 Trajectory, removal of what moves, actors
04b §4, §5, 04a §7.

- [ ] **Trajectory, `provided`**: the pack's `pose` stream as is, with its quality; a working ENU frame per recording region (the anchor of the start cell); gaps over 0.5 s give a warning (04 §4.5).
- [ ] **Removal** (D-268): a point is removed if it belongs to a movable class (provided boxes: points inside a box at the sweep's time, with a margin) **or** is transient (free-space carving: seen through by later rays; at least 3 rays from at least 2 sweeps, 04b §6.2). Carving runs per tile over the sweeps that see it, in timestamp order.
- [ ] **Actors** from the provided boxes: moving objects become **recorded actors** with their tracks (`time_ns`, `f64` pose in the anchor frame of the cell where the track starts), parked ones **stationary actors** with one pose; a fixed rule tells them apart (the box's travel over its track below a threshold, recorded in the manifest). Each actor's **height offset** to the ground below is measured on the reconstructed ground (after 18.6) and flagged above 10 cm (D-225).
- [ ] **Routes and spawns**: `recorded_drive` from the vehicle's poses (polyline at a fixed spacing, with the timed poses at the recorded rate) and a default spawn `start` at its first pose on the drivable surface.

**Tests:** on the fixture: points inside a moving box are removed and the box becomes a recorded actor with its samples; a parked box becomes a stationary actor; a point seen through by three later rays from two sweeps is carved, one seen through once isn't; `recorded_drive`'s length equals the driven distance within 1%.

## 18.6 Surface: TSDF per tile, tiling, holes
04b §6, §7, 04a §3.5.

- [ ] **Tiling**: level-20 leaf tiles grouped by level-16 anchor cells (04a §3.2); each tile reconstructed with an overlap margin and **cut along its border planes** (the vertical plane through the edge's corners containing the up direction at its midpoint, 04a §3.5), corners from `avis_world.geo` in `f64` ECEF.
- [ ] **TSDF fusion per tile, then marching cubes** (D-252) on the static points of 18.5 (for `kitti360_provided`, the provided fused static points plus the raw sweeps for carving), with **one voxel size per tile** by distance from the nearest trajectory: 0.05 m up to 15 m, 0.08 m to 40 m, 0.16 m beyond (04b §6.2); truncation 3 voxels; weights 1/r² and cos θ; a face kept only if seen in at least 2 sweeps. The settings go into the manifest.
- [ ] **Borders**: border vertices snapped to their edge; **seams between voxel bands zipped** (each side's border vertices inserted into the other's border edges, no T-junctions).
- [ ] **Holes in the road** (D-253): filled with a Delaunay triangulation of the hole's border on a plane or low-order surface fitted to the surrounding ground (including under removed parked cars); the fill takes the surrounding class and is flagged `filled`. Holes in facades stay open in milestone 1 (their Poisson fill is for cameras, task 22).
- [ ] Each tile stored in its anchor frame: an `f64` tile origin, `f32` vertices.

**Tests:** on a synthetic point set of a flat road with a kerb and a wall crossing a tile border: the two tiles' border vertices match exactly in `f64`; a band seam has no T-junction; a 2 m² hole in the road is filled and flagged; the kerb's top stays ground and its side becomes an obstacle face (the slope rule, 18.7).

## 18.7 Classes, reflectivity, LODs, the pack writer
04b §8.2, §8.3, §6.2, 04a §5, §6.

- [ ] **Classes on faces** (04b §8.2): a majority vote of the labelled points within one voxel, weighted like the TSDF; no votes or a winner under 50 % → `unknown`; ties by a fixed priority with obstacle classes first; `unknown` faces take the geometric fallback (ground if flat, low and near the trajectory, else obstacle). The slope limit (30°) makes steep ground-class faces obstacles (04a §5).
- [ ] **Reflectivity** (D-255): every return corrected with `gain(ring) × ρ × cos θ / r^p` using the rig's intensity model; a face's ρ is the median of its corrected returns once it has at least 5, otherwise its class's default.
- [ ] **LODs** (04b §6.2): levels 19, 18, 17 by quadric-error simplification of merged children, keeping border vertices, class boundaries and sharp edges (dihedral above 30°), with budgets of about 25 %, 6 % and 2 % of the full-detail triangles. Border vertices are never moved or removed, so every LOD meets its neighbours.
- [ ] **Pack writer** (`pack.py`, `gltf_writer.py`): the layout of 04a §6.1: one glTF per tile and LOD (`tiles/<anchor z_x_y>/<tile z_x_y>.<lod>.<hash>.glb`) with `AVIS_face_attributes` (task 16.4's layout, listed in `extensionsUsed` only); `index.bin` and `actors.bin` (task 16.5, 16.7); `routes.yaml`; `manifest.yaml` with format version, provenance, drives (one, the main drive, with its recording id and sun position computed from time and place), datum and epoch, cell versions (version 1 for every cell), capabilities (`recorded_actors`, `stationary_actors`, `semantics`, `reflectivity`; no `textures` yet), class table version, settings, per-tile quality (coverage, pose quality, accuracy), tool version, configuration and lock hash. glTF y up is applied at write (glTF requires it; the reader turns it back, 04a §2.2).

**Tests:** a written pack reads back in Python field by field; the class vote follows the rules on a hand-made point set (a tie goes to the obstacle class); reflectivity of a face with four returns is its class default; every LOD of two neighbouring tiles shares the border vertices of full detail; the C++ reader reads the pack (task 16.9).

## 18.8 Determinism
04b §10, D-256.

- [ ] Builds use a fixed thread count per third-party stage that depends on threading (none in milestone 1's provided path; checked once for Open3D's TSDF integration) and parallelism only across tiles.
- [ ] `avis-world build --threads N` and a test that builds the fixture world with 1 and 8 threads and compares every file's hash.

**Tests:** byte-identical packs for 1 and 8 threads; rebuilding from a clean output directory gives the same `manifest_hash`.

## 18.9 Synthetic test world
13 §6, 04b §11.

- [ ] `tests/test_synthetic_world.py` writes `tests/data/worlds/synthetic/` from **procedural geometry**, through the same writer as 18.7: a few leaf tiles in one anchor cell (near Karlsruhe, so the anchor frame is realistic) with a road, a kerb, a wall, a **bridge deck over a road** (for the `ground` rule under overpasses), a **hole** in the mesh (for `no_ground`), every face with a class and a reflectivity; two recorded actors (one crossing the road) and a stationary one; a `recorded_drive`-style route with timed poses and two spawns; all LODs.
- [ ] Capabilities: everything but `textures` in milestone 1; task 22 adds a small procedural texture per class and the `textures` capability (13 §6).
- [ ] The pack is small (well under 5 MB) and checked in, with a test that regenerating it gives the same bytes.

**Tests:** the pack validates in Python and C++ (16.9); regenerating it is byte-identical.

## 18.10 The first world, inspect tool, docs
04b §11, §12 (R1), 13 §5.

- [ ] Build the first world from `kitti360_provided` on `2013_05_28_drive_0000_sync`, frames 250–1450 (04 §2.3's example window), into the World's world root. Record the command, the time it took, the pack's size and `manifest_hash` in **As implemented**, and fill the hash into `data/runs/worlds/kitti360_0000.yaml` (task 15.11), then re-pin the example run with `avis_tests "[.generate_example_run]"`.
- [ ] `avis-pack-inspect` (13 §5, data-trace's second entry point) learns world asset packs: print the manifest and per-tile quality, verify every hash, export a tile and LOD to PLY or glTF, and count classes and `filled` faces.
- [ ] A visual check of the first world in the Workbench is part of task 21 (it needs the World to serve tiles); until then, the exported glTF tiles are checked in any glTF viewer.
- [ ] Update [04b](../design/04b-world-conversion.md) and [04](../design/04-scenario-and-dataset.md) wherever the implementation differs (the stationary-vs-recorded rule, the carving inputs, the adapter's move), [13 §5](../design/13-build-and-quality.md#5-python-tools) with the world builder's commands, and add rows to the [README](README.md) and an **As implemented** section here.

## Acceptance criteria
- `avis_world.geo` passes the golden vectors that `avis::geo` passes.
- data-trace packs KITTI-360 into a canonical recording with a rig, variable-size records and lidar channels, and its tiny fixture reads in C++.
- The plan step says what each stage will do before anything runs.
- `kitti360_provided` produces a world asset pack of welded TSDF tiles with classes, reflectivity, filled road holes, LODs, recorded and stationary actors, `recorded_drive` and a spawn, that the C++ reader reads.
- Builds are byte-identical regardless of thread count.
- The synthetic test world is checked in and regenerates byte for byte.

## Open points
- **Mercator lengths.** KITTI-360's frame is a spherical Mercator, whose metre is 1.0019 m of the ground east-west and 0.999 m north-south at 49°N. The adapter carries box sizes and rotations through the projection's Jacobian, so a box annotated 4 m east-west becomes 4.008 m. If KITTI-360's annotations and fused clouds are metric in its frame rather than following the projection, boxes are 0.2 % too long east-west. To be settled at test step T2 against the sweeps (lidar ranges are metric).
- **Geoid.** One undulation (47.7 m) for the whole area, good to about a metre, the same offset everywhere. A geoid model (EGM2008 through PROJ's grids) would replace it when exact heights matter (map import, fusing with other sources).
- **The IMU along the car.** KITTI-360 doesn't give the IMU's position relative to the rear axle; it's assumed above it. The vehicle origin of every pose and the rig's extrinsics move with it.
- **`data_poses` and `data_2d_raw`** aren't on the development machine: the provided-poses test is skipped, and the frames come from the synchronised OXTS. Both should be downloaded before 18.5.
- **TSDF library.** Open3D or VDBFusion (04b). Recommended: Open3D's `ScalableTSDFVolume` first (wheels for Windows and Python 3.14 to be checked), VDBFusion if Open3D's integration isn't deterministic or is too slow at 0.05 m.
- **Stationary vs recorded actors.** 04b §5 says moving objects become recorded actors and parked ones stationary, without the rule. Proposed: a box whose centre travels less than 0.5 m over its track is stationary; the threshold goes into the manifest.
- **Points for the first world.** `kitti360_provided` can integrate either KITTI-360's fused static points (`data_3d_semantics`) or the raw sweeps with provided poses. Proposed: the raw sweeps for the TSDF (they carry the observation rays for weights and carving) and the fused labelled points for the class votes.
- **Python 3.14 wheels.** Open3D and other numerical wheels may lag Python releases. If a needed wheel is missing for 3.14, the world builder pins the newest Python that has it, separately from data-trace; 13 §5 is updated.
