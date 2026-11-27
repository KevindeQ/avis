# Task 23 — Milestone 3: the compute path on raw data

| | |
|---|---|
| Milestone | **3** (the compute path on raw data): stage **R5** of [04b §12](../design/04b-world-conversion.md#12-stages-of-work): every conversion stage in `compute` mode, tested on KITTI-360's raw data in steps T1–T5, plus the degraded variants |
| Design | [04b §2–§8, §10, §11](../design/04b-world-conversion.md#11-configuration-and-testing-with-kitti-360-alone) (stages, modes, fallbacks, determinism, `kitti360_raw`, test steps T0–T5, degraded variants); [04 §4](../design/04-scenario-and-dataset.md#4-sequence-pack-format). Decisions D-252 to D-256, D-264 to D-268 ([99](../design/99-decisions-and-open-questions.md)). |
| Packages | `avis_world` (stages in `compute` and `refine` mode), `data_trace` (the `raw_files` adapter) |
| Prerequisites | Milestones 1 and 2 ([tasks 18](18-world-builder.md), [22](22-milestone-2-cameras.md)); the stage interface and plan step of task 18.4 |

Milestone 3 makes the world builder independent of a dataset's provided products. KITTI-360 is used **as an own recording** (`products: none`, `kitti360_raw`), and each stage gets its `compute` implementation. The test runs in steps that replace one provided product at a time, so a problem points at one stage; KITTI-360's products are kept aside as **references** shown next to the results (04b §11). There's no score to pass: the tool prints a few numbers per step only to point at where to look.

Milestone 3's run-time code doesn't change, except for showing references in the Workbench (23.8). The design leaves open how references reach the Workbench; 23.8 proposes a way.

```mermaid
flowchart LR
    c0[23.1 kitti360_raw,<br/>raw_files adapter] --> c1[23.2 T1: trajectory]
    c1 --> c2[23.3 T2: deskew,<br/>static map from sweeps]
    c2 --> c3[23.4 T3: removal<br/>without boxes]
    c3 --> c4[23.5 T4: classes]
    c4 --> c5[23.6 T5: textures,<br/>camera time sync]
    c0 --> d[23.7 Degraded variants]
    c1 --> v[23.8 References<br/>in the Workbench]
    c5 --> e[23.9 Determinism, docs]
    d --> e
    v --> e
```

## Conventions
- Each step adds a `compute` (or `refine`) implementation behind task 18.4's stage interface, declares its channels and fallbacks for the plan step, and is checked for determinism regardless of thread count; third-party stages that depend on threading run single-threaded or with a fixed thread count, each checked once (04b §10).
- Every step ends with a recorded run of `kitti360_raw` up to that step (the frame window of 04b §11's configuration, frames 0–999) and a short note on what to look at, in **As implemented**.

## 23.1 `kitti360_raw` and the `raw_files` adapter
04b §2.3, §11.

- [ ] `configurations/kitti360_raw.yaml` (04b §11): `products: none`, a frame window, `references` (poses, clouds, boxes), the stage modes of the raw configuration. (Since 18.4 a pipeline configuration names a sequence pack: `products: none` and the window go into an ingest configuration beside it, `resources/kitti360_raw_ingest.yaml`.)
- [ ] `references` are loaded by the tool only for comparison numbers and for 23.8's export; no stage reads them.
- [ ] The `raw_files` adapter (04b §2.3): a directory of images, point files and CSV/NMEA logs with a rig file, for own loggers without a container; a fixture test.

## 23.2 T1: trajectory
04b §4, D-254.

- [ ] **Lidar odometry**: a KISS-ICP-like scan-to-map ICP with the INS solution as the initial guess (no IMU needed).
- [ ] **Loop-closure candidates** by GNSS proximity, confirmed by ICP.
- [ ] **Pose graph** with GTSAM (Python wheels): ICP odometry factors, GNSS positions weighted by reported accuracy, roll and pitch priors from the INS, loop closures with a robust kernel; a per-pose covariance or quality flag in the output `pose` stream.
- [ ] Optional time-sync estimation (lidar–INS) reported (04b §3).
- [ ] Numbers: trajectory difference over distance against the reference poses.

## 23.3 T2: deskew and the static map from raw sweeps
04b §2.5, §3, D-265.

- [ ] Deskew each lidar point with the pose at its own time, from per-point times or the azimuth fallback (`point_time: azimuth`); check whether KITTI-360's `_sync` sweeps are already motion-compensated, which only sets the `deskew` mode (D-265).
- [ ] The TSDF from deskewed raw sweeps with computed poses instead of the provided fused points.
- [ ] Numbers: point-to-mesh distance against the fused reference cloud; deskew on vs. off.

## 23.4 T3: removal without boxes
04b §5, D-268.

- [ ] Free-space carving across sweeps plus a **segmenter** for movable classes and a **detector** for objects, so parked objects are removed and become stationary actors without boxes; without a segmenter, parked objects stay and the tile is flagged, with the plan step's warning.
- [ ] Numbers: ghosts left (static points inside reference boxes), parked objects removed and present as stationary actors.

## 23.5 T4: classes
04b §8.2, D-253.

- [ ] Classes from a segmenter mapped onto Avis's class table, then the per-face vote of task 18.7; the geometric fallback for `unknown` faces; the drivable surface from geometry when no labels exist (flat, low, near the trajectory).
- [ ] Numbers: per-class label agreement against the reference labels; drivable faces.

## 23.6 T5: textures and camera time sync
04b §3, §8.1, D-266.

- [ ] Camera–lidar time-offset estimation, reported and applied when configured; optional targetless calibration `refine` (lidar–camera alignment), which reports its correction and applies it only when configured.
- [ ] A visual-SfM refinement of camera poses before texturing (04b §4); exposure and gain estimated per image when the source lacks them.
- [ ] Numbers: seams and misalignment indicators per tile.

## 23.7 Degraded variants
04b §2.5, §11.

- [ ] Automated tests on a short KITTI-360 window (about 100 sweeps): dropped per-point time and rings, fewer cameras, one lidar, 32 or 16 rings, noisy GNSS, no boxes or labels. Each must still produce a world, and the plan step must name the fallbacks it used, so every fallback of 04b §2.5 has a test.
- [ ] A world built without GNSS is marked `unreferenced` and lives in a private ENU frame outside the index; the reader and the World refuse to place it in the global store (a test).

## 23.8 References in the Workbench
04b §11 ("references shown next to the results in the Workbench").

- [ ] Proposed (see Open points): the world builder writes reference products into the pack as **extra content the World publishes like any other**: the reference trajectory as a second route (`reference_drive`) and, for T2, the reference cloud's points as a `reference` geometry entity (chunked, `points` topology) under a `references` group, behind a world-setup switch `references: true`. The Workbench shows them with no new code (routes and geometry already have representations), and trails show computed vs. reference poses.
- [ ] If that's accepted, record it in 04a (pack content) and 05 §9 (published content).

## 23.9 Determinism, docs
- [ ] Every compute stage is checked once for byte-identical output with 1 and 8 threads (or its fixed thread count), and the full `kitti360_raw` build twice.
- [ ] Update [04b](../design/04b-world-conversion.md) with the libraries chosen, the stage parameters as tuned, the T1–T5 findings, and the references mechanism; add rows to the [README](README.md) and an **As implemented** section here.

## Acceptance criteria
- `kitti360_raw` builds a world from KITTI-360's raw data with every stage in `compute` mode; each test step T1–T5 has a recorded run and its numbers.
- Every fallback of 04b §2.5 has a degraded-variant test, and the plan step names the fallbacks it used.
- Builds stay deterministic regardless of thread count.

## Open points
- **How references reach the Workbench.** The Workbench reads no packs or recordings (01 §1), so references must come through the World. Proposed in 23.8: reference products as extra pack content published by the World behind a world-setup switch. Alternative: a separate offline viewer.
- **Segmenter and detector choice.** Off-the-shelf lidar segmenters and detectors with permissive licences and Windows wheels; to be chosen at the start of 23.4 (they're offline-only dependencies, D-254).
- **GTSAM and KISS-ICP wheels** for Windows and the pinned Python version.
