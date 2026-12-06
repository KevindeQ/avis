# Task 18a — World builder: build speed

| | |
|---|---|
| Milestone | Between **1** and **2**. Nothing in milestone 1 waits for it, but every change to the conversion (18.10's fixes, 21.6's IMU offset) has meant a 90-minute rebuild of the first world. Milestone 2 adds textures (task 22) and milestone 3 a whole compute path (task 23) to the same pipeline, so the build must get faster before then. |
| Design | [04b — World Conversion](../design/04b-world-conversion.md) §5 (removal, free-space carving), §6 (surface, LODs), §8.2–§8.3 (classes, reflectivity), §10 (determinism); D-252, D-256, D-263, D-268 ([99](../design/99-decisions-and-open-questions.md)) |
| Packages | `avis_world` (`tools/world-builder/`) |
| Files touched (expected) | `src/avis_world/`: `cli.py`, `parallel.py`, `removal.py`, `stages/dynamic_removal.py`, `surface.py`, `stages/surface.py`, `tsdf.py`, `mesh.py`, `stages/reflectivity.py`, `stages/classes.py`, `lod.py`, `pack.py`, `stages/base.py`. New: `timing.py`, `checkpoint.py`, `configurations/kitti360_short.yaml`, `scripts/benchmark_build.py`, `scripts/profile_job.py`; data-trace's `resources/kitti360_short_ingest.yaml` |
| Data | The first world (`D:/Data/avis/worlds/kitti360_2013_05_28_drive_0000`, manifest hash `91663df48c967a28` since 21.6); a short benchmark world built from 150 frames of the same sequence (not checked in); `tests/data/worlds/synthetic/` only if an output-changing step changes the LODs |
| Tests | pytest in `tools/world-builder/tests/`; the determinism test (18.8) after every step |
| Prerequisites | Task 18 done; the KITTI-360 sequence pack of 18.10 at `D:/Data/avis/packs/2013_05_28_drive_0000_sync`. Profiling tools that run without being dependencies: `py-spy` (`uv tool run py-spy`) |

18.10 built the first world in **91 min** with 8 workers, after a 3 min 22 s ingest. Its stage times were read from the log as the build ran, without timers:

| Stage | Time (8 workers) | Share | Runs where |
|---|---|---|---|
| Trajectory, actors, routes | under a minute | – | main process |
| Dynamic removal (boxes, free-space carving) | about 34 min | 37 % | **main process only** |
| Surface (TSDF, marching cubes, cut, holes, zip) | about 13 min | 14 % | tiles on the pool; the seen counts and the zip in the main process |
| Semantics (class vote) | 40 s | 1 % | tiles on the pool |
| Reflectivity | about 6 min | 7 % | tiles on the pool; gathering the returns in the main process |
| Pack: LODs, then the `.glb` files | about 37 min | 41 % | LOD cells on the pool, one level after the other |

The machine: AMD Ryzen 7 9800X3D (8 cores, 16 threads), 31 GB of RAM, Windows 11. The scratch checkpoints written by hand during 18.10 were 5 to 6.6 GB each, so memory matters too.

This task **measures first, then speeds up**, in two kinds of change:
- **Hash-neutral** changes make the build faster and leave every byte of the pack the same: better parallelism, less data movement, the same arithmetic in compiled code. Checking one is simple: the manifest hash must not change.
- **Output-changing** changes trade a little of the result for time: fewer sweeps for carving, a different simplifier. Each one is a decision made in this document, with measurements of what it changes, and is re-pinned on purpose.

**Proposed target:** the first world under **20 min** with 8 workers, with no stage over 6 min, and peak memory under 24 GB. This target is set before anything is measured; 18a.5 confirms or changes it once the profiles exist.

**Not in this task.**
- Changing what the build makes (classes, `unknown` faces, the vote radius, the hole limits), apart from the output-changing speed-ups that 18a.5 accepts.
- Streaming a whole sequence with bounded memory (18.5's open point). This task may cut peak memory, but a sequence of any length is task 23's or a later task's.
- Mesh compression or quantised vertices (18.10's *Size*), which make files smaller, not builds faster.
- GPU computation. A GPU TSDF or carving would make the pack depend on the GPU, which D-256 rules out.

```mermaid
flowchart LR
    b1[18a.1 Benchmark worlds,<br/>baseline] --> b2[18a.2 Timings<br/>in the build]
    b2 --> b3[18a.3 Checkpoints,<br/>one stage at a time]
    b3 --> b4[18a.4 Profiles,<br/>findings table]
    b4 --> b5[18a.5 Priorities,<br/>decisions, target]
    b5 --> p[18a.6 Pool and<br/>data movement]
    b5 --> r[18a.7 Removal]
    b5 --> s[18a.8 Surface]
    b5 --> c[18a.9 Reflectivity,<br/>semantics]
    b5 --> l[18a.10 LODs]
    b5 --> w[18a.11 Pack writing]
    p --> o[18a.12 Output-changing<br/>speed-ups]
    r --> o
    s --> o
    c --> o
    l --> o
    w --> o
    o --> f[18a.13 Full rebuild,<br/>re-pin, docs]
```

**Order.** 18a.1 to 18a.5 come first and in order: until a stage can be rerun alone and its time is known, every fix is a guess. After 18a.5 the fix steps are independent of each other and are done in the order 18a.5 decides, most time saved first. 18a.6 helps every stage, so it usually comes first. 18a.12 comes after all the hash-neutral steps, so its effect on the output is measured on its own. 18a.13 is last.

## Conventions for this task
- **Determinism stays** (04b §10, D-256): parallelism only across tiles or cells; a fixed order inside each job; fixed orders for reductions and sorting. Every step ends with the determinism test (`tests/test_determinism.py`) passing: 1 and 8 workers give the same bytes.
- **Hash-neutral means byte-identical.** A hash-neutral step must leave the short world's manifest hash and the synthetic world's (`267bc9a2e2fcbc68`, `scripts/make_synthetic_world.py --check`) as they were. If a step meant to be neutral changes a hash, it isn't neutral: find out why before going on.
- **Compiled code** (numba, or a small native extension) must make the same floating-point decisions as the numpy code it replaces when it is meant to be neutral. That means no `fastmath`, no reassociation of sums and no fused multiply-add where numpy doesn't fuse. Check the generated code's flags, and compare bit for bit on the short world. A new dependency is recorded in `pyproject.toml` and `uv.lock` and in 04b's dependency notes (D-254, D-263), after checking that it has wheels for Python 3.14 on Windows and Linux.
- **One change per commit**, each with its measured gain: the short world's time before and after, from 18a.2's timings file. The **Results** table at the end of this document gets a row per commit.
- **Timings never reach the pack.** Durations, worker counts and machine details go into a separate timings file, never into `manifest.yaml`, which would then change with every build.
- **Tests stay fast.** New tests run on the existing fixtures and small synthetic packs. The short world and the full world are benchmarks, run by hand or by the benchmark script, never by `pytest`.

## 18a.1 Benchmark worlds and the baseline
04b §11.

- [ ] **A short benchmark world** that builds in a few minutes and goes through every stage on real data:
  - `tools/data-trace/resources/kitti360_short_ingest.yaml`, the first world's ingest configuration with `frames: { first: 250, last: 400 }` (151 frames; pick a window with no pose gap so the build has no gap warnings, and with at least one dynamic box), written to `D:/Data/avis/packs/2013_05_28_drive_0000_sync_short`.
  - `tools/world-builder/configurations/kitti360_short.yaml`, `kitti360_provided.yaml` with that source and the world id `kitti360_2013_05_28_drive_0000_short`.
  - Check that it has tiles in all three voxel bands, at least two anchors if the window allows it (so the zip across anchors runs), and at least one LOD cell per level. Pick another window if not, and record why.
- [ ] **`scripts/benchmark_build.py`**: runs `avis-world build` on a configuration with a given worker count into a clean output directory, then prints and saves a summary:
  - total wall time, each stage's time (18a.2's timings file), peak memory;
  - the manifest hash, and whether it equals a given expected hash;
  - the machine (CPU name, cores, RAM, OS), the worker count, the git commit and whether the tree is clean.

  Each summary is appended to `D:/Data/avis/benchmarks/world_builder.jsonl` (outside the repository), so runs can be compared later. `--compare <earlier run>` prints both side by side, stage by stage.
- [ ] **Baseline**, before any change, with today's code (timed from outside the process until 18a.2 exists, then again with 18a.2's timers):
  - the short world with 1, 4 and 8 workers;
  - the full world with 8 workers, once. Its hash must be `91663df48c967a28`, the 21.6 rebuild's; if it isn't, stop and find out why.
  - *When this was written,* the tree held uncommitted 21.6 changes that alter the output: carving keeps fused points of ground classes, and the TSDF's `lateral_voxels` goes from 1.5 to 3.0. If they're committed before the baseline, the baseline is the first build after them, and its hash replaces `91663df48c967a28` throughout this document.
  - Record the numbers in the **Results** table.

**Tests:** none in pytest. The benchmark script is checked by hand on the synthetic configuration that `tests/test_determinism.py` builds.

## 18a.2 Timings in the build
- [ ] **`avis_world/timing.py`**: a `Timings` object on the `BuildContext` with a `with timings.step("removal", "carving"):` context manager. Each step records wall time, the main process's CPU time and its peak memory (the Windows peak working set through `ctypes` and `GetProcessMemoryInfo`, `resource.getrusage` elsewhere; no `psutil` unless it's already a dependency). Steps nest, so a stage's sub-steps add up to the stage.
- [ ] **Per-job timings from the workers.** `TilePool.map` takes `timed=True`: each job returns its result together with its wall time, the worker's process id and the size of its pickled arguments and result. `Timings` keeps them per map call. This gives, per stage:
  - the busy share of each worker (its job time over the call's wall time);
  - the longest job over the call's wall time, which shows a long tail;
  - the bytes sent to and back from the workers, which shows how much data movement costs.
  Job results stay in the jobs' order, so this changes nothing in the pack.
- [ ] **Sub-steps** to time (so 18a.4 starts from numbers):
  - *Trajectory:* reading the poses; the route.
  - *Removal:* reading and placing the sweeps (`place_sweeps`); reading the fused points; the boxes for the sweeps; the boxes for the fused points; carving, with its number of carving tiles and of (tile, sweep) pairs visited, and the rays and samples per pair.
  - *Surface:* `static_points` (orienting normals and weights); moving points and sweeps per anchor; `seen_counts` per anchor and voxel; making the jobs; the reconstruct jobs (with, inside each job, integrate, marching cubes, fill road holes, cut); the zip.
  - *Semantics:* gathering per anchor; the vote jobs.
  - *Reflectivity:* gathering the returns of every sweep; moving them per anchor; the jobs.
  - *Pack:* height offsets; each LOD level (merge and simplify inside each job, with its pass count and the stage it reached); the `_tile` jobs; tile quality; writing the files.
- [ ] **Output.** At the end of a build, `avis-world build` writes `<output>.timings.json` next to the output directory (not inside it, so the pack's file list doesn't change) and logs one line per stage: `INFO avis_world: removal took 2041.3 s (carving 1980.2 s)`. The logging format gains a timestamp. `--timings <path>` writes the file somewhere else.

**Tests:** `tests/test_timing.py`. Nested steps add up; a pool map with timing returns results in order and one timing per job, with 1 and 2 workers; building the determinism test's street with and without timings gives the same bytes in the pack; the timings file names every stage.

## 18a.3 Checkpoints: rerunning one stage
- [ ] **`avis_world/checkpoint.py`** and `avis-world build --checkpoints <dir>`: after each stage, the build saves what the later stages read (the stage's entries in `context.results`, `context.settings` and its warnings) under `<dir>/<stage>/`.
  - Large numpy arrays go into `.npy` files that are memory-mapped when loaded (`np.load(..., mmap_mode="r")`), so loading the removal's sweeps doesn't copy 6 GB. Everything else goes into one pickle per stage.
  - Each checkpoint has a **key**: the xxh3 of the configuration as parsed, the recording's `content_hash`, the hash of the world builder's source files (`src/avis_world/**.py`) and `uv.lock`'s hash, and the key of the stage before it. A checkpoint whose key doesn't match is never used; it's overwritten.
- [ ] **`--from <stage>`** starts at that stage from the checkpoint of the one before, and **`--until <stage>`** stops after it, writing no pack. With both, one stage runs on its own. The plan is printed as usual, with a line naming the checkpoint used.
- [ ] **Reproducibility:** a build from a checkpoint must give the same pack as a build from the start. Since the source files are in the key, changing the code invalidates every checkpoint after the changed stage. Profiling a stage while changing it then needs `--from` with **`--trust-checkpoints`**, which skips the source hash and prints a warning. This is for development only, and the benchmark script refuses it.

**Tests:** `tests/test_checkpoint.py` on the determinism test's street. A build with `--checkpoints`, then `--from surface`, then `--from pack`, gives the same bytes as the full build. A changed configuration doesn't use the old checkpoint. `--until removal` writes no pack. Memory-mapped arrays come back equal.

## 18a.4 Profiles and the findings table
- [ ] **Where the time goes, stage by stage**, on the short world with checkpoints, so each stage is profiled alone (`--from X --until X`):
  - `py-spy record --subprocesses --native --format speedscope` with 8 workers, for the scheduling and for which functions run in the workers; and with `--threads 1`, for a clean profile of one process.
  - `scripts/profile_job.py <checkpoint> <stage> <tile or cell>`: loads a checkpoint and runs one job under `cProfile`, for the heaviest tile of each band and the heaviest LOD cell of each level. The heaviest come from 18a.2's per-job timings.
  - `line_profiler` (run with `uv run --with line_profiler`, not a dependency) on the two or three hottest functions that the profiles show.
- [ ] **Scaling**: each stage's time with 1, 2, 4 and 8 workers (and 12 and 16 once, for the 16 hardware threads). A stage that barely scales is limited by its serial part, by a long tail, by data movement or by memory bandwidth. The per-job timings say which.
- [ ] **Memory**: peak memory per stage, and per worker, with 8 workers. Find which results hold the most (the sweeps, the fused points, the TSDF blocks, the merged LOD meshes) and whether each is still needed once its stage is done.
- [ ] **Check the suspicions below** (from reading the code; each one confirmed or ruled out with numbers). The sizes come from 18.10's world: 1 129 sweeps of about 120 000 points, 116 leaf tiles, 45.5 M triangles.
  1. *Removal runs in the main process only.* `carve` loops over its 25.6 m tiles, and for each tile over every sweep within reach (50 m plus half the tile's diagonal). For every such pair it computes the rays of the **whole sweep**, clips them to the tile, then samples them every 5 cm. So each sweep's rays are clipped and sampled once for every carving tile within about 68 m of it, and none of it uses the 8 workers.
  2. *The box test* builds a KD-tree over each sweep's 120 000 points to test the few boxes at its time (`points_in_boxes`), 1 129 times.
  3. *Each sample is looked up with `searchsorted`* in the tile's sorted voxel keys, although most samples fall in empty space.
  4. *The surface stage's serial part:* `static_points` orients every fused point against every sensor position; then, per anchor, every point and every sweep is moved into the anchor's frame and `seen_counts` runs over all kept returns; the zip runs in the main process. All of this happens before or after the jobs, on one core.
  5. *Uneven surface jobs:* near tiles at 5 cm cost much more than far ones at 16 cm. With `chunksize = len(jobs) // (4 · workers)` (3 for 116 jobs), the heavy tiles can end up in a few chunks on one or two workers.
  6. *Reflectivity's gathering* builds an origin per return (`np.broadcast_to(...)`, then `np.vstack`), so the full array of all kept returns is held twice, and then moved per anchor.
  7. *LOD passes:* each pass rebuilds the normals, the edge table (a sort of every edge), the features and the cost of every option over the **whole** mesh, then checks candidates one by one in Python with sets. A cell needs up to 400 passes; one level-19 cell took 692 s over 123 passes in 18.10.
  8. *LOD levels wait for each other:* level 18 starts only when every level-19 cell is done, and level 17 has only 8 cells, so at most 8 workers and the slowest cell set the level's time.
  9. *Stalled LOD passes:* every cell starts at the `all` stage and needs at least one stalled pass per stage to reach the stage that works on a reconstructed mesh (`border` for levels 18 and 17).
  10. *Data movement to the workers:* jobs and results are pickled through pipes. Every leaf mesh goes to a worker three times (vote, reflectivity, `_tile`), and every LOD mesh goes back from its job and out again to `_tile`.
  11. *Writing the pack:* `write_pack` reads every existing file back (`path.read_bytes() != data`) to decide whether to rewrite it, which reads up to 1.83 GB again on a rebuild into the same directory.
- [ ] **The findings table**, in the **Findings** section below: for each stage and sub-step, its time and share of the build, the cause, the candidate fixes, whether each is hash-neutral, and an estimated gain and effort.

**Tests:** none; the profiles and the table are this step's result. The profile files go under `D:/Data/avis/benchmarks/profiles/`, not into the repository.

## 18a.5 Priorities, decisions and the target
- [ ] Order the candidate fixes by **time saved over effort**, and estimate each fix's effect on the whole build with Amdahl's law: a stage at 37 % made 4 times faster saves 28 % of the build, not 75 %.
- [ ] Split the list into **hash-neutral** fixes, done first, and **output-changing** ones, collected for 18a.12. For each output-changing fix, write down what it changes, how it would be measured (18a.12) and a recommendation; the user decides which to try.
- [ ] **Compiled code, yes or no.** Decide whether the hot loops (carving's sampling, the LOD pass) move to compiled code and which kind:
  - numba (no build step; check its Python 3.14 wheels and that its output matches numpy bit for bit without `fastmath`);
  - Cython;
  - a small C++ extension through nanobind, built by `uv` with the repository's own compilers.

  Record the choice in 04b's dependency notes, and as a decision in 99 if it adds a dependency.
- [ ] Confirm or change the **target** (under 20 min, no stage over 6 min, under 24 GB), given what the profiles show is possible.
- [ ] Fill in the **Plan** column of the findings table: which fix in which step (18a.6 to 18a.12), in which order.

**Tests:** none.

## 18a.6 Pool and data movement (helps every stage)
04b §10. Hash-neutral.

- [ ] **Longest jobs first.** `TilePool.map` takes an optional cost per job (points for the surface, triangles for a LOD cell), sends the jobs out in descending cost with `chunksize=1` for the expensive ones, and puts the results back in the jobs' order. The results don't change. This shortens the tail when a few jobs dominate (suspicion 5).
- [ ] **Less pickling.** Depending on 18a.4's byte counts, pick one or more:
  - Keep large read-only arrays (the fused points, the kept returns, the sweeps) in shared memory (`multiprocessing.shared_memory`, wrapped as numpy arrays) and send each job only indices or slices. Workers attach to shared memory by name; the main process frees it when the stage ends.
  - Send each job its input as a memory-mapped file in the checkpoint directory (18a.3) instead of through the pipe.
  - Return each leaf tile's `.glb` from the reflectivity job, and each LOD cell's from its LOD job, so `_tile` doesn't send every mesh out again (suspicion 10). The vote, reflectivity and glTF writing of a tile could also become one job, if the stage boundaries allow it (each stage's settings and statistics must stay the same).
- [ ] **One pool per build**, started once (`BuildContext.pool` already is) and **warmed up** in the background while the trajectory stage runs: Windows's `spawn` starts every worker anew and imports numpy, scipy and scikit-image in each.
- [ ] **Free what's done.** After the surface, drop what no later stage reads (the fused points' normals and colours, the carving counts). After reflectivity, drop the sweeps. This lowers peak memory before the LODs, which matters when 8 workers each hold a merged cell.

**Tests:** `tests/test_parallel.py` gains: cost ordering keeps results in the jobs' order with 1, 2 and 8 workers; a job reading shared memory gets the same values; shared memory is freed when the stage ends, even after an exception. The determinism test and the synthetic world's `--check` pass.

## 18a.7 Dynamic removal
04b §5, D-268. Hash-neutral unless marked.

- [ ] **Each sweep's rays visited once per carving tile they cross, not once per tile within reach** (suspicion 1). For each sweep, find the carving tiles each ray's segment crosses (a 2D walk over the 25.6 m grid from `ray_start_m` to its end, after the end margin and `max_range_m`), then give each tile only those rays. The samples sit at fixed distances along each ray whatever the tile (`_rays_through_voxels`), so a tile that sees fewer rays still gets the same samples. The tile-by-tile slab clip stays, so the edge cases are the same.
- [ ] **Carving tiles on the pool.** Each carving tile is independent and its counts are integers, so tiles can be jobs (grouped into blocks of neighbouring tiles to share the sweeps they read). A job gets its tile's points and the rays that cross it (from shared memory, 18a.6). The results (rays and sweeps per point) are added in tile order, as now.
- [ ] **Cheaper sample lookups** (suspicion 3): before `searchsorted`, reject samples whose coarse cell (for example 0.8 m, 8 × 8 × 8 voxels) holds no occupied voxel, using a small occupancy set or bitmap built per tile. Or replace the sorted keys with a hash table in compiled code. Same matches, fewer lookups.
- [ ] **The box test** (suspicion 2): test each sweep's points only against the boxes near its sensor's position (most boxes are far away), and skip the KD-tree when no box is near. A box test against a few boxes over all points is cheaper than building the tree.
- [ ] **Compiled sampling** (if 18a.5 chose it): the loop over rays and samples (positions, voxel keys, the lookup, counting each voxel once per ray) in compiled code. It must compute `origin + direction × distance` and `floor(position / voxel)` in the same order and precision as numpy, so the voxel keys are bit-identical.
- [ ] **Reading the sweeps** (`place_sweeps`): if 18a.2 shows reading or placing them is slow, read the blob file in large blocks, or memory-map it and place the sweeps on the pool.
- [ ] *Output-changing, for 18a.12:* carve with every n-th sweep (with `min_rays` and `min_sweeps` scaled to match); a shorter `max_range_m` (30 m instead of 50 m); a coarser carving voxel; voxel traversal (Amanatides–Woo), which visits every voxel a ray crosses, instead of samples every half voxel, which can miss a voxel's corner.

**Tests:** `tests/test_trajectory_removal.py`. On random points and sweeps, visiting only crossing rays gives the same counts as the old code (kept as a reference function in the test); two tilings give the same result (as now); carving with 1 and 8 workers gives the same counts; the coarse rejection gives the same matches on a scene with points at tile and cell edges; the box test with nearby boxes only gives the same mask.

## 18a.8 Surface
04b §6.1–§6.3, D-252. Hash-neutral unless marked.

- [ ] **The serial part before the jobs** (suspicion 4):
  - `static_points`: orient normals and weights per tile on the pool, or with a KD-tree over the sensor positions queried once (if it isn't already), instead of over every point.
  - Move points and sweeps into an anchor's frame only for the tiles of that anchor and their overlap, not the whole recording per anchor.
  - `seen_counts`: count per tile on the pool, over the sweeps' kept returns that fall near the tile, instead of per anchor over everything. `SeenCells.within` already crops them, so the job's input stays the same.
- [ ] **Inside a tile job**, from 18a.4's profile of the heaviest near tile:
  - `integrate`: check its chunk size and that the per-chunk work is vectorised; avoid re-sorting keys that are already sorted.
  - `extract_mesh`: the Python loop over 32-voxel blocks and the loop over Lewiner's inside-cube vertices (`axis == 4`); larger blocks if scikit-image's call overhead dominates.
  - `fill_road_holes`: ear clipping and Lawson flips are Python loops; only worth compiling if a tile has many large holes.
  - `cut_to_tile`: clipping plane by plane.
- [ ] **The zip**: if 18a.2 shows it's slow, zip pairs in parallel by grouping them so no tile is in two groups at once. Pairs stay in tile order inside each group, and each tile's border is changed by one pair at a time in the same order as now, so the result doesn't change.
- [ ] *Output-changing, for 18a.12:* a 0.08 m near band instead of 0.05 m, which costs geometric detail near the drive; a smaller overlap than 5 m; meeting the seen-in-two-sweeps rule from fewer sweeps.

**Tests:** `tests/test_surface.py`. Per-tile orientation and seen counts give the same values as the whole-recording code on the two-tile street and on a street across two anchors; the zip gives the same meshes when grouped; the stage on a small pack gives the same meshes with 1 and 8 workers.

## 18a.9 Reflectivity and semantics
04b §8.2, §8.3, D-255. Hash-neutral.

- [ ] **Reflectivity's gathering** (suspicion 6): keep one origin per sweep and an index per return instead of an origin per return; select each tile's returns before moving them into its anchor's frame; take them from shared memory (18a.6).
- [ ] **The reflectivity job**: one KD-tree over the tile's face centroids, queried once for all its returns (check that it's already so).
- [ ] **Semantics** (40 s): only if 18a.4 finds something cheap; otherwise leave it.

**Tests:** `tests/test_pack.py`'s reflectivity tests and the stage on the street pack give the same bytes; the gathered returns of a small pack equal the old arrays.

## 18a.10 LODs
04b §6.2. Hash-neutral unless marked.

- [ ] **Cells start when their children are done** (suspicion 8). Instead of finishing a level before starting the next, submit a level-18 cell as soon as its four level-19 children are done, and the same for level 17. The cells and their inputs are the same, so the results are too. With 42, 17 and 8 cells this keeps the workers busy across levels; a cell's result goes back to the main process, which submits the parent.
- [ ] **The pass in compiled code** (suspicion 7; if 18a.5 chose compiled code), with exactly the same decisions:
  - the same edge table and feature classification;
  - the same costs in the same precision;
  - the same order of candidates (cost, then keep and remove vertex);
  - the same link condition, face-turn test and marking of neighbourhoods.

  The quickest check is on recorded passes: dump the inputs and collapses of a few passes of a real cell (from a checkpoint) and compare the compiled pass with them collapse for collapse.
- [ ] **Less work per pass** (hash-neutral only if the collapses stay the same): update the edge table and normals for the faces a pass touched instead of rebuilding them, or recompute costs only near changed vertices. These are worth doing only if the compiled pass is still too slow, since getting them exactly right is harder than compiling.
- [ ] *Output-changing, for 18a.12:*
  - start each cell at the stage its children ended at, or at `no_sharp` above level 19, saving the stalled passes (suspicion 9);
  - allow more collapses per pass (neighbourhoods that only share a vertex);
  - drop small disconnected fragments (under a few triangles or a few square metres) at levels 18 and 17. This would also bring level 17 within its budget, which 18.10 left 1.55 times over;
  - a library simplifier that keeps chosen vertices fixed and attributes apart (meshoptimizer's `simplifyWithAttributes` with locked vertices, through a Python binding with 3.14 wheels), if one matches 04b §6.2's rules closely enough.

**Tests:** `tests/test_lod.py` (or the LOD tests in `tests/test_pack.py`). Scheduling by dependency gives the same LODs as level by level, with 1 and 8 workers; the compiled pass gives the same collapses as the Python pass on the recorded passes and on random meshes with borders, class boundaries and non-manifold edges; every LOD of two neighbouring tiles still shares the full-detail border vertices.

## 18a.11 Writing the pack
04a §6.1. Hash-neutral.

- [ ] **Deciding what to rewrite** (suspicion 11): compare each tile's new hash with the existing `index.bin`'s entry and the file name, which already carries the hash, instead of reading every file back. Files outside the index (the manifest, `actors.bin`, `routes.yaml`) are small and stay as they are.
- [ ] **Writing while computing**: write each tile's file as its job finishes (18a.6's `.glb` from the job), in a background thread, so writing overlaps the LODs. The index and manifest are written at the end, as now. Write each file to `<name>.partial` and rename it, so a failed build leaves no half-written tile.
- [ ] **Height offsets and tile quality**: only if 18a.2 shows they cost anything.

**Tests:** `tests/test_pack.py` and `tests/test_determinism.py`. A rebuild over an existing pack rewrites nothing and removes stale tiles (as now); a tile whose file was changed by hand is rewritten even though its index entry matches (compare its size too, or hash it when the size matches); a build stopped mid-way leaves no `.partial` files that the next build doesn't clean up.

## 18a.12 Output-changing speed-ups
04b §5, §6.2, §11.

- [ ] For each output-changing fix that 18a.5 accepted to try, build the short world with and without it and measure what changed:
  - *Geometry:* per leaf tile, the distance from the new mesh to the old one, in both directions (points sampled on the faces; the median, the 95th percentile and the maximum); triangle counts per level against their budgets.
  - *Removal:* points carved and in boxes, per sweep and overall; whether the parked and moving cars' traces are still gone (the tiles under the 92 stationary actors and along the recorded one).
  - *Classes and flags:* faces per class; `filled` faces; holes left open.
  - *A look:* the changed tiles in the Workbench (task 21 shows the world), or exported with `avis-pack-inspect --export` and opened in a glTF viewer, before and after.
- [ ] Record each result in the findings table with a recommendation, and **ask the user** before keeping any of them. Keep each accepted change in its own commit, with its settings recorded in the manifest (they're part of the stage's settings, so the configuration hash and the manifest change) and in 04b.
- [ ] A change that alters the LODs or the surface also changes the synthetic world: regenerate it (`uv run python scripts/make_synthetic_world.py`) and update its hash wherever it's pinned (18.9).

**Tests:** each accepted change gets the tests its stage's rules need (for example: carving with every second sweep still removes a moving car's points on the carving scene). The determinism test passes.

## 18a.13 Full rebuild, re-pin, docs
04b §10, §11, §12.

- [ ] Rebuild the first world with 8 workers through `scripts/benchmark_build.py`, compare every stage with the baseline (18a.1), and record the result in the **Results** table and in 18.10's **As implemented**.
- [ ] If only hash-neutral steps were taken, the manifest hash must still be `91663df48c967a28`. If an output-changing step was kept, re-pin the new hash where 21.6 pinned it:
  - `data/runs/worlds/kitti360_0000.yaml`, then re-pin the example run (`avis_tests "[.generate_example_run]"`);
  - `tests/simulation/test_example_run.cpp`;
  - the system tests' world setup (`tests/system/runs/`);
  - then run `system_determinism_kitti360` and `system_performance_kitti360`.
- [ ] Docs:
  - [04b §10](../design/04b-world-conversion.md#10-determinism-and-repeatable-builds): what runs on the pool now and what stays serial, shared memory, scheduling by dependency, timings kept out of the pack;
  - 04b §5 and §6 for any accepted output-changing setting;
  - 04b §11 or 13 §5: `--checkpoints`, `--from`, `--until`, `--timings` and the benchmark script;
  - 18.5's and 18.10's open points on speed marked resolved or updated;
  - the README's row for this task and its open points.

**Tests:** the whole world-builder suite (`uv run pytest` in `tools/world-builder`), data-trace's if it was touched, and the C++ tests that read the pinned world.

## Findings
*Filled in by 18a.4 and 18a.5.*

| Stage | Sub-step | Time (short, 8 workers) | Share | Cause | Candidate fixes | Neutral? | Gain / effort | Plan |
|---|---|---|---|---|---|---|---|---|
| | | | | | | | | |

## Results
*One row per commit that changes the build's speed.*

| Commit | Change | Short world, 8 workers | Full world, 8 workers | Peak memory | Manifest hash |
|---|---|---|---|---|---|
| (baseline, 18.10) | – | – | 91 min (read from the log) | – | `fcc74e8b2bfcf58b` |
| (baseline, 21.6) | – | | | | `91663df48c967a28` |

## Acceptance criteria
- Every build writes a timings file with each stage's and sub-step's time, the workers' busy share and peak memory, and none of it reaches the pack.
- A stage can be rerun alone from a checkpoint, and doing so gives the same pack as a full build.
- The findings table names where the time goes, measured, and the plan that follows from it.
- The first world builds within the target 18a.5 confirmed (proposed: under 20 min with 8 workers, no stage over 6 min, under 24 GB).
- Builds stay byte-identical for any worker count, and every hash-neutral step left the manifest hashes as they were.
- Every output-changing speed-up kept was measured, approved and recorded in 04b and the manifest.

## Open points
- **Compiled code.** numba, Cython or a nanobind extension for carving's sampling and the LOD pass: decided in 18a.5. numba needs no build step, but must match numpy bit for bit and have 3.14 wheels; a C++ extension uses the repository's compilers but needs a build step in `uv`.
- **Memory for longer sequences.** This task lowers peak memory for the first world's 1 200 frames, but a whole sequence (over 11 000 frames for drive 0000) still needs streaming per tile (18.5's open point), which may change how removal and the surface read their inputs.
- **Hardware.** The target is for an 8-core desktop. On a machine with more cores, removal and the LODs (once parallel) scale further; the surface's serial part and the zip set the floor.
- **Checkpoints' size.** Checkpoints of the full world will take tens of GB (the removal's sweeps alone are about 6 GB). They live outside the repository, and the build doesn't clean them up; `--checkpoints` is for development and benchmarks, not for every build.
