# The Avis world: from a street-level dataset to a geo-referenced triangle mesh

| | |
|---|---|
| Status | **Proposal, decisions made**: every option in this document is decided (§7.3, and [main doc §14](idea-driver-elaborated.md#14-decisions) for the run-time side). It changes nothing in `docs/design/` or `docs/tasks/`; the design documents are written from it ([main doc §13](idea-driver-elaborated.md#13-migration-path)). |
| Goal | Take a dataset with camera images, lidar, IMU and GNSS, and convert it into a **geo-referenced 3D world made of triangles**. That mesh is the world the driving models travel through: they drive on it, their sensors sense it, and the Workbench shows it. |
| Read with | [`idea-driver-elaborated.md`](idea-driver-elaborated.md) (how a run uses the world), [`idea-driver-world-api.md`](idea-driver-world-api.md), [04](design/04-scenario-and-dataset.md), [05](design/05-driver.md), [09](design/09-rhi.md), [11](design/11-renderer.md) |

This is the central idea of the proposal set: **a recording goes in, a triangle-mesh world comes out, and models drive in that world.** The split proposal ([`idea-driver-elaborated.md`](idea-driver-elaborated.md)) describes the run-time side: the World application that holds the mesh, and the Driver Hosts whose models move through it. This document describes the world itself and how it's made. It defines what the world is (§1.1), lays out the conversion pipeline with options per stage (§2 to §5), including the reference frames and the global index every part of Avis shares (§3), describes how the run-time applications use the mesh (§6), lists what costs little now and a lot later, with every decision taken (§7), and ends with a staged roadmap (§8).

The short version: the world is a set of **geo-referenced triangle-mesh tiles** with per-face attributes (semantic class, reflectivity, texture), built offline from the recording. Everything at run time uses that one representation: the ground a vehicle drives on and the contacts it makes (plain geometry on the triangles, no physics engine), every sensor model (rays cast against the triangles for lidar, the textured triangles rasterised for cameras, and the same rays for radar if a radar kind is added later), and the Workbench's view. Point clouds, ground grids and annotation boxes are **inputs** to the conversion, not world content. The conversion is **dataset-independent and configurable** (§2): KITTI-360 is the first source it's configured for, not the template it's built around, and own recordings are a second configuration of the same pipeline. The recording's moving objects become actors that move on the mesh, and its images and sweeps are kept to check the sensor models against (§6.5).

---

## 1. The world and the pipeline

### 1.1 The world: a geo-referenced triangle mesh

| Part | What it is | Made from |
|---|---|---|
| **Static mesh tiles** | Triangles per quadtree leaf tile (about 25 m, §3.3), with LODs, cut at tile borders so neighbours match without cracks | Lidar (and optionally images) after removing what moves and what could move, such as parked cars (§4.1) |
| **Per-face attributes** | Semantic class (road, sidewalk, building, vegetation, pole, …), lidar reflectivity; texture coordinates into colour textures | Semantic labels, recorded intensities, camera images (§5) |
| **Ground and drivable surface** | Two flags per class. **Ground**: every surface a wheel can stand on (road, parking, sidewalk, terrain, kerb tops); a face counts only if its slope is below a limit, so kerb sides and walls never do. **Drivable**: where a car should be (road and parking), a subset of ground. Everything that isn't ground is an obstacle | Semantics on the mesh |
| **Geo-reference** | Global placement through a quadtree index; each tile stored in the ENU frame of its anchor cell; one ENU run frame per run (§3.2 to §3.4). Vertices are `f32` offsets from `f64` tile origins | Poses and GNSS (§3.1) |
| **Actors** | Everything of a movable class, never part of the static mesh (§4.1): the recording's moving objects with a track over time, its **parked** vehicles and bicycles as stationary actors, and later scripted ones. A box (later a mesh) per actor, placed on the mesh | Annotated boxes or detections (§4.1) |
| **Routes and spawns** | Polylines on the drivable surface, for example the recorded drive | Poses (§3) |
| **Provenance** | Which recordings, which pipeline version and parameters, per-tile quality (coverage, pose quality, absolute accuracy) | The pipeline |

What travelling *through* the world means at run time ([main doc §7](idea-driver-elaborated.md#7-vehicles-poses-and-the-dataset), [§8](idea-driver-elaborated.md#8-things-the-world-must-offer-besides-sensors)):
- **Ground**: the height and normal under a wheel or a vehicle is a ray cast downwards onto the ground faces, drivable or not, so a wheel on a sidewalk still stands on something; the answer says whether the face is drivable. Bridges and overpasses work, because the mesh isn't 2.5D.
- **Contacts**: a vehicle's contact mesh against nearby obstacle faces and against other actors, as plain geometry ([main doc §8.1](idea-driver-elaborated.md#81-contacts)).
- **Leaving the world**: where the mesh ends (the edge of what was recorded), the ground query reports "no ground" and the Workbench shows the boundary. The mesh only covers what the recording saw (§1.3).
- **Coordinates**: vehicle poses are `f64` in the run frame, and geometry is `f32` in the same frame (§3.5). Any WGS84 position converts to the world frame and back, so a model can be given GNSS coordinates, and a route can come from a map.

### 1.2 The pipeline at a glance

```mermaid
flowchart LR
    raw[("Dataset<br/>cameras, lidar, GNSS/IMU")] --> ingest["1. Ingest<br/>adapter → canonical recording"]
    ingest --> sync["2. Time sync,<br/>calibration, deskew"]
    sync --> poses["3. Trajectory<br/>GNSS/INS + lidar odometry<br/>+ loop closure"]
    poses --> fuse["4. Static map fusion<br/>remove dynamic objects"]
    fuse --> surface["5. Surface reconstruction<br/>solid mesh per tile"]
    surface --> appearance["6. Appearance & materials<br/>textures, semantics,<br/>reflectivity"]
    appearance --> package["7. Geo-referenced mesh tiles,<br/>LOD, world asset pack"]
    package --> world["World: models travel on it,<br/>sensors sense it"]
    package --> workbench["Workbench: renders<br/>the world mesh"]
    ingest -. "recorded frames at recorded poses" .-> check["Sensor check:<br/>synthetic and recorded,<br/>side by side"]
    world -.-> check
```

Stages 1 to 7 are **offline tools**; per [`idea.md`](idea.md), tools are Python ([13 §5](design/13-build-and-quality.md#5-python-tools)), with heavy numerics in native libraries called from Python. The reconstruction tool is **Python-first** too, next to `tools/data-trace`: Open3D or VDBFusion for TSDF fusion, a pose-graph library, numpy, all kept out of Avis's C++ build by the dependency policy (§7.3 row 4). The few parts that must match the run-time side are written twice and kept in step by tests: frames, datum and cell ids by the shared golden test vectors of `avis::geo` and its Python twin (§3.4), and the world asset pack by C++ tests that read the tool's output tiles. The consumers on the right are the run-time applications; both read the same world asset pack.

A dataset may already **provide** the product of a stage (calibration, optimised poses, fused point clouds, labels, object boxes). Each stage is then configured to use the provided product, refine it, or ignore it and compute its own (§2.4). Nothing in the pipeline depends on a product being provided. KITTI-360 provides products for stages 2 to 4, which makes it a quick first source: stages 5 to 7, and with them the first world, can be built before the compute path of stages 2 to 4 exists. The compute path is still built, and it can be developed and tested on KITTI-360's raw data too (§2.9).

### 1.3 Feasibility with KITTI-360

KITTI-360 is the only dataset available today, so it's the first source to check. It's a feasibility check of one source, not a description of what the pipeline expects. Yes: a geo-referenced mesh of the driven streets can be built from KITTI-360. It's good near the road and degrades with height and with distance from the road.

| Ingredient | What KITTI-360 provides | Consequence |
|---|---|---|
| Poses | Optimised, locally consistent vehicle poses (`poses.txt`, [05 §3.2](design/05-driver.md#32-ego-estimate)) | No odometry to write. This is the hardest stage of §3, already done. |
| Geo-reference | OXTS lat/lon/alt per frame; the pose frame is a Mercator projection with a scale fixed at the sequence's first latitude. The devkit converts between OXTS and poses. | The mesh can be tied to WGS84 by inverting that projection. Absolute accuracy is the GNSS/INS solution's (decimetre-level at best, worse under trees), but the mesh is internally consistent at the pose quality, because absolute error is a near-rigid offset per area. |
| Geometry | HDL-64E sweeps, the SICK pushbroom lidar (good facade coverage to the side), and fused static point clouds with semantic and instance labels | TSDF or Poisson input ready. The packer already merges the fused points into 2 cm voxels and tiles ([04 §4.6](design/04-scenario-and-dataset.md#46-point-cloud-tiles-avt-avp)). |
| Dynamic objects | 3D boxes and instance labels (train sequences, [04 §4.3](design/04-scenario-and-dataset.md#43-box-file-avb)) | Moving and parked objects can be removed cleanly, and kept as actors and stationary actors. |
| Appearance | 2 rectified perspective cameras (1408 × 376) + 2 fisheyes | Textures are possible, but low resolution, with auto exposure and baked sunlight. |

**Limits to expect:**
- **Coverage is street-only.** Only what's visible from the road exists: facade fronts, road, curbs, poles, vegetation edges. Roofs, back sides and anything behind the first surface are missing. That's fine for sensors at street level, which see the same surfaces.
- **Vertical reach is limited.** The HDL-64E looks mostly downward (about +2° to −25°), so upper facades rely on the SICK and on distance. Expect holes above a few storeys.
- **Only along the routes.** About 74 km of suburban Karlsruhe (from the KITTI-360 paper). Leaving the recorded roads leaves the mesh.
- **Test sequences lack** boxes and semantics (D-51): there, dynamic-object removal falls back to free-space carving.
- **Licence**: the mesh is a derived work under CC BY-NC-SA 3.0 (D-09).

So it gives a world that vehicles can **drive through along the recorded routes**: good for **ground, contacts and lidar simulation**, and for **camera simulation** at "recognisable, not photoreal" quality. Stages R1 to R4 of §8 are exactly this.

---

## 2. Ingest: dataset-independent and configurable

### 2.1 Principles: what the pipeline must not assume

The pipeline should work for any street-level recording with cameras, lidar, IMU and GNSS. KITTI-360 has a particular shape, and each of its particulars is something **not** to build in:

| KITTI-360 has | Don't assume | Instead |
|---|---|---|
| Two perspective cameras, two fisheyes, one spinning lidar, one pushbroom lidar | A fixed number or arrangement of sensors | Any number of sensors of each kind, listed in the rig (§2.2) |
| Rectified pinhole and MEI fisheye models | A fixed set of camera models | An extensible model list: pinhole with Brown–Conrady distortion, Kannala–Brandt / equidistant fisheye, MEI, and room for more |
| A Velodyne HDL-64E (64 rings, 10 Hz, spinning) | Spinning, ring-based lidar | Spinning, solid-state, flash and pushbroom lidars; rings, per-point time and intensity optional (§2.5) |
| An OXTS unit: a fused GNSS/INS solution per frame | That IMU and GNSS arrive pre-fused | Raw IMU, raw GNSS (single, RTK, PPP), a fused INS solution, or any mix; each is its own stream |
| Optimised poses, fused point clouds, semantic labels, 3D boxes | That any product is provided | Each product is optional, and each stage can compute it (§2.4) |
| A frame-indexed timeline (`frames.avs`) with sensors a few ms apart | Synchronous frames | Independent streams with their own timestamps and rates; one common time base (§2.6) |
| A Mercator-scaled local pose frame | A particular geo frame | Any frame the source uses, with its conversion to WGS84; Avis's own frames are fixed by the standard (§3.2) |
| Camera-frame axis conventions in calibration files | Any source convention | Adapters convert to Avis's one convention (§3.5) at ingest, including camera optical frames and vendor lidar frames |
| Train/test splits that differ in annotations | That a dataset is homogeneous | Products are declared per recording (sequence), not per dataset |
| PNG images on disk | A file layout or encoding | Adapters read the source as it is (files, rosbag2/MCAP, a logger's own format) |

### 2.2 The canonical recording

Every source is converted, once, into one **canonical recording** that the rest of the pipeline reads. It's the only thing stages 2 to 7 see.

| Part | Content |
|---|---|
| **Rig** (`rig.yaml`) | Per sensor: id, kind (`camera`, `lidar`, `imu`, `gnss`, `ins`, `wheel_odometry`, …), model and intrinsics, extrinsics to the vehicle frame in Avis's convention (§3.5, with uncertainty if known), time source and expected latency, kind-specific properties (lidar beam layout if known, camera exposure mode, GNSS antenna lever arm). Replaces the KITTI-360-shaped `calibration.yaml` ([04 §4.8](design/04-scenario-and-dataset.md#48-calibration-calibrationyaml)), which becomes one adapter's output. |
| **Streams** | One per sensor, in pack format ([04 §4](design/04-scenario-and-dataset.md#4-sequence-pack-format)), with timestamps on the common time base. Images and sweeps need variable-size records (open in [04 §4.2](design/04-scenario-and-dataset.md#42-pack-file-avs)): an offset index plus blob pages, or one blob file per stream with a fixed-size index stream. Lidar points carry optional per-point time offset, ring and intensity; images optional exposure and gain. |
| **Provided products** | Optional streams and files a dataset brings: poses (with quality if known), fused point clouds, per-point or per-pixel labels, 3D boxes with tracks, a label taxonomy. Each declared with its source and any known caveats. |
| **Manifest** | Recording id, area, licence, which optional channels and products exist (the generalisation of today's capabilities, D-51), the source's geo frame and its conversion, and the adapter and version that produced it. |

Raw data stays lossless (today's rule for PNGs, A-14, for every sensor): reconstruction quality is capped by what's thrown away at ingest.

### 2.3 Adapters

An adapter converts one source format into a canonical recording, and nothing else: no reconstruction, no filtering beyond what the format needs. `tools/data-trace` already has the right shape: a YAML definition maps source files through an `input_format` adapter and a `type_declaration` into pack streams (`resources/kitti_360.yaml`). The proposal keeps that and adds the rig, provided products and manifest to what an adapter produces.

| Adapter | Reads | Notes |
|---|---|---|
| `kitti360` | The KITTI-360 directory layout | First adapter. Declares poses, fused clouds, labels and boxes as provided products; converts OXTS into an `ins` stream; writes the rig from KITTI-360's calibration files |
| Own-recording adapter | The container the rig's logger writes | **Chosen when the rig exists**, not before: MCAP (which also covers ROS 2 bags, since rosbag2 stores MCAP by default from ROS 2 Iron), older rosbag2, or the logger's own format. Whichever it is, topics or channels map to sensors through a small per-rig mapping file |
| `raw_files` | A directory of images, point files and CSV/NMEA logs with a rig file | For own loggers without a container format |

Adding a dataset means adding an adapter (and maybe a camera model), never changing a stage.

### 2.4 Stages: use, refine or compute

Every stage of §1.2 has a **mode**, chosen per configuration:

| Mode | Meaning |
|---|---|
| `provided` | Use the product the recording provides. Fails if it doesn't exist. |
| `refine` | Start from the provided product and improve it (for example re-optimise poses with loop closures), reporting the change |
| `compute` | Ignore any provided product and compute from raw data |
| `auto` | `provided` if it exists, else `compute` (the default) |

Each stage also lists the **channels it needs** and the **fallbacks** it has when a channel is missing, so a configuration can be checked before anything runs (a "plan" step prints what each stage will do and why).

### 2.5 What happens when something is missing

| Missing | Fallback | Cost |
|---|---|---|
| Per-point lidar time | Assume a constant sweep rate and spread time by azimuth (spinning lidars), or treat the sweep as instantaneous | Smearing of up to the distance driven in one sweep (about 1 m at 36 km/h and 10 Hz) where the assumption is wrong |
| Lidar ring | Derive from elevation angle when the beam layout is known; otherwise unused | Only some filters need it |
| Raw IMU | Use the INS solution's accelerations and rates, or lidar-only odometry | Weaker odometry in degenerate scenes |
| GNSS | Build the world in a private ENU frame outside the global index; mark it `unreferenced` | No place in the global store, no merging with other drives, no map routes; a world still works on its own |
| Provided poses | Compute them (§3) | The compute path's quality |
| Labels | Run a segmenter (§5); drivable surface from geometry (flat, low, near the trajectory) when no segmenter is available | Coarser classes |
| 3D boxes | Free-space carving for what moved; a segmenter for movable classes, so parked objects still leave the static mesh (§4.1); actors from a detector and tracker, or no actors | Fewer or no actors. Without a segmenter either, parked objects stay in the mesh and the tile is flagged |
| Cameras | Untextured mesh, coloured by class or intensity | No camera simulation for that world |
| Exposure and gain | Estimate per image during texturing | Visible seams between images |

### 2.6 Time synchronisation and deskew

- **Clock alignment**: every stream must be on one time base. The rig states each sensor's time source; the adapter applies known offsets; an optional stage estimates residual offsets (lidar–IMU and camera–lidar alignment) and reports them. Own rigs should use hardware sync (PTP, PPS from the GNSS receiver) where they can; KITTI-360 has per-sensor timestamps a few ms apart ([04 §4.2a](design/04-scenario-and-dataset.md#42a-reference-timeline-framesavs)).
- **Deskew**: each lidar point is transformed with the vehicle pose at its own capture time. That needs per-point times (or the fallback of §2.5) and a continuous trajectory (§3).

### 2.7 Calibration

| Option | When |
|---|---|
| Provided by the source | Public datasets (KITTI-360), or an own rig that was calibrated before the drive |
| Target-based calibration (checkerboards, AprilTags) | Own rig, done once per mounting; its own small tool producing a `rig.yaml` |
| Targetless refinement (lidar–camera edge or mutual-information alignment, hand–eye for the IMU) | Fixing small drifts, per recording |

**Decision:** provided or target-based calibration as input, plus an optional targetless refinement stage (mode `refine`) that **reports** its correction and applies it only when the configuration says so. In this iteration KITTI-360's calibration is provided; the `refine` stage is tested on KITTI-360's raw data as part of the compute path (milestone 3, R5). The target-based calibration tool waits for the rig, like the own-recording adapter (§7.3 row 14).

### 2.8 Pipeline configuration, and testing it with only KITTI-360

A **pipeline configuration** names the adapter, the rig mapping and a mode plus parameters per stage. Two configurations of the same pipeline:

```yaml
# kitti360_provided.yaml: quickest first world
source:   { adapter: kitti360, root: D:/data/KITTI-360, sequence: 2013_05_28_drive_0000_sync }
stages:
  time_sync:   { mode: provided }
  calibration: { mode: provided }
  trajectory:  { mode: provided }                  # KITTI-360's optimised poses
  dynamic_removal: { mode: auto, methods: [boxes, free_space] }
  surface:     { method: tsdf, voxel: { near: 0.05m, middle: 0.08m, far: 0.16m } }   # bands of §4.2
  appearance:  { textures: true, semantics: provided }
  # frames and tiling follow the standard (§3.4); the adapter converts KITTI-360's Mercator frame
```

```yaml
# own_rig.yaml: an own recording, nothing provided
source:   { adapter: mcap, file: D:/rec/2027-03-14_route3.mcap, mapping: rigs/car1_topics.yaml }   # example: the adapter is chosen when the rig exists (§2.3)
rig:      rigs/car1.yaml
stages:
  time_sync:   { mode: compute }
  calibration: { mode: refine }
  trajectory:  { mode: compute, method: icp_gnss_loop_closure }   # §3.1
  dynamic_removal: { mode: compute, methods: [segmenter, free_space] }
  surface:     { method: tsdf, voxel: { near: 0.05m, middle: 0.08m, far: 0.16m } }   # bands of §4.2
  appearance:  { textures: true, semantics: compute, privacy_blur: true }
```

With only KITTI-360 at hand, the risk is that the compute path and every fallback stay untested and KITTI-360's shape creeps in unnoticed. Three ways to prevent that without own data:

1. **KITTI-360 as an own recording.** A third configuration that sets every stage to `compute` and declares no provided products: raw sweeps, the OXTS stream as `ins`, images. The pipeline must then produce poses, clouds and labels itself, and the provided products become something to **look at side by side** with the computed ones in the Workbench. This is how the own-recording path gets built now; §2.9 makes it concrete.
2. **Degraded variants.** Configuration switches that hide channels to exercise the fallbacks of §2.5: drop per-point time and rings, drop the fisheyes or all cameras, use one lidar only, subsample the lidar to 32 or 16 rings, add noise or dropouts to GNSS, cut boxes and labels. Each variant should still produce a world, and the plan step should say which fallbacks it used.
3. **Recordings from Avis itself, later.** Once runs can be recorded at the World–host boundary ([main doc §10.2](idea-driver-elaborated.md#102-determinism-and-recording), deferred), a drive through a world could be recorded with a **different rig** (another lidar pattern, other camera models, raw IMU and GNSS with noise) and fed back through an `avis_recording` adapter: a rig that looks nothing like KITTI-360's, before any own car exists. Not available in this iteration, because recording is deferred.

**Decision:** build the first world with `kitti360_provided`; keep (1) as a standing configuration, run in steps T1 to T5 during milestone 3 (§2.9); run (2) in the tool's automated tests on a short KITTI-360 window (for example 100 sweeps), where each variant must still produce a world and the plan step must name the fallbacks it used, so every fallback has at least one test that uses it; (3) follows once recording exists. The short window can't show drift over long distances; that stays the job of (1).

### 2.9 Testing the full pipeline on raw KITTI-360 data

The goal: run **every stage in `compute` mode** on KITTI-360's raw sensor data, as if it were an own recording, and keep KITTI-360's own products aside as **references** to look at next to the results. This builds and tests the own-recording path before an own recording exists.

**What goes in, and what stays hidden.** "Local" is what's on disk today (checked against the dataset folder that `tools/data-trace/resources/kitti_360.yaml` points to).

| KITTI-360 folder | Content | Role in the test | Local |
|---|---|---|---|
| `data_3d_raw/<seq>/velodyne_points` | HDL-64E sweeps at about 9.6 Hz: one timestamp per sweep, points as `x y z reflectance` `f32` (about 105 k points, 1.7 MB per sweep) | **Input**: the main lidar | Yes |
| `data_poses_oxts/<seq>_extract/oxts` | OXTS records at **100 Hz** (30 fields: position, attitude, velocities, accelerations, angular rates, accuracies, navigation status and GPS modes) | **Input**: an `ins` stream. The 10 Hz `_sync` variant is resampled to frames and isn't used | Yes |
| `calibration/` | Camera intrinsics (pinhole and MEI), camera, lidar and SICK extrinsics | **Input**, kept `provided`: calibration can't be computed without targets; a targetless `refine` is optional | Yes |
| `data_2d_raw/<seq>/image_00…03` | Perspective and fisheye images with timestamps | **Input** for texturing, camera time sync and image segmentation | To download |
| `data_3d_raw/<seq>/sick_points` | SICK pushbroom line scans | Optional **input**: a second lidar of a different type, which tests multi-lidar fusion | To download |
| `data_poses/<seq>` | Optimised poses | **Hidden reference** for the trajectory | To download |
| `data_3d_semantics/train/<seq>` | Fused static and dynamic point clouds with labels | **Hidden reference** for geometry, labels and dynamic removal | Yes |
| `data_3d_bboxes/train` | 3D boxes with tracks | **Hidden reference** for dynamic removal and actors | Yes |

The adapter gets a switch, `products: none`, which declares nothing as provided even when the files exist, and it uses each stream's own timestamps instead of KITTI-360's frame timeline.

**What KITTI-360's raw data lacks, and which fallbacks that exercises** (§2.5):

| Missing in the raw data | Fallback exercised |
|---|---|
| Per-point lidar time | Time spread by azimuth over the sweep, from the point order |
| Lidar ring | Derived from the elevation angle with the HDL-64E's nominal beam table (no per-unit beam calibration is included) |
| Raw IMU | The INS solution's accelerations and angular rates at 100 Hz. These are filtered, bias-compensated outputs, weaker than a raw IMU; the ICP odometry uses them only as its initial guess and for roll and pitch priors (§3.1) |
| Raw GNSS | INS positions with their reported accuracy as absolute factors |
| Labels | A segmenter (2D on images, 3D on sweeps) |
| Boxes | Free-space carving, plus a detector and tracker for actors |

What it **can't** exercise: raw IMU, raw GNSS (RTK or single fixes), and hardware time sync, because KITTI-360 doesn't have them. Those paths need the degraded and Avis-recorded variants of §2.8 (2) and (3), or an own recording.

**The configuration:**

```yaml
# kitti360_raw.yaml: KITTI-360 as an own recording
source:   { adapter: kitti360, root: <KITTI-360 root>, sequence: 2013_05_28_drive_0000_sync,
            products: none, frames: { start: 0, end: 999 } }    # about 100 s to start with
references: { poses: data_poses, clouds: data_3d_semantics, boxes: data_3d_bboxes }
stages:
  time_sync:   { mode: compute }                   # estimate lidar–INS and camera–lidar offsets
  calibration: { mode: provided }
  deskew:      { mode: compute, point_time: azimuth }
  trajectory:  { mode: compute, method: icp_gnss_loop_closure, initial_guess: ins }   # §3.1
  dynamic_removal: { mode: compute, methods: [free_space, segmenter], movable_classes: default }
  surface:     { method: tsdf, voxel: { near: 0.05m, middle: 0.08m, far: 0.16m } }   # bands of §4.2
  appearance:  { textures: true, semantics: compute }
```

**In steps, one provided product replaced at a time,** so a problem points at one stage:

| Step | Computed | Still provided | What to look at (Workbench, side by side with the reference) |
|---|---|---|---|
| T0 | Nothing (the `kitti360_provided` world of R1) | Everything | The baseline world |
| T1 | Trajectory | Clouds, labels, boxes | Computed vs. optimised poses as two trails; drift along the drive and at loop closures; doubled walls in a mesh built with the computed poses |
| T2 | + deskew and the static map from raw sweeps | Labels, boxes | Computed mesh vs. the fused reference cloud overlaid; smearing at speed; facade thickness; whether the `_sync` sweeps were already motion-compensated (deskew on vs. off) |
| T3 | + dynamic removal without boxes | Labels | Leftover ghosts of cars and people; parked cars and bicycles gone from the mesh and present as stationary actors, matching the reference boxes |
| T4 | + semantics | — | Per-face classes vs. the reference labels; which faces became drivable |
| T5 | + textures and camera time sync (after downloading `data_2d_raw`) | — | Texture seams and misalignment on facades |

The tool also prints a few numbers per step, only to point at where to look: trajectory difference to the reference over distance, point-to-mesh distance between the computed mesh and the reference cloud, and label agreement per class. Like the sensor checks of §6.5, there's no score to pass.

**To verify before relying on it:**
- **Whether the `_sync` sweeps are already motion-compensated.** If they are, deskewing them again would double the correction. Check the seam where a sweep starts and ends while the car drives: a step there means not compensated. **Checked at step T2**, by comparing deskew on and off against the fused reference cloud; the result sets `deskew` to `compute` or `none` in `kitti360_raw.yaml`. No design decision depends on it.
- **The point order inside a sweep**, which the azimuth time spread and the ring derivation both depend on.
- **The clocks**: whether the lidar and OXTS timestamps come from the same clock, and what offset `time_sync` finds between them.
- **The scale of raw data**: drive 0000 alone has 11 518 sweeps (about 19 GB of lidar). Start with a window of about 1 000 sweeps and grow from there.

**To download** for the full test: `data_2d_raw` and `data_poses` for the chosen sequence, and `sick_points` if multi-lidar fusion is in scope. `data_poses` is also what the `kitti360_provided` world (R1, step T0) uses for its trajectory, so it's needed first.

---

## 3. Trajectory, reference frame and geospatial index

Three things decide where the world is: the vehicle's trajectory (§3.1), the reference frames every Avis component uses (§3.2), and the global index that names and places every piece of the world (§3.3). §3.4 sums up the standard, and §3.5 makes the vehicle and sensor frames follow the same convention with one origin per run, to keep transformations to a minimum.

### 3.1 Trajectory (poses)

The mesh is only as good as the poses: a 10 cm pose error doubles walls.

| Option | What | Pros | Cons |
|---|---|---|---|
| A. Provided poses | A source's own optimised poses (for example KITTI-360's `poses.txt`) | Free, often good | Only for sources that ship them; quality varies and is often undocumented |
| B. GNSS/INS alone | A fused GNSS + IMU solution, provided or computed from raw streams | Simple, globally referenced | Metre-level errors in urban canyons, under trees and in tunnels: not enough for meshing |
| C. Lidar(-inertial) odometry + GNSS + loop closure | Scan-to-map odometry (KISS-ICP, FAST-LIO2 class), GNSS as absolute factors, loop closures, a pose-graph optimisation (GTSAM, g2o class) | Centimetre-level locally, globally anchored | Real engineering: tuning, degenerate scenes (long featureless roads) |
| D. Visual(-inertial) SfM / SLAM | Camera-based (COLMAP class for offline SfM) | Also refines camera poses for texturing | Scale and robustness need lidar or GNSS anyway |

**Decision:** A (mode `provided` or `refine`, §2.4) where a source provides poses, C as the compute path for every source, with D only as a final camera-pose refinement for texturing. C is developed on KITTI-360's raw data (§2.9, step T1), with the optimised poses to look at next to the computed ones. Store the result as a pack `pose` stream (already planned, [04 §4.2](design/04-scenario-and-dataset.md#42-pack-file-avs)) together with a per-pose covariance or quality flag, so later stages can down-weight bad segments.

**The compute path (C) in detail:**

| Part | Choice |
|---|---|
| Lidar odometry | **KISS-ICP-like scan-to-map ICP**: needs no IMU, ships as a Python package with a C++ core; the INS solution serves as its initial guess. Lidar-inertial odometry (FAST-LIO2 class) isn't used: it needs a raw IMU, which raw KITTI-360 doesn't have. |
| Loop-closure candidates | **GNSS proximity**: places where the trajectory passes within a few metres of an earlier point, each confirmed by scan registration (ICP). Scan descriptors (Scan Context class) can be added later for drives without GNSS. |
| Pose-graph optimiser | **GTSAM**, through its maintained Python wheels |
| Factors | ICP odometry between consecutive sweeps; GNSS positions weighted by their reported accuracy; roll and pitch priors from the INS; loop closures with a robust kernel, so one bad match can't bend the whole drive. Fusing several drives (§4.4) adds inter-drive loop closures to the same graph. |

**Dependency policy**, for all of Avis: **offline tools** may use heavy dependencies through Python packages (Open3D, VDBFusion, GTSAM, KISS-ICP, segmenters); **run-time applications and libraries** (World, Driver Host, Workbench, `avis::*`) stay lean, and a new dependency there needs an explicit decision. It's the rule behind the custom quadtree instead of S2 (§3.3) and Avis's own BVH instead of Embree ([main doc §14](idea-driver-elaborated.md#14-decisions) row 20).

### 3.2 Reference frame

The frames have to be the same in every part of Avis: the conversion tools, the World, the hosts, the Workbench, and the sensor and query APIs. The current design's vehicle frame (ISO 8855, [00 §4.1](design/00-overview.md#41-coordinate-systems-and-units)) and precision rule (`f64` world poses, `f32` relative to a separate run origin `O`, [04 §4.4](design/04-scenario-and-dataset.md#44-coordinate-frames-and-precision)) are a starting point, not a constraint: the aim is the **fewest frame transformations** inside Avis. Datasets may use any frames; they're converted to Avis's frames once, at ingest (§2.3). This section chooses the world frame; §3.5 makes the vehicle and sensor frames follow the same convention and sets the precision rule.

**Options for the frame geometry is expressed in:**

| Option | Pros | Cons | Fit |
|---|---|---|---|
| **1. Geodetic WGS84** (latitude, longitude, height) | The universal exchange format; what GNSS and maps speak; no zones or origins | Not Cartesian: no geometry, ray casting or rendering in it | Metadata and exchange only |
| **2. ECEF** (one Earth-centred Cartesian frame) | One frame for the planet; exact conversion to WGS84; no distortion; worlds from anywhere share a frame | Coordinates of about 6.4 million m, where `f32` resolves only about 0.5 m; "up" isn't an axis and changes everywhere; unreadable for people; every consumer needs a local frame anyway | Placing things globally; not a working frame |
| **3. Local ENU tangent plane** (x east, y north, z up, origin at a WGS84 point) | A rigid rotation and translation of ECEF, so exactly Cartesian with no distortion; small metric coordinates (`f32` about 1 mm at 10 km); z up like ISO 8855 and the renderer; the robotics convention; exact conversion to WGS84 | z drifts from "height" away from the origin: the ground is 8 cm below the plane at 1 km, 2 m at 5 km, 8 m at 10 km, and "up" tilts about 0.009° per km; each frame has its own origin, so frames don't share coordinates | The natural working frame up to about 10 km |
| **4. Standard map projection** (UTM, national grids, Mercator variants such as KITTI-360's) | What GIS, OpenStreetMap and HD maps (OpenDRIVE) use; z is height everywhere; large flat areas | Not truly Cartesian: UTM scale varies from 0.9996 to about 1.0004 (up to 40 cm per km), grid north differs from true north by up to a few degrees; zone borders; large coordinates; Web Mercator and unscaled KITTI-360 Mercator distort badly | Exchange with maps; not for sensor simulation |
| **5. Custom transverse Mercator centred on the area** | Describable as a standard PROJ string; scale error about 1 ppm at 10 km; z is height, no tilt | Still a projection; a custom coordinate system per area; per-area origin | Alternative to 3 if "z = height" matters more than exactness |
| **6. Global placement, local frame per piece** (the Cesium / OGC 3D Tiles pattern) | Unlimited extent; pieces from anywhere fit together; `f32` inside each piece | Each piece has a slightly different "up"; something must define one working frame for computation that crosses pieces | Storage and global placement (§3.3) |
| NED (north, east, down) | The aviation convention | z down conflicts with the z-up convention, the renderer and everything already designed | Ruled out |

**Two smaller choices to standardise with it:**
- **Height datum.** Ellipsoidal height (WGS84) is what GNSS gives and is consistent everywhere. Geoid height ("above sea level", EGM2008 or a national model such as DHHN2016 in Germany) is what maps show. In Karlsruhe the two differ by about 48 m, so mixing them silently puts a world tens of metres off a map.
- **Geodetic datum and epoch.** WGS84 / ITRF and the European ETRS89 move apart with the continents, about 2.5 cm a year (about 0.9 m since 1989). That's visible when merging recordings made years apart or aligning with European maps.

**Decision: the standard** (main doc §14 row 3):
1. **Reference**: geodetic coordinates on the WGS84 ellipsoid, realised as **ITRF2020 at a fixed reference epoch** (2020.0) for everything stored globally. A recording keeps its own epoch in its manifest; the conversion corrects plate motion with the ITRF2020 plate-motion model when recordings years apart are merged (until then the correction can be left off, but the epochs are recorded from the start). Heights are **ellipsoidal**; a geoid model id is stored only for showing heights to people and for map import and export.
2. **Working frames are all ENU** (x east, y north, z up, right-handed): an **anchor frame** per index cell for storage (§3.3), and one **run frame** per run for computation (§3.3). The run frame's origin is also the origin for `f32` work; there's no separate run origin (§3.5).
3. **Map projections** (UTM, national grids, a source's own frame such as KITTI-360's Mercator) appear **only at the boundary**: adapters convert from them at ingest (§2.3), and map import or export converts to them. Never inside Avis.
4. **Angles**: yaw is counter-clockwise about z from the frame's x axis (east), so a vehicle with yaw 0 faces east (§3.5). Records for people and GNSS-style outputs add a compass heading (clockwise from north) as a separate field, never in place of yaw.

### 3.3 Geospatial index: a custom quadtree

A global index separates two jobs that one frame can't do well together: **naming and placing** every piece of the world anywhere on Earth, and **computing** in one continuous frame. The idea: index cells give global alignment and storage, each cell has a local ENU frame, and a run computes in one ENU frame built from those cells.

**What the index brings:**
- **No world-size limit.** Every cell is small, so `f32` geometry is precise anywhere on Earth.
- **Global, deterministic names.** A 64-bit cell id names the same place everywhere. Tile keys become `cell id + content hash`; there's no per-world origin to agree on.
- **Finding what exists.** "Which recordings cover this street?", "which worlds overlap?", "which tiles does this route need?" become set operations on cell ids.
- **Merging drives.** When several drives cover the same street, the cell is the unit of fusion, re-reconstruction and versioning ("cell X, version 3, built from drives A, B and C").
- **A world is a selection.** A world asset pack becomes a set of cells taken from a global store, not a separate coordinate space.

It doesn't align recordings by itself: whether two drives' meshes line up still depends on geo-referencing (§3.1) and on registering drives against each other where they overlap. The index tells the pipeline where to look.

**Index systems considered:**

| | H3 | S2 | **Custom quadtree** | UTM / MGRS grid |
|---|---|---|---|---|
| Cells | Hexagons (plus 12 pentagons) | Quads on a cube projected onto the sphere | Quads (see the base choice below) | Metric squares inside a UTM zone |
| Exact nesting | **No**: children only approximately cover their parent | Yes | Yes | Yes |
| Mesh tiling and LOD | Poor: meshes clipped to hexagons, LOD levels don't line up | Good | Good: the quadtree is the LOD pyramid | Good, but breaks at zone borders |
| Dependencies | Small C library, already vendored (A-27) | s2geometry pulls in Abseil and OpenSSL | **None**: a few hundred lines of Avis code | PROJ or own code |
| Analytics (neighbours, coverage maps) | Excellent | Fine | Fine | Fine |

**Decision: a custom quadtree.** S2 would fit geometrically but brings Abseil and OpenSSL; H3's hexagons and inexact nesting fight mesh tiling and LOD. A quadtree of Avis's own needs no dependency and does both indexing and tiling. H3 isn't needed for anything then; it can stay unused (A-27) or be removed from `external/`.

**What the quadtree subdivides:**

| Base | How | Pros | Cons |
|---|---|---|---|
| **Web Mercator (EPSG:3857 tiling)** | The square Web Mercator plane split 2 × 2 per level: the familiar `z/x/y` tiles | Trivial, well-known formulas; cells are locally square (conformal); cell edges are **meridians and parallels**; same ids as web map tiles, so map imagery or OpenStreetMap data can be lined up per cell | Cell size shrinks with `cos(latitude)` (a cell at 60° is half as wide as at the equator); no coverage beyond ±85.05° |
| Geodetic (equal-angle lat/lon) | Latitude and longitude ranges halved per level | Simplest of all; edges are meridians and parallels | Cells aren't square away from the equator (0.66:1 at Karlsruhe); no relation to map tiles |
| Cube faces (own S2-like) | Six cube faces, each a quadtree, projected onto the sphere | Most uniform sizes worldwide; covers the poles | More maths (face selection, the projection's correction); edges aren't meridians or parallels |

**Decision: Web Mercator as the base.** Street-level data never reaches the poles, the size variation with latitude is acceptable for tiles, and meridian and parallel edges make cell bounds easy to reason about. Mercator is used **only to define the cells**, never for geometry: geometry is in ENU (§3.2), so the projection's scale distortion never touches a vertex.

**Levels** (Web Mercator, edge length = 40 075 km × cos(latitude) / 2^level):

| Level | Edge at the equator | Edge at 49° (Karlsruhe) | Edge at 60° | Role |
|---|---|---|---|---|
| 14 | 2.4 km | 1.6 km | 1.2 km | Coarse catalogue and coverage |
| **16** | 611 m | **401 m** | 306 m | **Anchor cell**: one ENU frame per cell; the unit of fusion and versioning |
| 17–19 | 306–76 m | 200–50 m | 153–38 m | Coarser mesh LODs |
| **20** | 38 m | **25 m** | 19 m | **Leaf tile**: one mesh tile, about today's 25.6 m tile |

**The levels are fixed worldwide**: 16 for anchor cells, 20 for leaf tiles, at every latitude. A tile id means the same everywhere and neighbours always share levels. Between the equator and 60° the size varies by a factor of 2 (a tile's area by 4), which streaming, LODs and per-tile budgets absorb; `f32` precision stays at about 30 µm or better across an anchor cell. Levels that follow latitude in bands were rejected: tiles at a band border would sit at different levels, bringing back cracks and irregular neighbours. The levels are a global constant: changing them later means re-cutting every mesh.

**Ids:** a 64-bit integer: the level in the top 5 bits, then the `x` and `y` bits interleaved (Morton order), so a parent is a shift away and nearby cells have nearby ids. Logs, files and humans use the `z/x/y` string form.

**Anchor frames:** each level-16 cell has an ENU frame whose origin is the cell's centre on the ellipsoid (height 0), in the reference datum of §3.2. The frame follows from the cell id alone; nothing is stored per cell except the datum. Neighbouring anchor frames differ by rotations of about 0.005° (tilt, and the turn of the east axis as meridians converge), small but never ignored.

**Leaf tiles:** each level-20 tile stores its triangles in its **anchor cell's frame**: an `f64` tile origin in that frame, `f32` vertices relative to it, as today. Coarser LODs (levels 17 to 19) are merged and simplified children, in the same anchor frame.

**Borders without cracks:** tile edges run along meridians and parallels. Over one 25 m tile, a parallel differs from the straight line between its corners by about 0.01 mm, so each tile is cut along straight edges between its corner points: each edge is the **vertical plane** through its two corners that contains the up direction at the edge's midpoint, and a triangle crossing it is cut there. Corners are computed once, in `f64` ECEF, from the cell id; neighbours use the same corners, so their shared edges match in any frame, and the same rule in `avis::geo` decides which tile owns a point on a border. Vertices on a border are snapped to that edge, and the World welds border vertices at load. **Simplification never moves or removes border vertices**, so every LOD of a tile has the same border as its neighbours and tiles at different LODs meet without cracks or skirts.

**The run frame:** a run computes in **one** ENU frame, anchored at the centre of the level-16 cell that contains the first spawn point (or a cell the scenario names). At load, the World transforms each needed tile from its anchor frame into the run frame with one `f64` rigid transform per anchor cell, then works in run-frame coordinates directly (§3.5). Poses, sensor samples and query answers reach hosts and the Workbench in the run frame; the only exception is mesh tiles, which stay in their anchor frame so they can be cached across runs, with the `anchor_to_run` transform alongside ([API §4.4](idea-driver-world-api.md#44-world-information-for-driving-models)). A run stays within **10 km** of its anchor by default (at 10 km, "up" is off by about 0.09°); the World warns beyond that. Moving the anchor during a run (a floating origin) would touch determinism and every process, so it's out of scope.

**Reconstruction and the index:** the pipeline reconstructs in a working ENU frame per recording region, then cuts the result into leaf tiles and re-expresses each tile in its anchor frame. Fusing several drives happens per anchor cell, in that cell's frame.

### 3.4 The standard in one table

| Frame | Defined by | Used for | Precision |
|---|---|---|---|
| Geodetic reference | WGS84 ellipsoid, ITRF2020, epoch 2020.0; recording epochs kept | Manifests, GNSS records, map import and export, cell definitions | `f64` degrees and metres |
| Anchor frame | ENU at the centre of a level-16 quadtree cell | Storing mesh tiles, actor tracks, routes; fusing drives | `f64` tile origins, `f32` vertices |
| Run frame | ENU at the anchor of the run's start cell; its origin is the only origin at run time | Everything at run time: poses, sensors, queries, scene stream, rendering | `f64` for poses and tracks, `f32` for geometry (§3.5) |
| Body frames (vehicle, actor, sensor) | The run frame's convention carried by the body: x forward, y left, z up (§3.5) | Mounts, sensor payloads, model inputs | `f32` within a body |

All conversions (geodetic ↔ ECEF ↔ ENU, cell id ↔ bounds and anchors, datum and epoch shifts, yaw ↔ heading) live in **one small library component** (`avis::geo`, in `include/avis/geo` and `lib/geo`) used by the World, the Driver Host and the Workbench. The Python tools implement the same maths in a small module of their own, and both are tested against **one shared set of golden test vectors** (points, cells, anchors, transforms), so C++ and Python can never drift apart. No new dependency is needed; PROJ (through `pyproj`) is useful only in the tools, for converting from map projections at the boundary.

### 3.5 One convention, one origin: fewer transformations

**One axis convention for every frame.** Every Cartesian frame in Avis is right-handed, z up, in metres, and differs from the others only by a rigid transform, never by an axis swap:

| Frame | x | y | z | Identity pose means |
|---|---|---|---|---|
| World frames (anchor, run) | East | North | Up | — |
| Body frames (vehicle, actor) | Forward | Left | Up | The body faces east, level, at the frame origin |
| Sensor frames | Along the boresight (camera viewing direction, lidar 0° azimuth) | Left | Up | The sensor looks along the body's x axis |

The vehicle frame is therefore **the world frame's convention carried by the vehicle**: a vehicle at yaw 0 has its axes on the world axes, and its pose is the transform from the vehicle frame to the run frame, nothing else. Its axes are the same as ISO 8855's (x forward, y left, z up), so little changes in practice; what changes is that sensors follow the same convention too, and that yaw 0 means east, which is also what OXTS-style INS units report. The vehicle origin stays the rear-axle centre on the ground.

**What that removes.** Every transformation in the system, with what this standard does to it:

| Transformation | Current design | Proposed |
|---|---|---|
| Source frame → Avis frame (projections, optical camera frames, vendor lidar frames, NED, KITTI-360's Mercator) | Partly at ingest, partly at run time (calibration re-expressed at load, [04 §4.4](design/04-scenario-and-dataset.md#44-coordinate-frames-and-precision)) | **Only at ingest**, in the adapter (§2.3). Nothing downstream ever sees a source convention |
| Camera optical axes (z forward, x right, y down) ↔ sensor frame | Implied wherever camera calibration is used | **Confined to camera models**: the fixed axis permutation lives inside each camera model's projection function and the renderer's view matrix. Intrinsics stay standard (`fx, fy, cx, cy` and distortion) |
| Anchor frame → run frame | — | **Kept**, once per anchor cell at load. Tiles of the run's own anchor cell need none |
| Run frame → run origin `O` (`f64` → `f32` relative) | In the World, the Workbench and the Driver's physics world | **Removed**: the run frame's origin is the `f32` origin |
| Vehicle → sensor (the mount) | Rigid transform with a convention change for cameras | **Rigid transform only** |
| Sensor payload → vehicle or run frame | — | **Left to the consumer**: payloads stay in the sensor frame, which is what a real sensor delivers; the header carries the sensor pose in the run frame, so the Workbench applies one transform (on the GPU) and a model applies it only if it wants to |
| glTF y up → z up | Fixed rotation at import ([00 §4.1](design/00-overview.md#41-coordinate-systems-and-units)) | **Kept** for glTF world tiles, applied once per tile at load (glTF requires y up). Everything the World hands out, `tile` replies included, is already z up (§6.1) |
| Run frame → view and clip space | Per frame on the GPU | Unchanged: that's rendering |

**Precision.** The run frame is anchored at the start cell and a run stays within 10 km of it (§3.3), so run-frame coordinates never exceed about 10 km. At that size an `f32` resolves about 1 mm (0.06 mm at 500 m). Options:

| Option | Rule | Pros | Cons |
|---|---|---|---|
| A. As today | `f64` world positions everywhere; `f32` relative to a separate run origin `O` | Known | One more origin and one more transform in every component, for no gain once the run frame is local |
| **B. `f64` for motion, `f32` for geometry, one origin** | Poses, velocities, actor tracks and routes: `f64` in the run frame. Geometry (mesh vertices, sensor points, render data, BVH): `f32` in the run frame, or relative to a tile origin for stored tiles | No separate origin; geometry needs no conversion at all; motion keeps full precision | Two number types, but each with one clear role |
| C. `f32` everywhere | Poses on the wire `f32` too | Smallest messages | At 10 km a pose is quantised to about 1 mm; slow motion (5 cm/s at a 20 ms step moves 1 mm per step) becomes steppy, and integrating models lose precision; pose messages are tiny anyway |
| D. `f64` everywhere | Geometry `f64` too | No precision thinking at all | Twice the memory; GPUs and ray-casting libraries are `f32`; conversions come back at those boundaries |

**Decision: B.** One origin per run, one convention everywhere, `f64` where things move and `f32` where things are drawn or hit by rays. Time stays `int64` nanoseconds ([00 §4.1](design/00-overview.md#41-coordinate-systems-and-units)). Two rules complete it: stored tiles keep an `f64` tile origin with `f32` vertices (so storage is precise anywhere on Earth, §3.3), and the World converts them at load into `f32` run-frame vertices with the anchor-to-run transform. That one load-time step is the only coordinate conversion between storage and simulation.

---

## 4. Static map fusion and surface reconstruction

### 4.1 Removing what moves, and what could move

The static world contains only what stays: road, kerbs, buildings, poles, signs, vegetation. **Anything that can move is not part of it, whether or not it moved during the recording.** Parked cars and parked bicycles are the main case: they're static in one drive and gone in the next, and a mesh that bakes them in has permanent obstacles that a model can't drive past and that disagree with every other drive of the same street.

The rule works by **class**, not by observed motion. A configurable **movable-class group** lists the classes removed from the static mesh; its default is every vehicle class (car, truck, bus, van, caravan, trailer, motorcycle, bicycle) and people (person, rider). Removal then has two jobs:

| Job | Methods | Notes |
|---|---|---|
| Remove what **moved** | Free-space carving: a point seen through by later rays is transient | Model-free, comes with TSDF fusion (§4.2); needs many observations |
| Remove what **could move** (parked vehicles, parked bicycles, standing people) | Boxes of movable classes, where the source provides them (KITTI-360's training sequences annotate parked cars as static boxes, [04 §4.3](design/04-scenario-and-dataset.md#43-box-file-avb)); otherwise a 2D or 3D segmenter for the class, plus a detector for boxes | Free-space carving **can't** do this job: a parked car is never seen through. Without boxes or a segmenter, parked objects stay in the mesh; the plan step (§2.4) warns, and the tile is flagged |

**Decision:** free-space carving plus class-based removal, always both. A point is removed if it's transient **or** belongs to a movable class.

**What happens to removed objects:**
- **Moving objects** become **actors** with their tracks (box + class + track), as before.
- **Parked objects** become **stationary actors**: box, class, and a pose on the mesh, with no track. They're still there for sensors, contacts and the Workbench, so a street with parked cars looks and senses like one. A world setup can include them, leave them out, or replace them ([main doc §7.2](idea-driver-elaborated.md#72-using-a-recording-without-an-ego-vehicle)). Their shape is a box at first; a reconstructed mesh of the object itself, or a generic model of its class, can come later.
- When several drives cover the same street (§4.4), stationary actors stay **per drive**; the static mesh no longer has to agree on them, which makes fusing drives cleaner.

**The cost: hidden surface.** What a parked object covered was never recorded: the road under a parked car, the kerb and the lower facade behind a row of them. The road part is filled by triangulating the hole on a surface fitted to the surrounding ground, and flagged per face (§4.2). Kerbs and facade bases behind long rows of parked cars may stay incomplete; the flag shows where, and later drives with fewer parked cars can fill them in when drives are fused.

### 4.2 Surface reconstruction: what "solid mesh" can mean

| Method | Input | Pros | Cons |
|---|---|---|---|
| **TSDF fusion + marching cubes** (VDBFusion / OpenVDB, Open3D's scalable TSDF) | Deskewed lidar sweeps + poses | Built for exactly this; incremental; free-space carving for free; scales by tiles; good for lidar simulation | Voxel size limits detail (5 to 10 cm is typical for streets); holes where nothing was seen |
| **Screened Poisson** (on the fused, normal-oriented points; normals already exist, [04 §4.6](design/04-scenario-and-dataset.md#46-point-cloud-tiles-avt-avp)) | Oriented point cloud | Watertight, smooth | Invents surface in unobserved areas (needs trimming by density); smooths sharp edges such as curbs |
| Ball pivoting / greedy triangulation | Dense points | Keeps detail | Not watertight; noisy |
| Neural implicit surfaces (neural SDF, kernel-surface methods) | Points ± images | High quality, fills holes plausibly | GPU training per area; slower; harder to make deterministic and tile-consistent |
| Gaussian splats / radiance fields | Images + poses | **Best camera realism** by far | **Not a mesh**: weak for lidar returns, ground and contacts; needs its own renderer |

**Decision:** TSDF fusion per tile as the primary geometry, because it yields triangles that serve driving (ground and contacts), lidar simulation and the Workbench with one representation, and it's tile-friendly. Use Poisson as an option for areas with sparse lidar. **Camera realism target: textured mesh.** Cameras aim at "good enough for perception development": the textured mesh, rasterised by Avis's renderer (§6.2). Photoreal appearance (splats or radiance fields as a **camera appearance layer** on top of the mesh, with the mesh still doing geometry, lidar, ground and contacts) isn't planned, but the world format **reserves a place** for it: an optional appearance asset per tile in the manifest (§6.1), unused until someone needs it. Splats are never the base.

**Surface parameters: adaptive voxels.** Detail goes where wheels, contacts and sensors need it: the voxel size depends on a tile's distance from the nearest recorded trajectory (of any drive fused into the cell, §4.4). Each leaf tile has **one** voxel size, chosen by rule from that distance, so the choice is deterministic and resolution only changes at tile borders:

| Band | Tile's distance from the nearest trajectory | Voxel | Typical content |
|---|---|---|---|
| Near | up to 15 m | 0.05 m | Road, kerbs, parked cars' outlines, near facades |
| Middle | 15 to 40 m | 0.08 m | Facades, poles, vegetation along the street |
| Far | beyond 40 m | 0.16 m | Distant buildings, where lidar returns are sparse anyway |

- **Seams between bands**: where two tiles of different voxel size meet, the border is **zipped**: each side's border vertices are inserted into the other side's border edges, so both have the same border vertices and no T-junction cracks open. Together with the locked borders of §3.3 this holds at every LOD.
- **The other settings**, per band where they scale with the voxel: truncation distance 3 voxels; weights falling with range (1/r²) and incidence angle (cos θ); a face kept only if seen in at least 2 sweeps; free-space carving removes a surface when at least 3 rays from at least 2 sweeps pass through it. Simplification is quadric error simplification that keeps border vertices, class boundaries and sharp edges (dihedral angle above 30°, which keeps kerbs); LOD budgets start at about 25 %, 6 % and 2 % of the full-detail triangles for levels 19, 18 and 17.
- These are **starting values** in the reconstruction configuration, tuned on the first world (R1). Each world's manifest records the bands and settings it was built with.

"Solid" needs a definition for each use:
- **Lidar simulation**: a closed outward surface isn't required, but consistent normals and no doubled walls are.
- **Travelling: ground and contacts**: per-tile watertightness matters less than a continuous **ground surface** with correct ground and drivable flags: no holes, no steps at tile borders, no spikes from leftover moving objects. Curbs must stay curbs; a method that rounds them off changes how a vehicle meets them. Holes in the road, including the patches under removed parked cars (§4.1), are filled with a Delaunay triangulation of the hole's border, projected onto a plane or low-order surface fitted to the surrounding ground; the fill takes the surrounding faces' class and is flagged per face (`filled`). A mesh ground lifts the 2.5D limit of today's ground tiles (no bridges, [04 §4.6a](design/04-scenario-and-dataset.md#46a-ground-tiles-avt-avg)); the World answers `ground` queries and contact checks from the triangles with plain geometry, no physics engine ([main doc §8](idea-driver-elaborated.md#8-things-the-world-must-offer-besides-sensors)).
- **Camera simulation**: holes show, so cameras get three rules. Rays that leave the mesh upward see a **sky** drawn from the recording's sun position (§5). **Small holes** in facades and objects (up to a size set in the reconstruction configuration, for example 1 m², and recorded in the manifest) are filled at conversion with Poisson patches coloured from the neighbouring texture and flagged `filled`, like the road fill. **Large gaps**, the world's edge and anything beyond the cameras' far ring ([main doc §10.9](idea-driver-elaborated.md#109-the-world-inside-the-world)) show a neutral backdrop colour, and label images (`label_u16`) mark those pixels `void`. A Workbench debug view highlights filled and backdrop areas, so what's invented is always visible.

### 4.3 Tiling

Mesh tiles are the quadtree's **leaf tiles** (level 20, about 25 m at Karlsruhe, §3.3), grouped by level-16 anchor cells. Each tile is reconstructed with an overlap margin and cut along the tile's straight border edges, so neighbours match without cracks. Tiles make reconstruction parallel, re-runnable per area, and streamable at run time. Today's 25.6 m grid for point and ground tiles ([04 §4.6](design/04-scenario-and-dataset.md#46-point-cloud-tiles-avt-avp), [04 §4.6a](design/04-scenario-and-dataset.md#46a-ground-tiles-avt-avg)) only concerns conversion inputs and can stay as it is.

### 4.4 Fusing several drives of the same street

When several drives cover the same street, they're **fused per anchor cell** into one mesh: one truth per place, and surfaces one drive couldn't see (behind parked cars, behind a truck) are filled from another.

| Step | How |
|---|---|
| **Cross-drive registration** | Each drive has its own GNSS-anchored trajectory (§3.1). Where drives overlap, scan registration between them adds **inter-drive loop closures**, and one joint pose-graph optimisation over all drives touching the cell moves them into agreement. GNSS keeps the result globally anchored; the residual misalignment per drive is reported per cell. |
| **Fusion** | One TSDF per cell integrates the static points of every registered drive (§4.2). Free-space carving works across drives: a surface that a later drive sees through is removed. |
| **Change between drives** | Streets change (roadworks, new buildings, vegetation, seasons). Where drives disagree persistently, the **most recent** drive wins: older surfaces it carves through are removed, new surfaces it sees are kept. Faces in such areas get a `changed` flag, so the Workbench can show where the world disagrees with older drives. |
| **What stays per drive** | Recorded actors, stationary actors (§4.1), routes, spawns, sun position (§5) and the recorded sensor frames for checks (§6.5). A world built on fused cells takes these from the one drive its manifest names. |

**Versions.** Every fusion of a cell produces a **new, immutable cell version** ("cell X, version 3, built from drives A, B and C", §3.3); tiles are content-addressed by hash, so older versions stay readable. A world's manifest pins one version per anchor cell, and a scenario pins the world by manifest hash (§7.3 row 6). Adding a drive therefore creates new versions of the cells it touches and a new world manifest; scenarios (and later saved runs) that refer to the old manifest keep working and keep giving the same results. Moving a scenario to the new version is a deliberate edit.

**Testing with KITTI-360 alone:** where a sequence passes the same street twice, the passes can be treated as separate drives, so registration, fusion and the change rule can be exercised before an own recording exists.

---

## 5. Appearance and materials

Sensor simulation needs more than geometry, and each sensor needs different material properties:

| Attribute | Used by | Source |
|---|---|---|
| Colour texture | Camera simulation, Workbench | Camera images: view selection per face, seam levelling, exposure compensation (the mvs-texturing approach) |
| Semantic class per face | Every sensor model (material lookup), ground classes in `ground` replies (for models that care about surface type), labelled-image outputs (`label_u16`, [API §2.1](idea-driver-world-api.md#21-sensor-kinds-the-fixed-set)) | Provided labels where a source has them (KITTI-360's semantic points, [04 §4.6](design/04-scenario-and-dataset.md#46-point-cloud-tiles-avt-avp)), mapped to the world's class table; a 2D or 3D segmenter otherwise (§2.5) |
| Lidar reflectivity | Lidar intensity simulation | Recorded intensity, normalised with the lidar model below |
| Radar cross-section class | Radar simulation, if a radar kind is added later ([API §2.1](idea-driver-world-api.md#21-sensor-kinds-the-fixed-set)) | From semantics (metal, glass, vegetation, …); not built until then |
| Roughness / specularity | Better camera shading | Hard to estimate; a per-class default is enough at first |

**Lidar reflectivity.** Recorded intensity is modelled as `gain(ring) × ρ × cos θ / r^p`: ρ is the face's reflectivity (0 to 1), θ the incidence angle, r the range, and p the range exponent (2 for a raw sensor, 0 for one that already compensates range). The rig states per lidar type whether intensity is range-compensated, the exponent, and optional per-ring gains; a `refine` step can estimate the gains by matching returns where beams overlap. The conversion corrects every return with this model, and a face's reflectivity is the **median** of its corrected returns once it has at least 5; faces with fewer take their class's default. The ray-traced lidar applies the same model with its own sensor's parameters, so the two directions match. Specular surfaces and retro-reflectors are only approximated. The sensor-model check (§6.5) shows the result next to recorded sweeps.

**Avis's class table.** Every face carries one class from Avis's own table; each source's labels, and each segmenter's, are mapped onto it by the adapter or the segmentation stage, so no world depends on a dataset's label ids (§2.1). The table is close to the Cityscapes classes most segmenters produce, with KITTI-360's extra classes kept:

| Group | Classes | Ground | Drivable | Default friction |
|---|---|---|---|---|
| Driving surfaces | road, parking | yes | yes | 0.8 |
| Other ground | sidewalk, kerb, terrain (grass, soil), rail track | yes, below the slope limit | no | 0.7, 0.7, 0.5, 0.4 |
| Structures | building, wall, fence, guard rail, bridge, tunnel | no | no | — |
| Street furniture | pole, traffic sign, traffic light, other static object | no | no | — |
| Vegetation | vegetation (trees, hedges) | no | no | — |
| Movable, removed from the static mesh (§4.1) | car, truck, bus, van, caravan, trailer, motorcycle, bicycle, person, rider | — | — | — |
| Fallback | unknown | from geometry | from geometry | 0.7 |

- **Slope limit: 30°.** A ground-class face steeper than that is an obstacle, which makes kerb sides obstacles while kerb tops stay ground. Bridge decks and tunnel floors are labelled road where they carry traffic.
- **Labels on faces**: each face takes a majority vote of the labelled points within one voxel of it, weighted like the TSDF (§4.2). A face with no votes, or whose winning class has less than 50 % of them, is `unknown`. Ties go by a fixed priority with obstacle classes first, so a doubtful face never becomes ground by accident. An `unknown` face uses the geometric fallback of §2.5: ground if it's flat, low and near the trajectory, otherwise an obstacle.
- **Friction** values are defaults that `world_info` reports and models may override.

**Baked lighting** is the main camera-realism problem. Textures from photos contain the sun and shadows of the recording day, so a relit mesh looks wrong. Options: accept it and match the simulation's sun to the recording time (simple, and honest near the recorded drive); delight the textures (hard research problem); or a splat appearance layer (§4.2, reserved but not planned). **Decision:** accept baked lighting, and record each drive's sun position (from time and place) in the manifest; the World's camera rendering and the Workbench default to that sun, so added lighting agrees with the baked shadows ([04 §2.2](design/04-scenario-and-dataset.md#22-schema-version-1) `visualization.environment.sun`). Other times of day are possible but look wrong, and hosted vehicles' shadows are added on top of baked ones. **Each tile's texture comes from one drive**: in a fused cell (§4.4), the most recent drive that saw the tile well enough, the same one that wins geometry conflicts, so no tile mixes lighting from different days; its sun position is recorded per tile. **A run renders with one sun**: that of the world's main drive, the drive its manifest names for actors, routes and spawns (§4.4). Tiles textured from another drive keep their own baked lighting, and the Workbench's debug view can mark them. A scenario may override the sun (`visualization.environment.sun`) to try another time of day; the run then shows a warning marker that baked shadows won't match.

**Privacy.** Street-level images of your own recordings contain faces and licence plates. Blur them **before** texturing, not after, because textures get copied into many tiles and LODs. KITTI-360's licence (CC BY-NC-SA 3.0, D-09) also applies to derived meshes and textures: share-alike, non-commercial.

---

## 6. Using the mesh at run time

The mesh is needed from the very first run: the World loads it at `load`, vehicles travel on it, and every sensor model works against it.

### 6.1 Packaging

| Option | Pros | Cons |
|---|---|---|
| **glTF 2.0 per tile + LODs + a manifest** | fastgltf and the asset cache already load glTF ([08 §5](design/08-scene-management.md#5-assets-gltf)); standard tools open it | Custom attributes (semantics, reflectivity) need an extension or extra vertex attributes (glTF allows `_`-prefixed custom attributes) |
| OGC 3D Tiles | A standard for streaming large geo-referenced meshes with hierarchical LOD | More machinery than a fixed tile grid needs |
| Custom binary | Exactly fits | Yet another format to maintain and inspect |

**Decision:** glTF per tile and LOD (full detail at level 20, plus coarser LODs at levels 17 to 19, §4.2), an index keyed by quadtree tile id, LOD and cell version (§4.4) with each tile's anchor cell, AABB and xxh3 hash (the same pattern as point and ground tiles). glTF has only per-vertex attributes, so **per-face attributes** (class, material, reflectivity, `filled`, `changed`) are stored in an Avis glTF extension (`AVIS_face_attributes`) as one array per attribute, indexed by triangle. **Tile payloads for hosts** ([API §4.4](idea-driver-world-api.md#44-world-information-for-driving-models)) are **derived** from a stored tile, never stored themselves: converted to z up in the anchor frame, laid out as positions, indices and the per-face arrays, and filtered by class and LOD. The derivation is pure and deterministic, so a payload is content-addressed by the stored tile's hash plus the filter and LOD, and every run gets the same bytes. Each index entry has an optional, empty-by-default **appearance** slot (asset reference, kind and hash) reserved for a later camera appearance layer (§4.2); readers ignore kinds they don't know. Call it a **world asset pack**, next to the sequence pack.

**Versions and repeatable builds.** The world asset pack and its manifest carry a **format version**: append-only changes keep the major version, and readers refuse an unknown major version. A scenario pins its world by **id and manifest hash** ([main doc §5.2](idea-driver-elaborated.md#52-run-configuration-the-scenario)). The conversion is **deterministic regardless of thread count** wherever Avis controls it: parallelism only across tiles; within a tile, sweeps are integrated in a fixed order (by timestamp) on one thread; reductions and sorting use fixed orders. Third-party stages whose results depend on threading (odometry, pose-graph optimisation) run single-threaded or with a fixed thread count of their own, and each is checked once for determinism. Library versions are pinned by the tool's `uv` lock file, and the manifest records the tool version, the configuration and the lock file's hash. Rebuilding a world on any machine therefore gives the same bytes, and hashes change only when something actually changed.

### 6.2 Where sensor simulation runs

This is the decision with the most consequences for the split proposal. The proposal makes the World a headless process on a compute server ([main doc §2.2](idea-driver-elaborated.md#22-world)); mesh-based sensors want a GPU.

| Sensor | CPU path | GPU path |
|---|---|---|
| Lidar | Ray casting against the triangles with a BVH (Embree, or an own BVH). About 1.3 M rays/s for an HDL-64E at 10 Hz is feasible on CPU cores, but many lidars per run (several hosts, ghost runs, 128-beam or solid-state units) aren't | **Chosen: ray tracing (DXR 1.1 inline ray queries)** in a compute shader: one thread per beam, `RayQuery` against acceleration structures of the mesh tiles, the actor boxes and the other hosted vehicles' contact meshes ([main doc §8.1](idea-driver-elaborated.md#81-contacts)). Exact, and fast enough for many lidars. The RHI ([09](design/09-rhi.md) has no ray-tracing section yet) gains acceleration structures and inline ray queries. |
| Camera | Too slow | **Rasterisation with the existing renderer** ([11](design/11-renderer.md)) through an offscreen view ([11 §12.1](design/11-renderer.md#121-screenshot-capture) already renders offscreen views at custom resolutions) and a camera-model warp for MEI fisheyes |
| Radar (not in the API until needed) | Object-level from boxes, or a coarse ray cast | Ray tracing for multipath, later |

Options for placing it:

| Option | How | Pros | Cons |
|---|---|---|---|
| **A. The World links the RHI and renders headless** | The World creates an Avis RHI device without Qt; `gpu_completion_thread` already exists for headless apps ([09 §5.2](design/09-rhi.md#52-driving-completions)) | One process owns the world and its sensors; reuses the render graph and renderer | The World needs a D3D12 GPU (SM 6.6, bindless tier 3, enhanced barriers, [01 §6.3](design/01-system-architecture.md#63-severity-mapping)); "compute server" deployments must have one |
| B. A separate sensor-renderer process | The World forwards camera queries to a GPU process | The World stays CPU-only; the renderer can sit on the GPU workstation | Another process in the lockstep chain ([main doc §10.1](idea-driver-elaborated.md#101-failure-and-timeout-handling-in-lockstep) failure handling again), and the mesh is loaded twice |
| C. The Workbench renders sensor images | It already has the GPU and the scene | No new process | Breaks the ownership split badly: the Workbench would produce simulation inputs, and its renderer isn't deterministic (below) |

**Decision: A.** The World links the RHI and renders sensor views headless with the existing renderer, which is scene-agnostic (D-32), so it draws the world mesh for a sensor view as well as for the Workbench. **Lidar runs on the GPU too**, with DXR 1.1 inline ray queries (table above), so the World needs a GPU with the RHI's required features plus DXR 1.1 for every run with a lidar or a camera, which is nearly every run. A World on a machine without one refuses `load` with a diagnostic naming the missing feature. `ground`, contacts and the occlusion test of `ideal_objects` stay on the **CPU**, on Avis's own two-level BVH of the same tiles (a BVH per tile, a top level over tiles, actor boxes and hosted vehicles' contact meshes; no Embree, [main doc §14](idea-driver-elaborated.md#14-decisions) row 20): they're small queries inside the step, where waiting for a GPU result would cost more than it saves. The mesh is therefore held twice, as a CPU BVH and as GPU acceleration structures, built from the same tiles at load.

### 6.3 Determinism

[03 §6](design/03-simulation-core.md#6-determinism-rules) says **rendering is not part of determinism**. That's true while rendering only feeds the screen. Once rendered images feed driving models, it's no longer true. Options:
- **Define it per machine**: same GPU, same driver, no TAA jitter, no async-compute timing effects in sensor views → bit-identical in practice, but not guaranteed by D3D12. Hash camera samples like everything else and accept that a driver update breaks hashes.
- **Exclude camera bytes from hashes**, hashing their metadata only, and rely on model outputs being robust.
- **GPU ray tracing**: each ray-triangle test is exact, but acceleration-structure builds are driver-specific, and which triangle a ray reports when two lie at the same distance can differ between drivers (the point is the same, the face's class and reflectivity may not be). Lidar samples therefore fall under the same rule as camera samples. The CPU queries (`ground`, contacts, `ideal_objects` occlusion) stay fully deterministic, with the tie-break of [main doc §14](idea-driver-elaborated.md#14-decisions) row 20.

**Decision:** sensor views get a "deterministic" render profile (no TAA, fixed exposure, no temporal effects, as the golden-image tests already do, [13 §6](design/13-build-and-quality.md#6-testing-strategy)), and the determinism definition gains "same GPU and driver" for camera and lidar samples.

### 6.4 The Workbench and the world mesh

Today the Workbench shows only what the vehicle model believes; the static point cloud isn't sent ([04 §4.6](design/04-scenario-and-dataset.md#46-point-cloud-tiles-avt-avp)). With the world as a mesh, showing it is essential: a developer watching a model needs to see the street it drives through. The mesh is large, static and shared by every run in that area, so it shouldn't travel through the per-step scene stream ([02 §5.8](design/02-communication.md#58-scene-stream)).

| Option | How | Conflict |
|---|---|---|
| **A. Asset references** | A scene message names a tile asset by id and hash; the Workbench loads it from a local cache, fetching missing tiles from the World once | Bends D-36 ("reads no datasets"): an asset pack isn't a dataset, but this should be decided explicitly |
| B. Stream tiles once per run | The World sends tiles as chunked `geometry_update` at load | Large first-load transfer per run; no cache |
| C. Not shown | The Workbench stays belief-only | Users can't see the world the model drives through: not acceptable for a visual tool |

**Decision: A**, with the distinction written down: the Workbench never reads **sensor recordings**, but it may load **world assets** by hash, always through the World. It never opens pack files and needs no asset root. It fetches each missing tile once, in its rendering form (glTF with textures, every LOD, on the World's `asset` key, [API §7](idea-driver-world-api.md#7-message-sketch-zenoh-the-chosen-transport)), picks LODs itself, and keeps tiles in a cache under its data folder, keyed by hash, with a configurable size limit and least-recently-used eviction.

### 6.5 Checking sensor models against the recording

This checks the **sensor models**, not driving models: does the world built from a recording look, to a sensor, like the street that was recorded? At a recorded frame, the World can produce the synthetic sample from the recorded sensor's pose (a one-shot `capture` with `world` binding, [API §3](idea-driver-world-api.md#3-sensor-models-and-pose-binding)) and serve the recorded frame next to it. The Workbench shows both side by side or overlaid (lidar points of both in one view, camera images in a split panel), and a developer steps along the recorded drive and looks for holes, missing poles, doubled walls or wrong reflectivity ([main doc §9.6](idea-driver-elaborated.md#96-side-by-side-and-checking-sensors)). In line with the visual-tool direction, that's the primary check. The reconstruction tool may still print simple numbers per tile (missing-return rate, point-to-mesh distance) to point a developer at the worst tiles first, but there's no score to pass.

---

## 7. What the mesh world changes, and what to decide now

### 7.1 Effects on the split proposal

| Proposal item | Effect |
|---|---|
| Sensor models built into the World ([API §2.2](idea-driver-world-api.md#22-sensor-models)) | Still fine, but put them behind an internal interface from day one: mesh lidar, rasterised camera, the `ideal_objects` request and any later radar all read the same tiles, through the GPU acceleration structures (lidar), the renderer's buffers (cameras) or the CPU BVH (`ground`, contacts, `ideal_objects` occlusion, §6.2). |
| `pose_binding: vehicle` ([API §3](idea-driver-world-api.md#3-sensor-models-and-pose-binding)) | Sensors at any pose are possible because the world is a mesh. |
| No ego vehicle, model-owned pose ([main doc §7](idea-driver-elaborated.md#7-vehicles-poses-and-the-dataset)) | Consistent: vehicles drive freely wherever the mesh reaches. |
| Ground query, a world service ([main doc §8.2](idea-driver-elaborated.md#82-ground-and-map)) | Answers from the ground faces of the mesh; today's 2.5D ground tiles become a conversion input. |
| World deployment ([main doc §2.2](idea-driver-elaborated.md#22-world)) | Reads world asset packs, not sequence packs; needs a GPU with DXR 1.1 for runs with lidar or cameras (§6.2), so a "compute server" deployment must have one. |
| Transport ([API §6](idea-driver-world-api.md#6-transport-options)) | Rendered images are raw on one machine and QOI-class lossless across a LAN ([API §5](idea-driver-world-api.md#5-payload-sizes)), so co-located shared memory matters more. |
| Recording at the World–host boundary ([main doc §10.2](idea-driver-elaborated.md#102-determinism-and-recording)) | Deferred. Once it exists, a recorded simulation run is also a dataset that can re-enter the pipeline (§2.8 (3)). |

### 7.2 Cheap now, expensive later

1. **Variable-size records in the pack format**, so images and sweeps are packed losslessly by the same tool ([04 §4.2](design/04-scenario-and-dataset.md#42-pack-file-avs) lists this as open).
2. **Per-point lidar time and ring** as optional channels in the lidar stream type. Adding them after recordings are packed means re-packing everything.
3. **A generic rig description and canonical recording** (§2.2) instead of a KITTI-360-shaped `calibration.yaml` and stream set, with KITTI-360 behind an adapter (§2.3). Every KITTI-360-specific field that reaches the pack format now has to be migrated later.
4. **Avis's own class table**, with each source's labels mapped onto it, rather than KITTI-360's label ids as the world's classes.
5. **Pose quality** next to each pose in the `pose` stream type.
6. **Fix the frames and the tiling before many worlds exist** (§3.2 to §3.4): tile ids, anchor cells and the datum. Re-keying tiles later is cheap; re-cutting meshes isn't.
7. **An internal sensor-model interface** in the World (§7.1).
8. **Write down the asset-versus-dataset distinction** for the Workbench (§6.4, §7.3 row 20) when D-36 is reworded for the split.

### 7.3 Decisions

The sections above choose the methods; these decisions fix the rules a design document needs. The run-time ones (ray casting, which tiles are loaded, `ground`, contacts) are in [main doc §14](idea-driver-elaborated.md#14-decisions).

| # | Decision | Options | Outcome |
|---|---|---|---|
| 1 | Tile cutting and seams (§4.3) | Web Mercator cell edges are lines of constant latitude and longitude, which aren't exactly straight in an anchor's ENU frame: cut with vertical planes through consecutive corners / follow the curved edges. For LOD seams: lock border vertices when simplifying / skirts | **Decided:** vertical planes through consecutive corners (corners in `f64` ECEF), with the same rule in `avis::geo` deciding which tile owns a point; border vertices locked when simplifying, so neighbours at different LODs meet without skirts (§3.3) |
| 2 | Surface parameters and simplification (§4.2) | Defaults for the TSDF truncation distance, weighting by range and incidence angle, minimum observations, the free-space carving thresholds; a simplification method; triangle budgets per LOD | **Decided:** adaptive voxels, one size per leaf tile by its distance from the nearest trajectory (0.05 m up to 15 m, 0.08 m to 40 m, 0.16 m beyond), with zipped borders between bands; the other settings as starting values tuned on the first world and recorded in the manifest (§4.2) |
| 3 | Avis's class table, and labels on faces (§4.1, §5, §7.2 item 4) | The classes, their `ground` and `drivable` flags (§1.1) and the slope limit, the movable-class group and a default friction per material; how labelled points become a class per face; how holes in the road are filled | **Decided:** Avis's own table of about 30 classes with ground and drivable flags, a 30° slope limit and default friction, each source mapped onto it; per-face majority vote within one voxel, `unknown` below 50 %, ties to obstacle classes first, geometric fallback for `unknown`; holes filled by a Delaunay triangulation on a fitted surface and flagged (§5, §4.2) |
| 4 | Trajectory pipeline and dependency policy (§3.1) | Lidar odometry: KISS-ICP-like (no IMU needed) / FAST-LIO2-like (needs an IMU; raw KITTI-360 only has the INS solution). Loop closures: scan descriptors / GNSS proximity. Pose graph: GTSAM / g2o / Ceres, each with its own dependencies | **Decided:** KISS-ICP-like odometry with the INS as initial guess; loop closures from GNSS proximity confirmed by ICP; GTSAM; factors from ICP, GNSS, INS roll and pitch, and robust loop closures. Dependency policy: heavy dependencies only in offline tools; run-time code stays lean, and a new dependency there needs an explicit decision (§3.1) |
| 5 | Lidar reflectivity (§5) | The normalisation formula per lidar type (range and incidence angle); how values combine per face | **Decided:** intensity modelled as gain(ring) × ρ × cos θ / r^p with the lidar's parameters in the rig; reflectivity is the median of corrected returns per face (at least 5), else the class default; the ray-traced lidar applies the same model (§5) |
| 6 | World versioning and repeatable builds (§6.1) | Whether the conversion is deterministic (multi-threaded TSDF fusion can depend on processing order); what a scenario (or later a saved run) refers to when a tile is rebuilt and gets a new hash | **Decided:** a format version for the pack and manifest (append-only within a major version); a scenario pins its world by id and manifest hash; the conversion is deterministic regardless of thread count (parallel across tiles, fixed order within a tile, threading-sensitive third-party stages single-threaded, pinned library versions), and the manifest records tool version, configuration and lock-file hash (§6.1) |
| 7 | Camera realism target (§4.2) | Textured mesh only / photoreal (splats or neural rendering) / textured mesh with a reserved appearance slot | **Decided:** textured mesh; each tile's index entry reserves an optional appearance slot (§6.1); photoreal layers aren't planned |
| 8 | Which faces are drivable (§1.1) | Road only / road, parking and sidewalk / two flags, ground and drivable | **Decided:** two flags. Ground (road, parking, sidewalk, terrain, kerb tops, below a slope limit) is where `ground` answers; drivable (road, parking) is where a car should be; leaving it is a timeline event, not a contact |
| 9 | Several drives of the same street (§4.4) | Fuse per anchor cell / one mesh version per drive, chosen per world / per-drive now, fusion later | **Decided:** fuse per anchor cell with cross-drive registration; the most recent drive wins where drives disagree; every fusion is a new immutable cell version, pinned by the world manifest |
| 10 | Quadtree levels (§3.3) | Fixed 16 and 20 / leaf level by latitude band / other fixed levels | **Decided:** fixed worldwide, 16 for anchor cells and 20 for leaf tiles |
| 11 | Who renders camera images (§6.2) | The World, headless / a separate renderer process / the Workbench | **Decided:** the World, headless, with the existing renderer |
| 12 | Where lidar runs (§6.2) | CPU only / CPU now, DXR later / DXR from the start | **Decided:** DXR 1.1 inline ray queries from the start; the RHI gains ray tracing; `ground`, contacts and `ideal_objects` occlusion stay on a CPU BVH; lidar samples follow the "same GPU and driver" determinism rule |
| 13 | Language of the reconstruction tool (§1.2) | Python-first / a C++ tool sharing code with the World / Python with C++ bindings | **Decided:** Python-first, next to data-trace; shared parts kept in step by golden vectors and C++ tests that read the tool's tiles |
| 14 | Container format of own recordings (§2.3) | MCAP / rosbag2 / a logger's own / decide when the rig exists | **Decided: deferred** until the rig exists; until then own data uses `raw_files`, and the canonical recording stays container-independent |
| 15 | Whether KITTI-360's `_sync` sweeps are motion-compensated (§2.9) | Check now / check at step T2 of the raw test | **Decided:** checked at step T2; the result only sets the `deskew` mode in `kitti360_raw.yaml` |
| 16 | Calibration (§2.7) | Provided or target-based plus optional targetless `refine` / provided only / targetless only | **Decided:** provided or target-based input plus an optional `refine` stage that reports its correction and applies it only when configured; the target-based tool waits for the rig |
| 17 | Testing the conversion with only KITTI-360 (§2.8) | Raw configuration and degraded variants / raw configuration only / plus a synthetic dataset | **Decided:** the raw configuration as a standing test in milestone 3, degraded variants in the tool's automated tests on a short window, Avis recordings once recording exists |
| 18 | Removing objects from the static mesh (§4.1) | Always both carving and class-based removal / class-based only / carving only | **Decided:** always both: a point is removed if it's transient or of a movable class; without boxes or a segmenter, parked objects stay and the tile is flagged |
| 19 | Baked lighting (§5) | Accept it and match the sun / delight the textures / splats (not planned) | **Decided:** accept baked lighting; each drive's sun position in the manifest, used by camera rendering and the Workbench; each tile textured from one drive, with its sun recorded per tile |
| 20 | How the Workbench gets the world mesh (§6.4) | Asset references and a local cache / stream per run / read the pack | **Decided:** asset references by id and hash, fetched once from the World into a size-limited, least-recently-used cache; never reading pack files; D-36 reworded: no sensor recordings, world assets by hash only |
| 21 | Holes in camera images (§4.2) | Sky, small-hole fill and a neutral backdrop / sky only / holes marked loudly | **Decided:** a sky from the recording's sun; small holes (up to a configured size, about 1 m²) filled with Poisson patches and flagged; large gaps and the world's edge as a neutral backdrop, `void` in label images; a Workbench debug view shows both |
| 22 | Which sun a fused world renders with (§5) | The main drive's sun / lighting per tile / chosen by the scenario | **Decided:** the sun of the world's main drive; tiles from other drives keep their baked lighting and can be marked in a debug view; a scenario may override the sun, with a warning marker |

---

## 8. Roadmap

| Stage | Delivers | Needs |
|---|---|---|
| R0 | `avis::geo` and its Python twin with shared golden test vectors: frames, datum, quadtree ids, anchors (§3.4). Canonical recording (rig, streams, provided products, manifest); variable-size pack records; optional per-point lidar time and ring; the `kitti360` adapter; stage modes and the plan step (§2) | data-trace |
| R1 | **The first world**, with the `kitti360_provided` configuration (§2.8): geo-referenced TSDF mesh tiles from KITTI-360's provided poses and points, with semantics and a drivable surface; world asset pack; the Workbench shows the mesh | R0 |
| R2 | Ray-traced lidar sensor model on the mesh (GPU, DXR 1.1 inline ray queries), checked against recorded sweeps at recorded poses (§6.5) | R1, ray tracing in the RHI, headless RHI in the World |
| R3 | Travelling on the mesh: `ground` queries and contact checks against the triangles (bridges allowed) | R1, the split's World |
| R4 | Textured mesh; rasterised camera sensor model in the World (headless RHI), checked against recorded images | R1, R2 (headless RHI) |
| R5 | The compute path for every stage: time sync, ICP lidar odometry with GNSS and loop closure (§3.1), segmentation, dynamic-object removal, privacy blurring. Developed on KITTI-360's raw data in steps T1 to T5 (§2.9) and its degraded variants (§2.8); own recordings then need only an adapter (the own-recording adapter chosen when the rig exists, or `raw_files`) and a rig file | R0 |
| R6 | Dynamic actors from removed objects: moving objects removed during reconstruction become actors with tracks, from R5's detector and tracker, for recordings without annotated boxes | R2, R5 |
| R7 | Fusing several drives per anchor cell: cross-drive registration, joint optimisation, fusion, the change rule and cell versions (§4.4); first on passes of one KITTI-360 sequence over the same street | R5 |

The next iteration covers **R0 to R7**, in the milestones of [main doc §13](idea-driver-elaborated.md#13-migration-path); only own recordings wait, for the rig. R1 to R3 are what the first end-to-end run needs ([main doc §13](idea-driver-elaborated.md#13-migration-path) M7): a world to drive on, a lidar that sees it, and the ground under the wheels. R1 to R4 run on KITTI-360 alone, so the simulation side can mature before any own recording exists. R5 is the largest single stage. It's independent of the run-time applications, and it doesn't wait for own recordings: it can start on KITTI-360's raw data.

## 9. Open questions

None left. The questions discussed here are decided and recorded in §7.3, rows 7 to 15; later rows record decisions taken in review.
