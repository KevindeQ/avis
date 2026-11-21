# Task 25 — Milestone 5: fusing several drives

| | |
|---|---|
| Milestone | **5** (fusing several drives): stage **R7** of [04b §12](../design/04b-world-conversion.md#12-stages-of-work): cross-drive registration, fusion per anchor cell, the change rule and cell versions |
| Design | [04b §9, §10](../design/04b-world-conversion.md#9-fusing-several-drives) (fusion, determinism), [04a §2.1, §6.2, §6.4, §8](../design/04a-mesh-world.md#64-versions) (epochs, manifest, cell versions, appearance per drive), [04 §2.3, §2.6](../design/04-scenario-and-dataset.md#23-world-setup) (pinning a world by manifest hash), [12 §12](../design/12-workbench.md#12-world-mesh-and-tile-cache) (debug colouring). Decisions D-203, D-259, D-269, D-272 ([99](../design/99-decisions-and-open-questions.md)). |
| Packages | `avis_world`; small run-time changes in `avis::world_asset`, the World and the Workbench |
| Prerequisites | Milestone 3 ([task 23](23-milestone-3-compute-path.md)): the compute-path trajectory and pose graph (23.2); milestone 4 ([task 24](24-milestone-4-dynamic-actors.md)) for per-drive actors from tracks |

When several drives cover the same street, they're **fused per anchor cell** (D-259): one joint optimisation moves them into agreement, one TSDF per cell integrates every drive's static points, the most recent drive wins where they disagree, and each fusion produces a new, **immutable cell version**. A world's manifest pins one version per anchor cell, so a scenario that pins an older manifest keeps its results. With KITTI-360 alone, passes of one sequence over the same street serve as separate drives (04b §9).

## 25.1 Drives and cell versions in the pack
04a §6.2, §6.4.

- [ ] The pack holds several drives (id, recording id, time window, sun, the **main drive**) and, per anchor cell, a list of immutable cell versions; tiles stay content-addressed, so older versions stay readable; a new world manifest pins one version per cell.
- [ ] `avis::world_asset` already selects tiles by the pinned cell version (task 16.5); add a test with two versions of the same cell and two manifests.
- [ ] The epoch of each recording is applied with `avis::geo::shift_epoch` (task 16.1) when drives years apart are merged (04a §2.1).

## 25.2 Cross-drive registration
04b §4, §9.

- [ ] Scan registration where drives overlap adds **inter-drive loop closures** to the same GTSAM graph as task 23.2; one joint optimisation over every drive touching the cell; GNSS keeps the result anchored; the residual per drive reported per cell.
- [ ] KITTI-360 passes of one sequence over the same street split into separate drives by a configuration of time windows.

## 25.3 Fusion and the change rule
04b §9, §6.

- [ ] One TSDF per anchor cell integrates the static points of every registered drive, with free-space carving across drives.
- [ ] Where drives disagree persistently, the **most recent drive wins**: older surfaces it carves through go, new ones it sees stay; those faces get the `changed` flag.
- [ ] Per drive: recorded and stationary actors, routes, spawns, sun and recorded frames stay per drive; a fused world takes them from its main drive (04a §7).
- [ ] Textures: one drive per tile, the most recent that saw it well enough (04a §8); each tile's index entry names its source drive.

## 25.4 Run time: lighting and debug views
04a §8, 12 §12, D-269, D-272.

- [ ] The World renders camera samples with the main drive's sun; tiles textured from another drive keep their baked lighting.
- [ ] The Workbench's *View → World tiles* debug colouring marks `changed` faces and tiles textured from another drive (the index's source drive against the manifest's main drive). `world_tiles` (02 §6.7) gains a per-tile `source_drive` as an append-only field, so the Workbench can tell without opening the pack.
- [ ] `world_describe`'s catalogue lists the fused world's drives and main drive (02 §5.2).

## 25.5 Checks and docs
- [ ] Fuse two passes of a KITTI-360 sequence; record per-cell residuals and the `changed` faces; a Workbench checklist of the fused street (no doubled walls, changes marked).
- [ ] A scenario pinning the world's first manifest runs unchanged with identical hashes after the second drive's fusion produced a new manifest (D-259).
- [ ] Determinism of the fusion regardless of thread count.
- [ ] Update [04b §9](../design/04b-world-conversion.md#9-fusing-several-drives) and [04a §6.4](../design/04a-mesh-world.md#64-versions); add rows to the [README](README.md) and an **As implemented** section here.

## Acceptance criteria
- Several drives are registered and fused per anchor cell into new immutable cell versions; the change rule flags what changed.
- Older manifests keep loading their pinned cell versions with identical results.
- The Workbench shows changed faces and other-drive lighting.

## Open points
- **Recordings years apart.** KITTI-360 offers passes of one drive, days apart at most; plate-motion correction and long-term change are untested until own recordings exist (D-264).
- **Registration method.** Plain scan-to-scan ICP where drives overlap, or a scan descriptor for drives without GNSS (04b §4). Recommended: ICP seeded by GNSS for KITTI-360.
