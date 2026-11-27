# Task 17 — RHI ray tracing

| | |
|---|---|
| Milestone | **1** (the first end-to-end run): stage R2's GPU lidar needs it ([04b §12](../design/04b-world-conversion.md#12-stages-of-work)) |
| Design | [19 — RHI Ray Tracing](../design/19-rhi-ray-tracing.md); [09 §4](../design/09-rhi.md#4-device-and-capabilities) (capability gate, subsystem views), [09 §10](../design/09-rhi.md#10-barriers-rhibarriersh) (barriers), [10](../design/10-render-graph.md) (a new resource kind). Decisions D-262, A-92, A-93 ([99](../design/99-decisions-and-open-questions.md)). |
| Namespace | `avis::rhi` (public), `avis::rhi::d3d12` (private), `avis::graphics` (the render-graph resource kind) |
| New public headers | `include/avis/rhi/ray_tracing.h` |
| New sources | `lib/avis/rhi/ray_tracing.cpp`, `lib/avis/rhi/d3d12/acceleration_structures.{h,cpp}` (the private `acceleration_structure_manager`, 17.2) |
| Changed | `include/avis/rhi/render_hardware_interface.h` (`raytracing_tier`, `hardware_capabilities::raytracing`; `driver_version` and `driver_version_string`, 17.6), `include/avis/rhi/configuration.h` (`require_raytracing`, `adapter_preference`), `lib/avis/rhi/d3d12/capability_gate.*`, `adapter_selector.*`, `device.*` and `device_state.*` (17.1, 17.2), `descriptor_heaps.*`, `memory_allocator.*`, `resource_manager.*` and `resource_records.h` (17.2, 17.3), `include/avis/rhi/barriers.h`, `lib/avis/rhi/command_list.cpp`, `lib/avis/rhi/d3d12/command_list_pool.h` and `conversions/barriers.cpp` (17.3), `tests/CMakeLists.txt` (17.4), `lib/avis/CMakeLists.txt`, `include/avis/rhi/command_list.h` (`build`, `compact`, `write_compacted_size` on compute and graphics recorders), the capability gate and adapter selection, `include/avis/graphics/render_pass_builder.h` and the render-graph compiler (acceleration structures as a resource kind; 17.5 also changed `resource.h`, `render_graph.h`, `resource_bag.h`, `graph_debug_information.h`, `detail/render_pass_storage.h` and the graph's tables, builder and executor) |
| Tests | `tests/test_rhi_ray_tracing.cpp`, `test_rhi_ray_tracing_repeatability.cpp`, `test_render_graph_acceleration_structures.cpp`; test shaders `tests/shaders/ray_query_test.cs.hlsl`; the shared scene `tests/helpers/ray_tracing_scene.h` (17.5) |
| Prerequisites | [Task 6](06-rhi.md) (the RHI: views, handles, bindless, recorders, deferred release, capability gate), [Task 8](08-graphics-shaders-and-pipelines.md) (`avis_add_shaders`, shader library, pipeline cache for the test shaders), [Task 9](09-render-graph.md) (the render graph, for 17.5). 17.6's repeatability test needs the synthetic test world ([task 18.9](18-world-builder.md)) and the tile loader ([task 16.6](16-geo-and-world-assets.md)). |

The World traces its lidar on the GPU with **DXR 1.1 inline ray queries** in a compute shader (D-262). This task adds what the RHI needs for that and nothing more: an optional capability, acceleration structures as a resource kind, their builds on a recorder, and binding a top-level structure to a compute shader through its bindless SRV. Ray-tracing pipelines (`DispatchRays`, shader tables) are out of scope (19 §1).

**Not in this task.**
- The World's acceleration scene (which tiles, actors and vehicles go into which structure, masks, rebuilds per step) and the lidar shader (task 19.12). This task is mechanism, not policy (19 §1).

```mermaid
flowchart LR
    s1[17.1 Capability,<br/>adapter preference] --> s2[17.2 ray_tracing view,<br/>handles]
    s2 --> s3[17.3 Builds, compaction,<br/>barriers]
    s3 --> s4[17.4 Inline queries<br/>in a compute shader]
    s3 --> s5[17.5 Render-graph<br/>resource kind]
    s4 --> s6[17.6 Repeatability]
    s5 --> s7[17.7 Docs]
    s6 --> s7
```

## Conventions for this task
- **The RHI's rules hold** (09): no D3D12 types in public headers, handles with generational indices, subsystem views, deferred release, `AVIS_RHI_CHECK` for misuse.
- **Optional for the Workbench.** Nothing changes for an application that doesn't set `require_raytracing` and doesn't create the view: the capability gate, the adapter choice and the Workbench's tests stay as they are.
- **Tags.** `[rhi][raytracing]`, skipped with a message on a device without tier 1.1. *Found in 17.1:* the WARP of Windows 11 build 26300 has tier 1.1, so they run on WARP too (see Open points). Under ASan where the D3D12 runtime allows it, like the other `[rhi]` tests.

## 17.1 Capability and adapter preference
19 §1, §2.

- [x] `rhi::raytracing_tier { none, tier_1_0, tier_1_1 }` and `hardware_capabilities::raytracing`, read from `D3D12_OPTIONS5::RaytracingTier` in `check_capabilities`.

  *As implemented:* in `render_hardware_interface.h`, with `to_string` (`"none"`, `"tier 1.0"`, `"tier 1.1"`); `tier_1_1` also stands for later tiers. `d3d12::query_raytracing_tier(device)` reads it, `none` when the query fails, and the gate records it for every candidate.
- [x] `render_hardware_interface_configuration::require_raytracing` (default `false`): when set, the capability gate requires tier 1.1 and adapter selection skips adapters without it; `create` fails with `unsupported_hardware` naming the missing feature.

  *As implemented:* the flag goes through `device::create` to `adapter_selector`, which passes it to `check_capabilities` for each candidate. The row is a pure function, `d3d12::check_raytracing_tier(reported, required)`, run after the required checks, and fails with `capability gate: raytracing tier requires tier 1.1, the adapter reports <tier>`. When every candidate fails, the selector's message lists each with its reason, as before.
- [x] `adapter_preference::prefer_raytracing` for `gpu.adapter: auto` (19 §1): the World doesn't *require* ray tracing (it reports a missing tier in `describe` and refuses loads instead, 05 §4), but prefers an adapter that has it.

  *As implemented:* `adapter_configuration::preference`, `high_performance` by default, so nothing changes for the Workbench. With `prefer_raytracing` and no LUID, `select()` keeps the first adapter that passes without tier 1.1 as a fallback and goes on trying the rest. It takes the first that has the tier, or the fallback if none has it. A fallback isn't a rejection. With a LUID there's one candidate, so the preference changes nothing. The info log now names the tier of the chosen adapter, and says when it was preferred or why there was no choice.
- [x] The interfaces needed (`ID3D12Device5`, `ID3D12GraphicsCommandList4`) are already covered by the RHI's `ID3D12Device10` / `…List7`; a debug check confirms them.

  *As implemented:* two `static_assert`s in `capability_gate.cpp` (`std::is_base_of_v`), so it's checked at compile time in every build rather than in debug builds at run time.

**Tests:** the capability is reported on the development GPU (tier 1.1) and is `none` on WARP; `require_raytracing` on WARP fails with `unsupported_hardware` naming the tier; without it, WARP creates as before.

*As implemented:* `tests/test_rhi_ray_tracing.cpp`, 6 test cases. **WARP reports tier 1.1** on this machine (Windows 11 build 26300), like both AMD adapters (Radeon RX 7800 XT and the integrated Radeon), so the plan's WARP refusal can't happen here. The tests work from what each adapter reports, found by running each one through the gate alone by its LUID:
- **Names and defaults** (`[rhi][unit]`): the tier names, and that nothing is required or preferred by default.
- **The gate's row** (`[rhi][unit]`): passes for any tier when not required and for tier 1.1 when required; `none` and tier 1.0 are refused with the exact message.
- **Every adapter's tier:** each passes the gate and its tier goes to the log; what `create` reports equals the gate's reading.
- **`require_raytracing`:** an adapter without the tier (skipped when every adapter has it, as here) fails through the selector and through `create`, and creates as before without the flag. Without a LUID, selection takes the first adapter with the tier, every adapter tried before it rejected for the tier.
- **`prefer_raytracing`:** the selector picks the first adapter with tier 1.1, or else the first that passes, with no rejections. Without the preference it's the first that passes, and a configured LUID wins over the preference. Through `create`, the log names the tier (skipped under `AVIS_TEST_ADAPTER=warp`).
- **The development GPU** (`[rhi][raytracing]`): a hardware adapter with tier 1.1 creates with `require_raytracing`; skipped without one.

## 17.2 The `ray_tracing` view and acceleration-structure handles
19 §3.

- [x] `rhi/ray_tracing.h`: `acceleration_structure_handle` (generational, like `buffer_handle`), `build_flags`, `triangle_geometry`, `bottom_level_description`, `instance_description` (3×4 row-major transform, 24-bit instance id, 8-bit mask, bottom-level handle), `top_level_description`, `build_sizes`, and the `ray_tracing` view: `sizes(…)` (prebuild info), `create(result_size, name)` (a buffer in the acceleration-structure state on a default heap, plus its SRV in the bindless heap), `destroy` (deferred release, 09 §23.8), `shader_resource`, `address`, `compacted_size`.

  *As implemented:* the view forwards to a private `d3d12::acceleration_structure_manager` (`acceleration_structures.h`), which `device_state` creates after the resource manager and which owns its own slot map. 19 §3's `enum_flags` is the library's `avis::flags`.
  - **Constants:** `acceleration_structure_alignment` (256), `instance_size` (64), `instance_alignment` (16) and `maximum_instance_id`, checked against D3D12's with `static_assert`s.
  - **Descriptions:** `triangle_geometry` has defaults (stride 12, opaque) and is unindexed when `index_count` is 0. `instance_description` defaults to the identity transform and mask `0xFF`.
  - **`sizes`:** prebuild info, rounded up to 256 bytes, because the AMD driver reports sizes that aren't multiples of it. So `sizes(…).result` is always a valid `create` size, and results and scratch can share one buffer. Addresses don't matter, only counts, formats and flags. WARP asks for no update scratch with `allow_update`, the AMD driver for some.
  - **`create`:** a committed buffer with `RAYTRACING_ACCELERATION_STRUCTURE` and unordered access, created through the RHI's D3D12MA allocator with the initial layout undefined (enhanced barriers have no acceleration-structure state). Its SRV names the address and no resource, so `descriptor_heaps` gained `create_acceleration_structure_srv`. Fails with `invalid_argument` for 0 or a size that isn't a multiple of 256, and with `unsupported_hardware` without tier 1.1.
  - **Lookups:** `shader_resource`, `address` and the added `size` assert on a stale handle and return 0. `compacted_size` is 0 until 17.3 resolves a post-build query; the record keeps it behind a pointer to an atomic, so the record stays movable.
  - **`destroy`:** the record goes to the lifetime manager like a buffer's, so its memory and SRV index come back once the GPU is done.
  - **Conversions** (`bottom_level_inputs`, `top_level_inputs`, `to_native` for flags and instances) are in the private header, for 17.3's builds.
- [x] `write_instances(std::span<const instance_description>, std::span<std::byte> destination)`: packs instances into the layout of `D3D12_RAYTRACING_INSTANCE_DESC` in a caller-owned upload or default buffer, resolving each bottom-level handle to its address, so callers never see the D3D12 struct.

  *As implemented:* a member of the view, returning `result<void>`. It checks everything before writing a byte: a destination too small or not 16-byte aligned, or an instance id above 24 bits, is `invalid_argument`, and a stale bottom level is `invalid_handle`. Instance flags and the hit-group contribution are 0, since no ray-tracing pipeline uses them; opacity comes from each geometry's `opaque`.
- [ ] Scratch and instance buffers are ordinary buffers the caller owns (UAV usage); the view checks their usage and alignment in debug builds.

  *Moved to 17.3:* builds take GPU addresses, not buffer handles (19 §3), so there's nothing to check until a build is recorded, and a buffer's usage can't be looked up from an address. 17.3's `build` checks the alignment of scratch (256) and instances (16) in debug builds; the usage stays the caller's, as 19 §3 says.

**Tests** (`test_rhi_ray_tracing.cpp`): sizes are non-zero and aligned for a two-triangle BLAS; create and destroy release after the GPU is done (the lifetime manager's counters); a stale handle is caught by the generation check; `write_instances` produces the documented byte layout.

*As implemented:* 5 more test cases in `test_rhi_ray_tracing.cpp`, passing on the RX 7800 XT and on WARP:
- **Conversions** (`[rhi][unit]`): build flags, an unindexed and an indexed geometry with a transform and without `opaque`, and a top level's inputs.
- **Sizes** (`[rhi][raytracing]`): a two-triangle BLAS and a two-instance TLAS give non-zero sizes in multiples of 256. The sizes are the same without addresses, and a larger TLAS needs more.
- **Create:** two structures with distinct, aligned addresses and SRVs, their sizes, and a native buffer with both flags. Sizes of 0 and 1000 are refused.
- **Release:** a structure destroyed while the compute queue is held by a gate is out of the slot map at once but stays tagged, and its SRV index isn't reused, until the GPU passes the gate. A stale handle then gives 0 from every lookup and asserts, even though its slot holds a new structure.
- **`write_instances`:** two instances checked byte by byte, with a third slot left untouched. Each refusal leaves the destination unchanged.

## 17.3 Builds, compaction and barriers
19 §3.

- [x] `command_recorder<compute>` and `<graphics>` gain `build(target, bottom_level_description, scratch, update_source)`, `build(target, top_level_description, scratch, update_source)`, `compact(target, source)` and `write_compacted_size(source)` (resolved like timestamps, read with `compacted_size` once the list completed).

  *As implemented:* the four calls are on every recorder but the copy recorder (`requires(Queue != queue_type::copy)`), and reach the manager through the recording context.
  - **`build`:** converts the description with 17.2's helpers and calls `BuildRaytracingAccelerationStructure` with no post-build info.
  - **`compact`:** `CopyRaytracingAccelerationStructure` in `COMPACT` mode.
  - **`write_compacted_size`:** isn't a query heap, because D3D12 writes post-build info only to GPU memory with unordered access. So the manager has two buffers of 64 Ki slots of 8 bytes (1 MiB in all): one on the GPU and its readback copy. Each structure gets a slot at `create`, and it comes back with the structure's deferred release, so a slot is never reused while the GPU may still write it.
    - **What it records:** a global barrier, the emit into the structure's slot, a second barrier, then the copy into the same offset of the readback buffer.
    - **`compacted_size`:** reads the slot. It's 0 until a `write_compacted_size` was recorded, and valid once that list completed, as for timestamps.
    - **The limit:** `create` fails with `out_of_memory` when 65,536 structures are alive. The manager is created through a factory now, and allocates nothing without tier 1.1.
- [x] Barriers: `global_barrier { sync: BUILD_RAYTRACING_ACCELERATION_STRUCTURE → COMPUTE_SHADING (or the next build), access: RAYTRACING_ACCELERATION_STRUCTURE_WRITE → _READ }` with the enhanced-barrier enums the RHI exposes (09 §10); add the sync and access bits to `rhi/barriers.h` if they're missing.

  *As implemented:* `pipeline_synchronization` gained `raytracing`, `emit_raytracing_acceleration_structure_postbuild_info`, `build_raytracing_acceleration_structure` and `copy_raytracing_acceleration_structure`. `resource_access` gained `raytracing_acceleration_structure_read` and `_write`. All are checked against D3D12's values like the others.
  - **Named states in `access_states`:** `acceleration_structure_build` (a build's write), `_build_input` (a bottom level a top-level build reads), `_compute_read` (ray queries), `_copy_source` and `_copy_destination` (compaction) and `_postbuild_source` (`write_compacted_size`'s read).
  - **Who records the barriers:** the caller, as for every other resource. The one exception is the internal barriers around `write_compacted_size`'s copy.
- [x] An update build (`allow_update`, `update_source`) and a refit of the same handle in place are supported; a build into a structure in use by an earlier submission is the caller's business, as for any buffer.

  *As implemented:* with `update_source` the build adds `PERFORM_UPDATE` and reads the source's address; the target may be the source (in place) or another structure.
- [x] Debug checks, moved from 17.2: the scratch address is a multiple of 256 and a top level's instances of 16, and the target is large enough for the sizes the description needs.

  *As implemented:* each failed check is an `AVIS_RHI_CHECK` and the call isn't recorded, in every build.
  - **In every build:** a scratch address that is null or not a multiple of 256; instances that are null or not a multiple of 16 when there are any; an update without `allow_update`; a compaction into its own source; a stale handle.
  - **In debug builds only:** the target's size against the description's prebuild size, because prebuild info isn't free.
  - **Not checkable:** a scratch buffer's size and usage, since builds take only addresses.

**Tests:** build a BLAS of two triangles and a TLAS of two instances in one list, with the barrier in between, under the debug layer and GPU-based validation with no messages; an update build with moved instances; compaction to a smaller structure that traces the same hits (17.4's shader).

*As implemented:* 5 more test cases in `test_rhi_ray_tracing.cpp`, passing on the RX 7800 XT and on WARP. The GPU tests run with GPU-based validation, and fail on any debug-layer error (the fixture) or warning (`check_no_debug_layer_warnings`):
- **One list:** a quad's BLAS, the barrier, a two-instance TLAS, then the BLAS's compacted size. The size is 0 before anything was recorded, then non-zero and at most the BLAS's size once the list completed.
- **Compaction:** into a structure of the compacted size, which is at most the original's. Then a TLAS is built over the compacted BLAS, and the copy's own compacted size is at most the original's. **Tracing the same hits** needs 17.4's shader, so 17.4 checks it.
- **Updates:** the BLAS refit in place after its vertices were raised, the TLAS in place after an instance moved, and an update from one TLAS into another.
- **Refusals:** each of the checks above asserts once, then the list, with nothing recorded, submits cleanly. WARP fits the quad's BLAS in 256 bytes, so the size check uses a TLAS of 1,000 instances.
- **Post-build slots:** the lowest free slot is taken, and comes back only once the structure's release ran.

## 17.4 Inline ray queries in a compute shader
19 §4.

- [x] `tests/shaders/ray_query_test.cs.hlsl`: binds the TLAS by its bindless index (`ResourceDescriptorHeap[index]` as `RaytracingAccelerationStructure`, SM 6.6), traces one ray per thread with `RayQuery<RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES>` and an instance mask, and writes `{t, instance id, primitive index, hit}` per ray to a UAV. Compiled with DXC to `cs_6_6` through `avis_add_shaders` like the other test shaders (13 §3).

  *As implemented:* four root constants: the TLAS's SRV index, a raw buffer of rays (origin, mask, direction, t max; 32 bytes), a raw UAV of hits (16 bytes), and the count. A miss writes t = -1 and ids of `0xFFFFFFFF`.
  - **How it's compiled:** with `avis_test_shader`, the bytecode-header rule the other RHI tests use (`rhi_test_ray_query_shader.h`), not `avis_add_shaders`. `avis_add_shaders` gives `.cso` files and a manifest for the graphics layer's shader library, which the RHI tests don't load. DXC is the same, and so are the profile (`cs_6_6`), HLSL 2021 and warnings as errors.
- [x] The root signature and bindless conventions are the RHI's existing ones (09 §7); nothing new in the RHI is needed for the shader side. Document that in 19 §4 if it holds.

  *As implemented:* it holds. The test's root signature is one constants parameter created with `pipelines::create_root_signature`, directly indexed like every RHI root signature, and the SRV is the one `ray_tracing::create` made. No RHI code changed for 17.4; 19 §4 says so.

**Tests:** known rays against the two-instance TLAS hit at the expected distances (within 1e-5 m), with the expected instance ids and primitive indices; a mask that excludes one instance never hits it; rays that miss report no hit. *From 17.3:* a TLAS over a compacted BLAS traces the same hits as over the original.

*As implemented:* 3 more test cases in `test_rhi_ray_tracing.cpp`, on 17.3's two-instance scene (instance 10 at x 0…1 with mask 1, instance 11 at x 2…3 with mask 2). They pass on the RX 7800 XT and on WARP, under GPU-based validation with no debug-layer warnings:
- **Known rays:** six rays hit both triangles of both instances, from above, from below and at a slant, at the expected t (within 1e-5 m), instance id and primitive index.
- **Misses:** four rays: between the instances, past the second, pointing away, and stopping short (t max) report no hit.
- **Masks:** with mask 1 only instance 10 is hit, with mask 2 only instance 11, and masks 4 and 0 hit nothing.
- **An update:** after an instance moved and the TLAS was refitted in place, rays hit it where it is now and miss where it was.
- **Compaction:** the same rays, traced over the original BLAS and then over a TLAS rebuilt on the compacted copy, give the same hits.

## 17.5 Acceleration structures in the render graph
19 §3, 10.

- [x] A new render-graph resource kind, **acceleration structure**: imported only (the World creates and owns its structures), with two accesses on a pass, `build_acceleration_structure` (write) and `read_acceleration_structure` (read in a compute shader), which the compiler turns into 17.3's barrier. No aliasing, no transients.

  *As implemented:* a handle type `graphics::acceleration_structure` (`resource.h`) and `detail::resource_kind::acceleration_structure`.
  - **The compiler** tracks a structure like a buffer: versions, culling (a build writes an import, so it's never culled), queues and cross-queue waits are unchanged. Its states are 17.3's: a build is `acceleration_structure_build`, and a read is `_compute_read`, or `_build_input` for a bottom level a top-level build reads. That third access is added so a graph can build a TLAS over a BLAS it built.
  - **Reads merge:** acceleration-structure reads count as reads, so reads in a row need no barrier.
  - **The executor** records a structure's transitions as global barriers, as in 17.3, since enhanced barriers have no acceleration-structure layout. Buffers and textures are unchanged.
  - **Imports only:** there's no create on the builder, and nothing is placed or aliased.
- [x] `render_pass_builder::import_acceleration_structure(handle, name)`, `build(handle)`, `read(handle)`; `pass_context` resolves the handle's bindless index.

  *As implemented:* three differences from the plan.
  - **Where the import lives:** `render_graph::import_acceleration_structure(name, ray_tracing, handle, initial, final)`, next to the graph's other imports, not on the builder. It takes the `ray_tracing` view to look up the SRV, address and size once. Both states default to `acceleration_structure_compute_read`, so a frame that only reads gets no barrier. A structure that was never built can start from `access_states::undefined`.
  - **The builder:** `read(structure, usage = compute_shader)` and `build(structure)`, which returns the next version like any write. Debug checks: ray queries need a compute pass, a build input or a build a compute or graphics pass.
  - **Resolving the handle:** through the `resource_bag`, like every other resource, not the pass context: `srv`, `acceleration_structure_handle` and `gpu_address`.
  - **Not tracked:** a build's scratch and instance memory stay the pass's own business. The debug information marks structures with `is_acceleration_structure`.

**Tests** (`test_render_graph_acceleration_structures.cpp`): a graph with a build pass and a compute pass that reads the TLAS compiles to one barrier with the right sync and access; a read without a preceding build in the frame gets no barrier (imported state); the GPU test of 17.4 runs through a graph with the same results.

*As implemented:* 5 test cases (`[render_graph][raytracing]`), passing on the RX 7800 XT and on WARP. 17.4's scene and ray-query kit moved into `tests/helpers/ray_tracing_scene.h` to be shared.
- **One barrier:** a build of a never-built TLAS, then a trace: the trace's pass gets the one barrier, build → compute read. Nothing else is placed, and the debug information marks the resource.
- **No build, no barrier:** two traces of an import in its default state place nothing.
- **A TLAS over a BLAS:** the BLAS's build, then the top-level build reading it as an input, then a trace give four barriers with the expected states.
- **Pass types:** ray queries in a graphics pass and a build in a copy pass fail a debug check; a build input in a graphics pass doesn't.
- **On the GPU:** under GPU-based validation, a graph builds the BLAS and the TLAS, traces 17.4's rays and copies the hits back. It gives 17.4's hits with the trace on the graphics queue, and on the compute queue after builds on the graphics queue.

## 17.6 Repeatability
19 §5, §6, A-93.

- [x] `test_rhi_ray_tracing_repeatability.cpp` (`[rhi][raytracing]`): load the synthetic test world's tiles (task 16.6), build one BLAS per tile and a TLAS in id order, trace a fixed grid of rays (an HDL-64E-like pattern from three poses), hash `{t, instance id, primitive index}` per ray; then destroy the device, create a fresh one and do it again. The two hashes must match. A mismatch fails the test, and means GPU lidar isn't deterministic on that driver (19 §5).

  *As implemented:* the synthetic test world (task 18.9) doesn't exist yet. Until it's checked in, the test runs on the two-tile pack the 16.5–16.7 tests use (`tests/data/world_asset/two_tiles`). **Switch to the synthetic world once 18.9 is done**: only `load_world` changes.
  - **The world:** the pack's leaf tiles are loaded through 16.6's `load_tile`, in index order (tile id), and carried into the first tile's run frame with `to_run_frame`. Each becomes a BLAS, and its position in that order is its instance id in the TLAS. All are built in one list.
  - **The rays:** 64 channels, the upper 32 from +2° down in steps of 1/3°, the lower 32 from −8.83° down in steps of 1/2°. Every 1° in azimuth, with t max 120 m, from three poses 1.73 m above the world's top: its centre, and a quarter of its extent either side along x. That's 69,120 rays.
  - **The hash:** XXH3-64 over `{t, instance id, primitive index}` per ray, in ray order.
  - **Fresh devices:** the whole thing runs twice, each in its own `test_rhi`, so nothing is shared but the CPU-side tiles. The test checks the hashes and every ray's result, and that the world is hit (at least 1,000 hits, every instance at least once).
  - **Shared code:** the ray-query kit (17.5's helper) takes its ray capacity as a parameter now.
- [x] Record the GPU, driver version and the hash in the test's log, so 13 §6's per-GPU reference hashes have a starting point (D-301).

  *As implemented:* the RHI didn't report the driver version, so `hardware_capabilities::driver_version` is added: the user-mode driver's version, from `IDXGIAdapter::CheckInterfaceSupport(IDXGIDevice)`, read in adapter selection. `driver_version_string` formats it as `a.b.c.d`. The test logs one line with `WARN`, which `avis_tests` prints. The first readings, 3 tiles, 69,120 rays and 1,745 hits on both:

  | GPU | Driver | Hash |
  |---|---|---|
  | AMD Radeon RX 7800 XT | 32.0.32029.2010 | `bd80571ade22e5cb` |
  | WARP (Microsoft Basic Render Driver, Windows 11 build 26300) | 10.0.26100.9818 | `bb12382b72ea9bd6` |

  The two match within each adapter and differ between them, as 19 §5 expects (builds are driver-specific). The hashes are of the two-tile pack and change when the test moves to the synthetic world.

**Tests:** `driver versions format as four parts` (`[rhi][unit]`), and the repeatability test, which passes on the RX 7800 XT and on WARP.

## 17.7 Docs
- [x] Update [19](../design/19-rhi-ray-tracing.md) and [09 §4](../design/09-rhi.md#4-device-and-capabilities) wherever the implementation differs: `write_instances`, the adapter preference, the render-graph accesses, WARP's lack of tier 1.1 for tests.

  *As implemented:* the steps had added **As implemented** notes to 19 and 09 as they went. 17.7 brings the main text in line:
  - **19:** a status line; the code-placement table gains the render graph and the test shader; §2's block has `adapter_preference` and a WARP note; §3's block has the constants, `size` and `write_instances`, and its barrier bullets the named states and the render graph's accesses; §6 the render-graph tests and what ran.
  - **09 §4:** `hardware_capabilities` lists `raytracing` and `driver_version`, with `driver_version_string`; §4.4 and the WARP row of the test-adapter table say that WARP reports tier 1.1 on build 26300. §4.5 had the preference since 17.1.
  - **WARP's lack of tier 1.1** turned out not to hold on this machine. The docs that assumed it now say what was found: this task's conventions and open point, the README's open-points row, and notes in tasks 19 and 21, whose WARP tests assumed a World that refuses loads.
- [x] Add rows to the [README](README.md), and an **As implemented** section here.

  *As implemented:* the README's task row says what 17 delivered and that 17.6 runs on the test pack until 18.9. Its open-points table resolves the CI point and adds what 17 found.

## As implemented
Each step's differences from the plan are recorded in its own section, and 19, 09 and 10 were updated as the steps went; 17.7 brought their main text in line. Across the steps:
- **Done:** 17.1–17.7. 17.6 runs on the two-tile test pack until the synthetic test world (task 18.9) exists.
- **The components** (`AVIS_LIB`):
  - `rhi`: `raytracing_tier` and `hardware_capabilities::raytracing`, `require_raytracing`, `adapter_preference::prefer_raytracing`, and `hardware_capabilities::driver_version`
  - the `ray_tracing` view over a private `acceleration_structure_manager`: sizes, create and deferred destroy, SRVs, addresses, `write_instances`, compacted sizes through 64 Ki post-build slots
  - on compute and graphics recorders: `build` (bottom and top level, with updates), `compact` and `write_compacted_size`
  - the ray-tracing sync and access bits and six named `access_states`
  - in `avis::graphics`: acceleration structures as an imported-only render-graph resource kind, with global barriers
- **Found on the way:**
  - **WARP has tier 1.1** on Windows 11 build 26300 and gives the expected hits, so the tests run there too (17.1, 17.4).
  - **The AMD driver's prebuild sizes** aren't multiples of 256, so `sizes` rounds them up (17.2).
  - **Compacted sizes** can't use a query heap: D3D12 writes post-build info only to GPU memory with unordered access (17.3).
  - **Repeatability holds** on both adapters, in two fresh devices; their hashes differ from each other, as 19 §5 expects (17.6).
  - **The driver version** wasn't in the RHI; the repeatability log needed it (17.6).
- **Tests:** 26 test cases: 19 in `test_rhi_ray_tracing.cpp`, 5 in `test_render_graph_acceleration_structures.cpp`, 2 in `test_rhi_ray_tracing_repeatability.cpp`, with the test shader `tests/shaders/ray_query_test.cs.hlsl` and the shared scene `tests/helpers/ray_tracing_scene.h`. The full Debug suite passed in 17.6 (1,091 test cases). The Release and ASan runs are left to you.
- **Open for later tasks:**
  - the repeatability test on the synthetic test world, and its hashes as 13 §6's per-GPU references (after 18.9)
  - compaction policy and the acceleration scene (task 19)
  - graphics-queue builds stay available for a later camera path

## Acceptance criteria
- Ray tracing is an optional capability; the Workbench and every existing `[rhi]` test are unaffected.
- BLAS and TLAS builds, updates and compaction work under the debug layer and GPU-based validation, with enhanced barriers.
- A compute shader traces inline ray queries against a TLAS bound through bindless, with instance masks, and returns the expected hits.
- The render graph orders builds before reads.
- The repeatability test passes on the development GPU and driver.

## Open points
- *(Resolved in 17.1 and 17.4: WARP has tier 1.1 on Windows 11 build 26300 and passes every `[raytracing]` test, so they can run on a hosted runner with that WARP; the World's GPU tests still follow D-303.)* **CI without DXR.** WARP doesn't support tier 1.1, so `[raytracing]` tests skip on hosted CI and run on the developer's machine (D-303), like the World's GPU tests. *Found in 17.1:* the WARP of Windows 11 build 26300 reports tier 1.1. If 17.4's queries give the expected hits on WARP, the `[raytracing]` tests can run in CI after all, on a runner whose Windows has that WARP. *Found in 17.4:* they do; every `[raytracing]` test passes on that WARP.
- **Compaction policy.** The RHI offers compaction; whether the World compacts tile BLASes (built once at load) is task 19's choice. Recommended: compact tile BLASes, not the per-step TLAS.
- **Graphics-queue builds.** 19 §3 puts builds on compute and graphics recorders. The World uses the compute queue; the graphics recorder is for a later camera path that may build on the same queue it renders on.
