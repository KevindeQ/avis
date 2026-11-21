# Task 24 — Milestone 4: dynamic actors from removed objects

| | |
|---|---|
| Milestone | **4** (dynamic actors from removed objects): stage **R6** of [04b §12](../design/04b-world-conversion.md#12-stages-of-work): moving objects removed during reconstruction become actors with tracks, also without annotated boxes |
| Design | [04b §2.5, §5](../design/04b-world-conversion.md#5-removing-what-moves-and-what-could-move) (removal, actors, the 3D-box fallback), [04a §7](../design/04a-mesh-world.md#7-actors-routes-and-spawns) (actors in the pack), [05 §6.1](../design/05-world.md#61-actors) (actors at run time). Decisions D-225, D-268 ([99](../design/99-decisions-and-open-questions.md)). |
| Packages | `avis_world` |
| Prerequisites | Milestone 3 ([task 23](23-milestone-3-compute-path.md)): its detector and the removal without boxes (23.4) |

In milestones 1–3, recorded actors come from annotated boxes; without boxes, removed objects simply disappear. Milestone 4 turns what removal takes out of the static world into **actors**: detections from task 23's detector are tracked over time into recorded actors with tracks, or stationary actors with one pose, so a world built from a recording without annotations (a KITTI-360 test sequence, later own recordings) still has traffic. The run-time side is unchanged: the World plays actors from `actors.bin` whatever produced them (05 §6.1).

## 24.1 Tracking
- [ ] A multi-object tracker over task 23's per-sweep detections in the working ENU frame: association, track birth and death, a motion model per class; deterministic (fixed order, single-threaded or a fixed thread count).
- [ ] Track smoothing (for example a fixed-lag smoother), so recorded actors move without jitter when interpolated linearly with slerp (05 §6.1).
- [ ] Box extents per track from the best-observed detections, constant over the track.

## 24.2 Actors from tracks
- [ ] The same rule as for boxes (task 18.5) tells recorded from stationary actors; classes from the detector mapped onto Avis's class table; height offsets measured on the reconstructed ground and flagged above 10 cm (D-225).
- [ ] Tracks split where an object is occluded longer than a threshold, rather than interpolated through walls; short tracks (below a minimum duration) dropped and counted in the build log.
- [ ] The removal stage and the tracker agree: every removed transient point cluster that's part of a track is accounted for; untracked removed clusters are counted per tile in the manifest's quality figures.

## 24.3 Checks
- [ ] On a KITTI-360 training sequence: actors from tracks against actors from the annotated boxes (track count, coverage over time, position error), printed as numbers to point at where to look (no score, 04b §11).
- [ ] On a KITTI-360 **test** sequence (no boxes or labels, 04 §3.1): a world with recorded actors from tracks; its manifest lists `recorded_actors`.
- [ ] A Workbench checklist: the tracked actors move with the traffic, appear and disappear plausibly, and the lane follower's `ideal_objects` sees them.
- [ ] Determinism: byte-identical `actors.bin` across thread counts and rebuilds.

## 24.4 Docs
- [ ] Update [04b §5](../design/04b-world-conversion.md#5-removing-what-moves-and-what-could-move) with the tracker, its parameters and the track rules; add rows to the [README](README.md) and an **As implemented** section here.

## Acceptance criteria
- Worlds built without annotated boxes have recorded and stationary actors from tracks, deterministic and playable by the unchanged World.
- The comparison against annotated boxes on a training sequence is recorded.

## Open points
- **Tracker choice.** A simple Kalman tracker with Hungarian association (no new heavy dependency) is likely enough for lidar detections at 10 Hz; a learned tracker only if that fails visibly.
- **Actor shapes.** Actors stay boxes (04a §1); per-class display meshes in the Workbench are a presentation matter, not pack content.
