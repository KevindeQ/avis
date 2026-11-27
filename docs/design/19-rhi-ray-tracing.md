# 19 — RHI Ray Tracing

> The World traces its lidar on the GPU with **DXR 1.1 inline ray queries** (D-262, [05 §8.1](05-world.md#81-raycast_mesh-lidar)). This document adds what the RHI ([09](09-rhi.md)) needs for that: an optional capability, **acceleration structures** as a resource kind, their builds on a recorder, and the binding of a top-level structure to a compute shader. It follows the RHI's own rules: mechanism only, no policy; subsystem views; handles; no D3D12 types in public headers. Ray-tracing pipelines (`DispatchRays`, shader tables) are **not** part of it: inline queries in compute shaders are all the lidar needs. Source: [`idea-world.md`](../idea-world.md) §6.2.

**Status:** implemented by [task 17](../tasks/17-rhi-ray-tracing.md) (17.1–17.6). The sections below describe the implementation; the **As implemented** notes record where it differs from the first draft and what the tests found.

## Code placement

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| Ray-tracing view, acceleration-structure handles and descriptions | `avis::rhi` | `AVIS_LIB` | `include/avis/rhi/ray_tracing.h`, `lib/avis/rhi/ray_tracing.cpp` |
| D3D12 implementation (prebuild info, builds, compaction) | `avis::rhi::d3d12` (private) | `AVIS_LIB` | `lib/avis/rhi/d3d12/acceleration_structures.*` |
| Scene-level structures (tiles, actors, vehicles → BLAS/TLAS, per step) | `avis::world::sensors` | `AVIS_WORLD` | `apps/world/sensors/acceleration_scene.*` ([05 §5.4](05-world.md#54-gpu-acceleration-structures)) |
| Lidar compute shader | — (HLSL, SM 6.6 + `RayQuery`) | `AVIS_WORLD` (`avis_add_shaders`) | `data/shaders/world/lidar/` |
| Acceleration structures in the render graph | `avis::graphics` | `AVIS_LIB` | `include/avis/graphics/resource.h`, `render_graph.h`, `render_pass_builder.h`, `resource_bag.h` ([10 §6.3](10-render-graph.md#63-barriers)) |
| The RHI's ray-query test shader | — (HLSL, `cs_6_6`) | `AVIS_TESTS` (`avis_test_shader`) | `tests/shaders/ray_query_test.cs.hlsl` |

## 1. Principles

- **Optional capability.** The capability gate ([09 §4.4](09-rhi.md#44-capability-gate)) doesn't change for the Workbench. `hardware_capabilities` gains `raytracing_tier`. An application that can't start without ray tracing sets `require_raytracing`, and `create` then fails with `unsupported_hardware` naming the missing feature (§2). The World doesn't set it: it reads `raytracing_tier` after `create`, reports it in `describe` and refuses every load without tier 1.1 ([05 §4](05-world.md#4-loading-a-run)), so a World on the wrong GPU is still listed and says why. With `gpu.adapter: auto` it prefers an adapter with tier 1.1 (`adapter_preference::prefer_raytracing`, [09 §4.5](09-rhi.md#45-adapter-selection)). The Workbench needs neither.
- **One view, one concern** (interface segregation, [09 §4.3](09-rhi.md#43-subsystem-views)). Everything ray-tracing-specific is in a new view, `rhi::ray_tracing`. Components that don't trace never see it; the World's acceleration scene takes it next to `resources`, `command_lists` and `queue<compute>`.
- **Mechanism, not policy.** The RHI builds what it's told from buffers the caller owns. Which tiles go into which structure, when to rebuild or refit, and how the lidar uses them is World code ([05 §5.4](05-world.md#54-gpu-acceleration-structures)).
- **Open for extension.** Ray-tracing pipelines, refits of deformable geometry or opacity micromaps can be added as new members of the view or new views later without changing existing ones.

## 2. Feature check

| Check | Query | Required when `require_raytracing` is set |
|---|---|---|
| Raytracing tier | `D3D12_OPTIONS5::RaytracingTier` | ≥ `D3D12_RAYTRACING_TIER_1_1` (inline ray queries) |
| Interfaces | `QueryInterface` | `ID3D12Device5` (already covered by `ID3D12Device10`), `ID3D12GraphicsCommandList4` (covered by `…List7`) |

```cpp
namespace avis::rhi
{
    enum class raytracing_tier : std::uint8_t { none, tier_1_0, tier_1_1 };

    struct hardware_capabilities
    {
        // … existing fields (09 §4.2) …
        raytracing_tier raytracing = raytracing_tier::none;
    };

    struct render_hardware_interface_configuration
    {
        // … existing fields …
        bool require_raytracing = false;    // the capability gate adds the §2 checks; adapter selection skips adapters without them
    };

    enum class adapter_preference : std::uint8_t { high_performance, prefer_raytracing };

    struct adapter_configuration
    {
        // … existing fields (09 §4.1) …
        adapter_preference preference = adapter_preference::high_performance;  // prefer_raytracing: the first adapter with tier 1.1
    };
}
```

**WARP** reports tier 1.1 on Windows 11 build 26300 (§2's note below), so on such a machine ray tracing is a capability of every adapter, software included, and the `[raytracing]` tests run on WARP as well as on the GPU.

The World reports the result in `world_describe.gpu` ([02 §5.2](02-communication.md#52-world_describe)).

**As implemented** (task 17.1):
- **The field** is `hardware_capabilities::raytracing`, of type `raytracing_tier` (with `to_string`), filled by the gate for every adapter whether or not ray tracing is required. A failed `D3D12_OPTIONS5` query is `none`.
- **The interfaces** need no query: `static_assert`s check that `ID3D12Device10` derives from `ID3D12Device5` and `ID3D12GraphicsCommandList7` from `…List4`.
- **The gate's row:** with `require_raytracing`, a tier below 1.1 fails the candidate with `capability gate: raytracing tier requires tier 1.1, the adapter reports <tier>`. The selector's failure message lists each candidate with that reason.
- **The preference** is `adapter_configuration::preference` (`high_performance` by default, or `prefer_raytracing`); 09 §4.5 has the rule.
- **WARP:** the WARP of Windows 11 build 26300 reports tier 1.1, as do both AMD adapters of the development machine. So WARP doesn't stop `require_raytracing`, and the `[raytracing]` tests may run on WARP in CI; whether its inline queries give the same hits is for task 17.4 to find out.

## 3. Acceleration structures

```cpp
namespace avis::rhi
{
    struct acceleration_structure_handle { /* generational index, like buffer_handle (09 §3) */ };

    enum class build_flags : std::uint8_t { prefer_fast_trace = 1, prefer_fast_build = 2, allow_update = 4, allow_compaction = 8 };

    struct triangle_geometry                         // one bottom-level geometry
    {
        gpu_address vertices; std::uint32_t vertex_count; std::uint32_t vertex_stride;   // f32x3 positions
        gpu_address indices;  std::uint32_t index_count;                                   // u32
        gpu_address transform = {};                  // optional 3×4 f32, applied at build
        bool opaque = true;
    };

    struct bottom_level_description { std::span<const triangle_geometry> geometries; enum_flags<build_flags> flags; };

    struct instance_description                      // one top-level instance, mirrors D3D12_RAYTRACING_INSTANCE_DESC
    {
        std::array<float, 12> transform;             // 3×4 row-major, run frame (04a §2.4)
        std::uint32_t instance_id;                   // 24 bits: the caller's id (tile index, entity index)
        std::uint8_t  mask;                          // visibility groups, own-vehicle masking (05 §5.4)
        acceleration_structure_handle bottom_level;
    };

    struct top_level_description { gpu_address instances; std::uint32_t instance_count; enum_flags<build_flags> flags; };

    struct build_sizes { std::uint64_t result, scratch, update_scratch; };   // each a multiple of acceleration_structure_alignment

    inline constexpr std::uint64_t acceleration_structure_alignment = 256;      // results and scratch
    inline constexpr std::size_t instance_size = 64;                            // one packed instance
    inline constexpr std::size_t instance_alignment = 16;                       // the instance array
    inline constexpr std::uint32_t maximum_instance_id = (1u << 24) - 1;

    class ray_tracing                                // subsystem view (09 §4.3)
    {
    public:
        explicit ray_tracing(render_hardware_interface& rhi);

        build_sizes sizes(const bottom_level_description& description) const;
        build_sizes sizes(const top_level_description& description) const;

        // Creates the result buffer (acceleration-structure state, default heap) and the SRV in the bindless heap.
        result<acceleration_structure_handle> create(std::uint64_t result_size, std::string_view name);
        void destroy(acceleration_structure_handle handle);          // deferred release (09 §23.8)

        bindless_index shader_resource(acceleration_structure_handle handle) const;   // for RaytracingAccelerationStructure
        gpu_address    address(acceleration_structure_handle handle) const;
        std::uint64_t  size(acceleration_structure_handle handle) const;
        std::uint64_t  compacted_size(acceleration_structure_handle handle) const;    // once the list that wrote it completed

        // Packs instances into caller-owned memory (usually an upload buffer's bytes) in the layout of
        // D3D12_RAYTRACING_INSTANCE_DESC, resolving each bottom level to its address; checks everything first
        result<void> write_instances(std::span<const instance_description> instances, std::span<std::byte> destination) const;
    };
}
```

**Recording.** `command_recorder<compute>` and `<graphics>` gain:

```cpp
void build(acceleration_structure_handle target, const bottom_level_description& description,
           gpu_address scratch, std::optional<acceleration_structure_handle> update_source = {});
void build(acceleration_structure_handle target, const top_level_description& description,
           gpu_address scratch, std::optional<acceleration_structure_handle> update_source = {});
void compact(acceleration_structure_handle target, acceleration_structure_handle source);
void write_compacted_size(acceleration_structure_handle source);   // resolved like timestamps, read with compacted_size
```

- **Barriers**: a build is followed by a UAV-class barrier on the result before it's used by a build or a trace. Enhanced barriers express it as `global_barrier { sync: BUILD_RAYTRACING_ACCELERATION_STRUCTURE → COMPUTE_SHADING, access: RAYTRACING_ACCELERATION_STRUCTURE_WRITE → _READ }` ([09 §10](09-rhi.md#10-barriers-rhibarriersh)). `access_states` names the states: `acceleration_structure_build`, `_build_input`, `_compute_read`, `_copy_source`, `_copy_destination` and `_postbuild_source`. Outside the render graph the caller records them.
- **In the render graph** ([10 §6.3](10-render-graph.md#63-barriers)), structures are an imported-only resource kind: `render_graph::import_acceleration_structure(name, ray_tracing, handle, initial, final)`, and on a pass `render_pass_builder::build(structure)` (a write) and `read(structure, acceleration_structure_read::compute_shader or build_input)`. The compiler places the barriers between them and the executor records them as global barriers; `resource_bag::srv` gives the structure's SRV.
- **Scratch and instance buffers** are ordinary buffers the caller owns (UAV usage, default heap for scratch; upload or default for instances).
- **Lifetime** follows the RHI's deferred-release rule: destroying a structure in use by the GPU releases it when the GPU is done.

**As implemented** (task 17.2, `rhi/ray_tracing.h`):
- **Flags and defaults:** `enum_flags` is the library's `avis::flags`. A `triangle_geometry` with `index_count` 0 is unindexed, and an `instance_description` defaults to the identity transform and mask `0xFF`.
- **Alignment:** `sizes` rounds the driver's prebuild sizes up to `acceleration_structure_alignment` (256), since drivers needn't report multiples of it. So `sizes(…).result` is always a valid `create` size, which `create` requires.
- **Memory:** a structure is a committed default-heap buffer with `RAYTRACING_ACCELERATION_STRUCTURE` and unordered access, in the undefined layout of enhanced barriers. Its SRV names the address and no resource.
- **The view** also has `size(handle)` and `write_instances(instances, destination) → result<void>`. `write_instances` packs the 64-byte `D3D12_RAYTRACING_INSTANCE_DESC`, resolves each bottom level's address and refuses a bad destination, id or handle before writing anything.
- **`compacted_size`** is 0 until a resolved `write_compacted_size` sets it (17.3).
- **Without tier 1.1,** `create` fails with `unsupported_hardware`; `sizes` and `write_instances` assert.

**As implemented** (task 17.3, `rhi/command_list.h`):
- **The recorders:** the four calls are on compute and graphics recorders, with the signatures above.
- **`write_compacted_size`** can't use a query heap: D3D12 writes post-build info only to GPU memory with unordered access.
  - **Slots:** the RHI keeps 64 Ki slots of 8 bytes on the GPU and a readback copy. Each structure leases a slot from `create` until its deferred release.
  - **What it records:** barriers, the emit into the structure's slot, and a copy into the readback buffer. `compacted_size` reads that copy once the list completed, as for timestamps.
  - **The limit:** at most 65,536 structures are alive at once (`out_of_memory` beyond).
- **Barriers:** 09 §10's enums gained the ray-tracing sync bits (`raytracing`, `build_…`, `copy_…`, `emit_…_postbuild_info`) and accesses (`raytracing_acceleration_structure_read`, `_write`).
  - **Named states:** `access_states` names the six an acceleration structure goes through: `acceleration_structure_build`, `_build_input`, `_compute_read`, `_copy_source`, `_copy_destination` and `_postbuild_source`.
  - **Who records them:** callers, in global barriers. The RHI tracks no state.
- **Checks:** misuse isn't recorded, as for every recording call (09 §7).
  - **Always:** a null or unaligned scratch address (256) or instance array (16); an update without `allow_update`; a compaction into its own source; a stale handle.
  - **Debug builds only:** a target smaller than the description's prebuild size.

**In the render graph** (task 17.5, [10 §6.3](10-render-graph.md#63-barriers)): structures are imported, never transient. A pass declares a build or a read, and the compiler places the global barriers above between them, so callers don't record them inside the graph. The graph doesn't track a build's scratch and instance memory.

## 4. Use in shaders

A compute pipeline binds a top-level structure through its bindless SRV index (`ResourceDescriptorHeap[index]` as `RaytracingAccelerationStructure`, SM 6.6) and traces with `RayQuery<RAY_FLAG_CULL_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES>`. The hit's `CommittedInstanceID()` and `CommittedPrimitiveIndex()` give the caller's id and triangle index, from which the shader reads per-face attributes (class, reflectivity) in a bindless buffer. Shaders are compiled offline with DXC to `cs_6_6` like every other shader ([18](18-graphics-shaders-and-pipelines.md)).

**As implemented** (task 17.4): the shader side needs nothing new in the RHI.
- **Binding:** an ordinary root signature (09 §12.1) is directly indexed, so `ResourceDescriptorHeap[index]` reaches the TLAS through the SRV `create` made (`shader_resource`). Root constants carry the index, like any other bindless index.
- **State:** the caller's global barrier into `access_states::acceleration_structure_compute_read` (§3) is all a query needs.
- **The test shader:** `tests/shaders/ray_query_test.cs.hlsl` traces one ray per thread and writes t, instance id, primitive index and hit. Its results match the expected hits on the RX 7800 XT and on WARP (Windows 11 build 26300), masks included.

## 5. Determinism

DXR specifies ray-triangle tests as watertight, not bit-exact, and **builds are driver-specific**, so which of two equidistant triangles a query commits, and the last bits of a hit distance, can differ between GPUs and drivers. GPU lidar samples are therefore deterministic for the **same GPU and driver** only ([03 §6](03-simulation-core.md#6-determinism-rules)). Even there, repeatability is an **assumption** (A-93), not a guarantee of the API: the World builds from the same inputs in the same order (id order) and expects the same structures and hits, and a test checks it (§6).

**As implemented** (task 17.6): `test_rhi_ray_tracing_repeatability.cpp` passes on the RX 7800 XT (driver 32.0.32029.2010) and on WARP, two fresh devices each. Its log names the GPU, the driver (`hardware_capabilities::driver_version`) and the hash. The two adapters' hashes differ, with the same number of hits, which is the driver dependence this section describes. Until the synthetic test world exists (task 18.9), the test traces the two-tile test pack.

## 6. Testing

- Unit tests (GPU, skipped without tier 1.1): build a BLAS of two triangles and a TLAS of two instances, trace known rays in a compute shader, check hit distances, instance ids and primitive indices; update and compaction round trips; deferred release under the debug layer.
- Render-graph tests: the barriers between builds and reads, and the same rays traced through a graph.
- Repeatability (A-93): build and trace the synthetic test world's tiles ([13 §6](13-build-and-quality.md#6-testing-strategy)) twice, in two fresh devices, and compare the hashes of the hits; a mismatch fails the test and means GPU lidar isn't deterministic on that driver.

**As implemented** (task 17): `tests/test_rhi_ray_tracing.cpp`, `test_render_graph_acceleration_structures.cpp` and `test_rhi_ray_tracing_repeatability.cpp`, 26 test cases, sharing the scene in `tests/helpers/ray_tracing_scene.h`. They pass on the RX 7800 XT and on WARP, the GPU tests under GPU-based validation with no debug-layer warnings. Until the synthetic test world exists (task 18.9), the repeatability test traces the two-tile test pack.
- The World's lidar tests compare `raycast_mesh` against the CPU BVH ([05 §5.3](05-world.md#53-cpu-bvh)) on the synthetic test world: hit positions within 1 mm, same face where no tie exists.
