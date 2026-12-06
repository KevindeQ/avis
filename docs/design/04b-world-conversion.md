# 04b — World Conversion

> This document fixes the **offline conversion** of a street-level recording (cameras, lidar, IMU, GNSS) into a mesh world ([04a](04a-mesh-world.md)): the canonical recording and its adapters, the stages with their modes and fallbacks, trajectory, removal of what moves, surface reconstruction, appearance, fusion of several drives, repeatable builds, and how the pipeline is tested with KITTI-360 alone. Source: [`idea-world.md`](../idea-world.md) §1.2, §2, §3.1, §4, §5, §6.1, §8; decisions D-252 to D-268 ([99](99-decisions-and-open-questions.md)).

## Code placement

| Feature | Package | Location |
|---|---|---|
| Ingest: adapters, canonical recording, rig files (extends data-trace) | `data_trace` (Python) | `tools/data-trace/` |
| Conversion stages, plan step, world asset pack writer | `avis_world` (Python) | `tools/world-builder/src/avis_world/` |
| `avis::geo` Python twin | `avis_world.geo` | `tools/world-builder/src/avis_world/geo.py` |
| Pipeline configurations | YAML | `tools/world-builder/configurations/` |
| Tests (golden vectors, degraded variants, pack round trip) | pytest | `tools/world-builder/tests/` |
| C++ tests reading the tool's output tiles | Catch2 (`AVIS_TESTS`) | `tests/world_asset/` |

The tool is **Python-first** (D-263), `uv`-managed like data-trace ([13 §5](13-build-and-quality.md#5-python-tools)). Heavy numerics come from native libraries called from Python: Open3D or VDBFusion (TSDF fusion), GTSAM (pose graph), a KISS-ICP-like odometry, numpy, segmenters. **Dependency policy** (D-254): offline tools may use heavy dependencies through Python packages; run-time applications and libraries (World, Driver Host, Workbench, `avis::*`) stay lean, and a new dependency there needs an explicit decision.

## 1. Pipeline

```mermaid
flowchart LR
    raw[("Dataset<br/>cameras, lidar, GNSS/IMU")] --> ingest["1. Ingest<br/>adapter → canonical recording"]
    ingest --> sync["2. Time sync,<br/>calibration, deskew"]
    sync --> poses["3. Trajectory"]
    poses --> fuse["4. Removal of what moves"]
    fuse --> surface["5. Surface reconstruction"]
    surface --> appearance["6. Appearance, classes,<br/>reflectivity"]
    appearance --> package["7. Tiles, LODs,<br/>world asset pack"]
    package --> world["World"]
    package --> workbench["Workbench (through the World)"]
```

A dataset may **provide** the product of a stage (calibration, optimised poses, fused point clouds, labels, boxes). Each stage is configured to use, refine or ignore it (§2.4); nothing depends on a product being provided. KITTI-360 provides products for stages 2 to 4, so the first world can be built before the compute path exists; the compute path is still built and tested on KITTI-360's raw data (§11).

## 2. Ingest

### 2.1 What the pipeline must not assume
No fixed number or arrangement of sensors; no fixed camera models (pinhole with Brown–Conrady, Kannala–Brandt / equidistant fisheye, MEI, and room for more); no spinning-only lidar (spinning, solid-state, flash and pushbroom; rings, per-point time and intensity optional); no pre-fused GNSS/INS (raw IMU, raw GNSS, an INS solution, or any mix, each its own stream); no provided product; no synchronous frames (independent streams with their own timestamps); no particular geo frame or file layout. Products are declared **per recording**, not per dataset.

### 2.2 The canonical recording
Every source is converted once into one **canonical recording**, the only thing stages 2 to 7 see:

| Part | Content |
|---|---|
| **Rig** (`rig.yaml`) | Per sensor: id, kind (`camera`, `lidar`, `imu`, `gnss`, `ins`, `wheel_odometry`, …), model and intrinsics, extrinsics to the vehicle frame in Avis's convention ([04a §2.2](04a-mesh-world.md#22-one-axis-convention-for-every-frame)) with uncertainty if known, time source and latency, kind-specific properties (lidar beam layout, range compensation and intensity model, exposure mode, antenna lever arm). Replaces the KITTI-360-shaped `calibration.yaml` ([04 §4.8](04-scenario-and-dataset.md#48-rig-rigyaml)), which becomes one adapter's output. |
| **Streams** | One per sensor, in sequence-pack format ([04 §4](04-scenario-and-dataset.md#4-sequence-pack-format)), on one time base, with **variable-size records** for images and sweeps ([04 §4.2](04-scenario-and-dataset.md#42-pack-file-avs)). Lidar points carry optional per-point time offset, ring and intensity; images optional exposure and gain; poses a quality or covariance. |
| **Provided products** | Optional: poses (with quality), fused point clouds, labels, 3D boxes with tracks, a label taxonomy; each with its source and caveats |
| **Manifest** | Recording id, area, licence, epoch, which channels and products exist, the source's geo frame and its conversion, the adapter and its version |

Raw data stays lossless (A-14 for every sensor): reconstruction quality is capped by what's thrown away at ingest.

### 2.3 Adapters
An adapter converts one source format into a canonical recording, nothing else. data-trace has the right shape (a YAML definition maps source files through an `input_format` adapter into pack streams); the rig, products and manifest are added.

| Adapter | Reads | Notes |
|---|---|---|
| `kitti360` | The KITTI-360 directory layout | First adapter. Declares poses, fused clouds, labels and boxes as provided; converts OXTS into an `ins` stream; writes the rig; converts KITTI-360's Mercator pose frame to WGS84. Switch `products: none` declares nothing as provided and uses each stream's own timestamps. |
| `raw_files` | A directory of images, point files and CSV/NMEA logs with a rig file | For own loggers without a container |
| Own-recording adapter | The rig logger's container | **Chosen when the rig exists** (D-264); until then own data uses `raw_files` |

Adding a dataset means adding an adapter (and maybe a camera model), never changing a stage.

### 2.4 Stage modes
Every stage has a mode per configuration: `provided` (use the provided product; fail if absent), `refine` (start from it and improve it, reporting the change), `compute` (ignore it), `auto` (`provided` if it exists, else `compute`; the default). Each stage lists the channels it needs and its fallbacks, so a **plan step** prints what every stage will do and why before anything runs.

- The stages, in order: `time_sync`, `calibration`, `deskew`, `trajectory`, `dynamic_removal`, `actors`, `surface`, `semantics`, `reflectivity`, `textures`. The products behind `provided`: the rig's clocks and calibration (`rig.yaml`), `poses`, `boxes` (removal and actors), `fused_points` (surface), `labels` (semantics). `deskew` and `reflectivity` have no provided product (`compute` or `auto`); `textures` is a switch.
- A `compute` implementation that doesn't exist yet fails in the plan, naming the milestone that brings it. Only where nothing explicit asked for it (`auto`, or a parameter left out) does the plan step down to the next fallback of §2.5 instead and say so: a geometric ground/obstacle split without a segmenter, instantaneous sweeps without per-point time (or before the azimuth spread exists), no actors without boxes.
- A stage implementation is a class with `inputs`, `mode` and `run(context)` (`avis_world/stages/`), registered per stage and mode; later milestones add classes without changing the pipeline.

### 2.5 Fallbacks

| Missing | Fallback | Cost |
|---|---|---|
| Per-point lidar time | Spread time by azimuth (spinning), or treat the sweep as instantaneous | Up to the distance driven in one sweep of smearing |
| Lidar ring | Derive from the elevation angle and the nominal beam table | Only some filters need it |
| Raw IMU | The INS solution's accelerations and rates, or lidar-only odometry | Weaker odometry in degenerate scenes |
| GNSS | A private ENU frame outside the index, marked `unreferenced` | No place in the global store, no fusion, no map routes |
| Provided poses | Compute them (§4) | The compute path's quality |
| Labels | A segmenter; drivable surface from geometry (flat, low, near the trajectory) when none is available | Coarser classes |
| 3D boxes | Free-space carving for what moved; a segmenter for movable classes; actors from a detector and tracker, or none | Fewer actors; without a segmenter, parked objects stay and the tile is flagged |
| Cameras | Untextured mesh, coloured by class or intensity | No camera simulation for that world |
| Exposure and gain | Estimated per image during texturing | Visible seams |

## 3. Time synchronisation, calibration and deskew

- **Clocks**: every stream on one time base. The rig states each sensor's time source; the adapter applies known offsets; an optional `time_sync` stage estimates residual offsets (lidar–INS, camera–lidar) and reports them.
- **Deskew**: each lidar point is transformed with the pose at its own capture time; needs per-point times (or the fallback) and a continuous trajectory. Whether KITTI-360's `_sync` sweeps are already motion-compensated is checked at test step T2, and only sets the `deskew` mode (D-265).
- **Calibration** (D-266): provided or target-based calibration as input, plus an optional targetless `refine` stage (lidar–camera alignment, hand–eye for the IMU) that **reports** its correction and applies it only when configured. The target-based calibration tool waits for the rig.

## 4. Trajectory

The mesh is only as good as the poses: a 10 cm error doubles walls.

**Decision** (D-254): provided poses (`provided` or `refine`) where a source has them; otherwise the compute path; a visual SfM refinement only for camera poses before texturing. The result is a pack `pose` stream with a per-pose covariance or quality flag, so later stages can down-weight bad segments.

| Part | Choice |
|---|---|
| Lidar odometry | **KISS-ICP-like scan-to-map ICP**, no IMU needed; the INS solution is its initial guess |
| Loop-closure candidates | **GNSS proximity**: where the trajectory passes within a few metres of an earlier point, confirmed by ICP. Scan descriptors can be added for drives without GNSS. |
| Optimiser | **GTSAM**, through its Python wheels |
| Factors | ICP odometry between consecutive sweeps; GNSS positions weighted by reported accuracy; roll and pitch priors from the INS; loop closures with a robust kernel. Fusion (§9) adds inter-drive closures to the same graph. |

Reconstruction works in a working ENU frame per recording region, then cuts the result into leaf tiles and re-expresses each in its anchor frame ([04a §3.5](04a-mesh-world.md#35-tiles-and-borders)).

## 5. Removing what moves, and what could move

The static world contains only what stays. **Anything of a movable class is removed, whether or not it moved** (D-268). The **movable-class group** (configurable; default every vehicle class and people, [04a §5](04a-mesh-world.md#5-classes-ground-and-drivable)) decides. A point is removed if it's **transient** (free-space carving: seen through by later rays) **or** belongs to a movable class (boxes where the source provides them, otherwise a segmenter plus a detector).

- **With boxes**: a sweep point is tested against the movable boxes at the sweep's time (a dynamic box interpolated between its samples), a fused point against every box; boxes grow by a margin (0.2 m) on their sides and top, and their bottom is raised by a ground clearance (0.1 m) so the road around and under a car stays.
- **Free-space carving**: per voxel (0.1 m), a point is transient when at least 3 rays from at least 2 sweeps pass through its voxel, counting only later sweeps for a sweep point and every sweep for a fused point. A ray runs from 1 m off the sensor to short of its return by `max(0.3 m, 10 % of the range)`, so the surface it hit and the ground it grazes just before it aren't carved, and stops at 50 m. Carving runs per XY tile over the sweeps that reach it; its counts are integers, so the result doesn't depend on the tiling or the order.
  > **As implemented** (task 21.6): fused points of a ground class aren't carved. On KITTI-360 carving took 69–72 % of the fused road within 2 m of the trajectory. The fused cloud's road sits about 4 cm above the sweeps' (placed with the OXTS poses), and it was the higher points that went, seen through by rays that pass within a 10 cm voxel of the ground. What was left of the road reconstructed as specks with steep sides, which the vehicle's floor touched (21.6, cause 4) and the ground rule fell through (cause 3). A labelled road point doesn't move, and the boxes already keep the road under a car.
- Moving objects become **recorded actors** with their tracks; parked objects become **stationary actors** with one pose ([04a §7](04a-mesh-world.md#7-actors-routes-and-spawns)). A box object is a recorded actor when its centre gets at least 1 m from its first position over its track, otherwise a stationary actor. The conversion measures each actor's height offset to the ground below and flags offsets over 10 cm.
- Without boxes or a segmenter, parked objects stay in the mesh; the plan step warns and the tile is flagged.
- What a parked object covered was never recorded: road holes are filled (§6.3), kerbs and facade bases behind long rows may stay incomplete and flagged.

## 6. Surface reconstruction

### 6.1 Method
**TSDF fusion per tile, then marching cubes** (D-252), because it yields triangles that serve ground, contacts, lidar simulation and the Workbench with one representation, it carves free space for free, and it's tile-friendly. Screened Poisson is an option for areas with sparse lidar. Splats or radiance fields are never the base.

From provided fused points (milestone 1), which have no rays, the TSDF is built from **oriented points**: each point's normal is turned towards the nearest sensor position, which also gives its `r` and `θ`; the points are merged per voxel and each merged point writes `n · (c − p)` to the voxels within the truncation distance along its normal and 3 voxels beside it. The grid is the anchor frame's, so tiles of one anchor and voxel size share it, and every sum runs in a fixed order: a voxel seen by the same points has the same value in both tiles. Marching cubes (scikit-image's) runs per block over the voxels seen; vertices on the grid's edges are placed from the voxel values by the tool's own `f64` arithmetic. In some ambiguous cubes Lewiner's method adds a vertex inside the cube; that one keeps scikit-image's `float32` position within the block, which is the same in every tile, since blocks lie on the anchor's grid (found on the first world, 18.10).

> **As implemented** (task 21.6): the lateral reach was 1.5 voxels. With the road kept from carving (§5), the KITTI-360 road near the trajectory came out continuous but rough at 5 cm: 20–25 % of it steeper than the 30° slope limit, so an obstacle and no ground. With 3 voxels, 99.9 % of it is within the slope limit in a sample window (Taubin smoothing reached 91–95 %, a 0.08 m near voxel 99.5 %). Edges such as a kerb's round off within that reach: its side stays steeper than the limit, the flat on either side starts 0.2 m from it.

### 6.2 Adaptive voxels and settings
Each leaf tile has **one** voxel size, chosen by its distance from the nearest recorded trajectory of any drive fused into the cell:

| Band | Distance | Voxel |
|---|---|---|
| Near | up to 15 m | 0.05 m |
| Middle | 15 to 40 m | 0.08 m |
| Far | beyond 40 m | 0.16 m |

- **Seams between bands are zipped**: each side's border vertices are inserted into the other side's border edges, so no T-junctions open; with locked borders this holds at every LOD.
- Starting values, tuned on the first world and recorded in the manifest: truncation 3 voxels; weights 1/r² and cos θ; a face kept only if seen in at least 2 sweeps (a sweep sees a face when it has a kept return within about one truncation distance of it); carving needs at least 3 rays from at least 2 sweeps; a tile is reconstructed from the points within 5 m of it (a parked car's length, so a hole under a car across a border is filled alike on both sides).
  > **As implemented** (task 21.6): pieces of the mesh smaller than 0.1 m², with faces joined through shared vertices, are dropped before holes are filled and the mesh is cut, so a piece is measured over the whole overlap. With the road kept from carving (§5), road-labelled fused points a few centimetres to 0.25 m above the road became specks that float over it. Their undersides face down, so they count as obstacles, and 98 % of the vehicle's contacts on the system tests' drive were with specks under 0.02 m², none over 0.1 m². On KITTI-360 the limit drops 4.8 M of 68 M triangles, mostly specks in vegetation and around buildings.
- **Simplification**: quadric error, keeping border vertices, class boundaries and sharp edges (dihedral above 30°, which keeps kerbs); LOD budgets start at about 25 %, 6 % and 2 % of the full-detail triangles for levels 19, 18 and 17.
- **Relaxing the kept features** (found on the first world, 18.10): at 5 cm, marching cubes' noise makes most edges sharp, `unknown` faces interleave with classed ones and vegetation leaves ragged boundaries, so nearly every vertex is a feature corner. When a pass collapses less than 0.2 % of a cell's triangles, the next passes keep fewer features: sharp edges and filled outlines go first (the quadrics still keep a real crease), then classes are kept apart only between ground, obstacles and `unknown`, then only the mesh's boundaries are kept, and last only the cell's border, with boundary quadrics holding the outlines. The border vertices are kept at every stage, so LODs still meet. The stage each cell reached is in the manifest's statistics.

### 6.3 What "solid" means per use
- **Lidar**: consistent normals and no doubled walls; a closed surface isn't required.
- **Ground and contacts**: a continuous ground surface with correct flags: no holes, no steps at tile borders, no spikes from leftovers; kerbs stay kerbs. Holes in the road, including the patches under removed parked cars, are filled with a **Delaunay triangulation** of the hole's border on a plane or low-order surface fitted to the surrounding ground; the fill takes the surrounding class and is flagged `filled` (D-253). A hole is a closed border loop that winds clockwise seen from above, of at most 50 m², whose surrounding faces are mostly within the slope limit and fit a plane within it (RMS under 0.1 m); the fill is a constrained Delaunay triangulation of the loop's own vertices, so it meets the mesh around it without T-junctions.
- **Cameras**: small holes in facades and objects (up to `small_hole_area`, default 1 m², recorded in the manifest) are filled with Poisson patches coloured from the neighbouring texture and flagged `filled`; larger gaps stay open for the backdrop ([04a §8](04a-mesh-world.md#8-appearance), D-271).

## 7. Tiling

Mesh tiles are the quadtree's level-20 leaf tiles, grouped by level-16 anchor cells. Each tile is reconstructed with an overlap margin and cut along its straight border edges ([04a §3.5](04a-mesh-world.md#35-tiles-and-borders), D-251), so neighbours match without cracks. Tiles make reconstruction parallel and re-runnable per area. The 25.6 m grid of the sequence pack's point and ground tiles concerns conversion inputs only and stays as it is.

## 8. Appearance, labels and reflectivity

### 8.1 Textures
View selection per face, seam levelling and exposure compensation (the mvs-texturing approach), from the drive chosen for the tile ([04a §8](04a-mesh-world.md#8-appearance)). **Privacy**: faces and licence plates in own recordings are blurred **before** texturing, since textures are copied into many tiles and LODs.

**Output** (D-304): each texture is written as KTX2 with BC7 sRGB blocks and a full mip chain, without supercompression, referenced from the tiles through `AVIS_texture_ktx2` ([04a §6.2](04a-mesh-world.md#62-index-and-manifest)). Mips are downsampled before encoding; the BC7 encoder (a Python binding to a BC7 encoder such as bc7enc_rdo) runs with fixed settings and one thread per texture, so the bytes repeat (§10).

### 8.2 Classes on faces
Each face takes a **majority vote** of the labelled points within one voxel of it, weighted like the TSDF. *(Task 21.6: a face with no labelled point within one voxel, where the mesh reaches past its points, takes the vote within 4 voxels: the TSDF's lateral reach and one more.)* A face with no votes, or whose winner has less than 50 % of them, is `unknown`; ties go by a fixed priority with obstacle classes first, so a doubtful face never becomes ground by accident. An `unknown` face uses the geometric fallback: ground if it's flat, low and near the trajectory, otherwise an obstacle (D-253). Labels come from the source (mapped onto Avis's table by the adapter) or from a segmenter.

As implemented (task 18.7): movable classes don't vote. A face the fallback calls ground keeps `unknown`, which the World reads as ground when it's flat ([04a §6.3](04a-mesh-world.md#63-tile-payloads)). A flat face it calls an obstacle becomes `other_static_object`, since a flat `unknown` face would read as ground. Without any labels, fallback ground becomes `road`, the drivable surface of §2.5. Filled faces take their neighbours' class.

### 8.3 Reflectivity
Recorded intensity is modelled as `gain(ring) × ρ × cos θ / r^p` (D-255): ρ the face's reflectivity (0 to 1), θ the incidence angle, r the range, p the range exponent (2 for a raw sensor, 0 for one that compensates range). The rig states per lidar type whether intensity is range-compensated, the exponent and optional per-ring gains; a `refine` step can estimate the gains where beams overlap. Every return is corrected with the model, and a face's reflectivity is the **median** of its corrected returns once it has at least 5; faces with fewer take their class's default. The rig's lidar properties give the model as `range_exponent` (left out: 0 for intensities that are reflectance) and optional `ring_gains`. The ray-traced lidar applies the same model with its own parameters ([05 §8.1](05-world.md#81-raycast_mesh-lidar)), so both directions match.

## 9. Fusing several drives

When several drives cover the same street, they're **fused per anchor cell** (D-259):

| Step | How |
|---|---|
| Cross-drive registration | Scan registration where drives overlap adds inter-drive loop closures; one joint optimisation over all drives touching the cell moves them into agreement, GNSS keeps the result anchored, and the residual per drive is reported per cell |
| Fusion | One TSDF per cell integrates the static points of every registered drive; free-space carving works across drives |
| Change | Where drives disagree persistently, the **most recent drive wins**: older surfaces it carves through go, new ones it sees stay; such faces get the `changed` flag |
| Per drive | Recorded and stationary actors, routes, spawns, sun position and recorded frames stay per drive; a fused world takes them from its **main drive** |

Every fusion of a cell produces a new immutable **cell version** ([04a §6.4](04a-mesh-world.md#64-versions)). With KITTI-360 alone, passes of one sequence over the same street serve as separate drives.

## 10. Determinism and repeatable builds

The conversion is **deterministic regardless of thread count** wherever Avis controls it (D-256): parallelism only across tiles; within a tile, sweeps are integrated in a fixed order (by timestamp) on one thread; reductions and sorting use fixed orders. Third-party stages whose results depend on threading (odometry, pose-graph optimisation) run single-threaded or with a fixed thread count, and each is checked once for determinism. Library versions are pinned by the `uv` lock file; the manifest records the tool version, the configuration and the lock file's hash. Rebuilding a world on any machine gives the same bytes.

As implemented (task 18.8): `avis-world build --threads N` runs each tile's surface, class vote and reflectivity, each LOD cell of a level and each tile file as an independent job on `N` worker processes, with results taken in the jobs' order; the rest runs in one process. Native libraries (OpenBLAS, OpenMP) are held to one thread. The worker count isn't recorded, since the pack doesn't depend on it; a test checks 1 and 8 workers give the same bytes.

## 11. Configuration and testing with KITTI-360 alone

A **pipeline configuration** names the adapter's output (the canonical recording `dt ingest` wrote: `pack`, or `packs` plus `sequence`, relative to the configuration), the rig mapping (the rig's sensors the stages use: `lidars`, `ins`, `cameras`; by default every packed lidar and camera and the first INS) and a mode plus parameters per stage; stages left out are `auto`. An optional `world` section gives the pack's `name` and `licence` (and an `id`, which must be the output directory's name). The adapter's switches (`products: none`, a frame window) belong to the ingest configuration (04 §5); the `adapter` named here is only compared with the recording's, since no stage depends on it.

```yaml
# configurations/kitti360_provided.yaml: the first world
avis_pipeline: 1
source:   { adapter: kitti360, packs: D:/Data/avis/packs, sequence: 2013_05_28_drive_0000_sync }
rig:      { lidars: [velodyne], ins: oxts }
stages:
  time_sync:   { mode: provided }
  calibration: { mode: provided }
  deskew:      { mode: compute, point_time: instantaneous }   # until T2 settles D-265
  trajectory:  { mode: provided }
  dynamic_removal: { mode: auto, methods: [boxes, free_space], movable_classes: default }
  actors:      { mode: auto }
  surface:     { method: tsdf, voxel: { near: 0.05m, middle: 0.08m, far: 0.16m } }
  appearance:  { textures: false, semantics: provided }      # textures: true from milestone 2
```

```yaml
# configurations/kitti360_raw.yaml: KITTI-360 as an own recording (ingested with products: none, frames 0 to 999)
avis_pipeline: 1
source:   { adapter: kitti360, packs: <packs>, sequence: 2013_05_28_drive_0000_sync_raw }
references: { poses: data_poses, clouds: data_3d_semantics, boxes: data_3d_bboxes }
stages:
  time_sync:   { mode: compute }
  calibration: { mode: provided }
  deskew:      { mode: compute, point_time: azimuth }   # time_offset | azimuth | instantaneous
  trajectory:  { mode: compute, method: icp_gnss_loop_closure, initial_guess: ins }
  dynamic_removal: { mode: compute, methods: [free_space, segmenter], movable_classes: default }
  surface:     { method: tsdf, voxel: { near: 0.05m, middle: 0.08m, far: 0.16m } }
  appearance:  { textures: true, semantics: compute }
```

**Testing** (D-267):
- **The raw configuration** is a standing test in milestone 3, run in steps that replace one provided product at a time, so a problem points at one stage. KITTI-360's products are kept aside as **references** shown next to the results in the Workbench:

| Step | Computed | What to look at |
|---|---|---|
| T0 | Nothing (the first world) | The baseline |
| T1 | Trajectory | Computed vs. optimised poses as two trails; doubled walls |
| T2 | + deskew and the static map from raw sweeps | Mesh vs. the fused reference cloud; smearing; deskew on vs. off |
| T3 | + removal without boxes | Ghosts left; parked objects gone and present as stationary actors |
| T4 | + classes | Per-face classes vs. reference labels; drivable faces |
| T5 | + textures and camera time sync | Seams and misalignment |

  The tool prints a few numbers per step (trajectory difference over distance, point-to-mesh distance, label agreement per class) only to point at where to look; there's no score to pass.
- **Degraded variants** in the tool's automated tests on a short KITTI-360 window (about 100 sweeps): dropped per-point time and rings, fewer cameras, one lidar, 32 or 16 rings, noisy GNSS, no boxes or labels. Each must still produce a world, and the plan step must name the fallbacks it used, so every fallback has a test.
- **Recordings from Avis itself** once recording at the World–host boundary exists (deferred).
- **The synthetic test world** for the run-time tests is written by this tool's tests from procedural geometry ([13 §6](13-build-and-quality.md#6-testing-strategy)), so the World is tested without a dataset.
- **Shared parts** are kept in step with the run-time side by the `avis::geo` golden vectors and by C++ tests that read the tool's output tiles.

**Downloads needed**, for a training sequence ([04 §3.1](04-scenario-and-dataset.md#31-what-is-used)): milestone 1 needs `data_poses` (the trajectory), `data_poses_oxts` (geo-reference and the `ins` stream), `calibration` (the rig), `data_3d_raw` Velodyne sweeps (free-space carving, the lidar check of R2, the compute path), `data_3d_semantics` (fused labelled points) and `data_3d_bboxes` (removal and actors); milestone 2 adds `data_2d_raw` (textures, camera checks); `sick_points` only if multi-lidar fusion is in scope.

## 12. Stages of work

| Stage | Delivers | Milestone ([00 §3](00-overview.md#3-scope-of-iteration-2)) |
|---|---|---|
| R0 | `avis::geo` and its Python twin with golden vectors; canonical recording; variable-size pack records; per-point lidar time and ring; the `kitti360` adapter; stage modes and the plan step | 1 |
| R1 | The first world from `kitti360_provided`: geo-referenced TSDF tiles with classes and a drivable surface, a world asset pack; the Workbench shows the mesh | 1 |
| R2 | The ray-traced lidar model, checked against recorded sweeps ([05 §8.5](05-world.md#85-sensor-checks)) | 1 |
| R3 | `ground` and contacts against the triangles | 1 |
| R4 | Textured mesh; the rasterised camera model, checked against recorded images | 2 |
| R5 | The compute path for every stage, on KITTI-360's raw data (T1 to T5) and the degraded variants | 3 |
| R6 | Dynamic actors from removed objects, from R5's detector and tracker | 4 |
| R7 | Fusing several drives per anchor cell | 5 |
