# 13 — Build, Tooling & Quality

## 1. Toolchain
| Item | Choice |
|---|---|
| OS | Windows 11 24H2+ x64 |
| Compiler | MSVC (Visual Studio 2022 17.12+ or newer), `/std:c++latest` until C++23 is fully exposed as `/std:c++23` |
| Build | CMake ≥ 3.30, Ninja Multi-Config generator (VS generator supported) |
| Windows SDK | ≥ 10.0.26100 |
| Shader compiler | DXC from `tools/dxc` (pinned) |
| Qt | 6.11.1 (MSVC 2022 x64 kit) |
| Python | ≥ 3.14 with `uv` (also needed by the shader build, §3) |

Compiler flags: `/W4 /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor /fp:precise /EHsc`. Warnings are errors in CI (`/WX`) for Avis code, not for `external/`. Release builds add `/O2 /GL` with `/LTCG`, and debug info (`/Zi`) is always generated.

## 2. CMake structure
```
CMakeLists.txt                  # project, options, Qt find, add_subdirectory(external, lib, apps, tests)
cmake/
  AvisShaders.cmake             # avis_add_shaders()
  WinDeployQT.cmake             # existing
  AvisWarnings.cmake
external/CMakeLists.txt         # vendored dependencies (EXCLUDE_FROM_ALL)
lib/avis/CMakeLists.txt         # AVIS_LIB: the single Avis library target (all library features)
apps/workbench/CMakeLists.txt  # AVIS_WORKBENCH (Qt, AVIS_LIB)
apps/world/CMakeLists.txt       # AVIS_WORLD and AVIS_WORLD_COMPONENTS (AVIS_LIB, AVIS_SHADER_LOADING; AVIS_WORKBENCH_RENDERING from milestone 2)
apps/driver_host/CMakeLists.txt # AVIS_DRIVER_HOST and AVIS_DRIVER_HOST_COMPONENTS (AVIS_LIB, AVIS_APPLICATION; models built in)
apps/stepper/CMakeLists.txt     # AVIS_STEPPER (headless lockstep CLI for tests, AVIS_LIB)
apps/shared/CMakeLists.txt      # AVIS_YAML_READING (typed YAML reads, AVIS_LIB + yaml-cpp), AVIS_SHADER_LOADING (shader manifest parser) and AVIS_APPLICATION (the headless applications' processes)
tests/CMakeLists.txt            # AVIS_TESTS (Catch2)
```

### 2.1 Library targets
All Avis library features build into **one CMake target, `AVIS_LIB`** (a static library defined in `lib/avis/CMakeLists.txt`). Within it there are no per-feature sub-targets or object libraries; the applications' component object libraries (§2.1.1) are separate targets. Features are separated by **namespace and directory**, not by CMake target.

`AVIS_LIB` links: stdexec, asio, spdlog, zenoh-cpp/zenoh-c, EnTT, Eigen, fastgltf, simdjson (for Avis's glTF extensions, 08 §5), yaml-cpp, xxHash, D3D12MemoryAllocator, `d3d12.lib`, `dxgi.lib`, `dxguid.lib`. Public include directory: `include/`. Dependencies no public header includes are `PRIVATE`: D3D12MemoryAllocator (and through it `d3d12.lib`, `dxgi.lib`, `dxguid.lib`), fastgltf, simdjson, yaml-cpp. A static library's private dependencies still reach the executables as link-only ones. `AVIS_TESTS` links them directly where white-box tests include private headers (`lib/avis/rhi/d3d12/` needs D3D12MemoryAllocator).

spdlog is linked `PUBLIC`, because `include/avis/log.h` exposes `spdlog::logger`. yaml-cpp and fastgltf are linked `PRIVATE`: no public Avis header includes them, so applications and tests don't inherit their include paths. An application that parses its own YAML (`workbench.yaml`, `world.yaml`, `driver_host.yaml`, [01 §7](01-system-architecture.md#7-configuration)) links `yaml-cpp::yaml-cpp` itself. The applications' readers share `AVIS_YAML_READING` (`apps/shared/yaml_reading/`: typed reads whose errors carry the position and the key path, durations and sizes), which links yaml-cpp publicly. In the Workbench only the application target uses it (its `configuration/` and `fonts/` readers, compiled by the tests too), and `AVIS_SHADER_LOADING` does for the shader manifest ([12 §10](12-workbench.md#10-shader-loading)); the World's configuration (`world.yaml`) uses it too. The Workbench's Qt-free libraries (rendering, representation, simulation) take loaded settings, and a configure-time check rejects a yaml-cpp link there.

| Feature | Namespace | Location | Document |
|---|---|---|---|
| Error type, logging, enum flags, virtual clock, FSM | `avis`, `avis::log` | `include/avis/*.h` | [01 §6](01-system-architecture.md#6-error-handling-policy), [03](03-simulation-core.md) |
| Library runtime | `avis` | `include/avis/runtime.h` | [14](14-library-runtime.md) |
| Thread pool, parallel scheduler backend (independent) | `avis::threading` | `include/avis/threading/` | [06](06-thread-pool.md), [15](15-parallel-scheduler.md) |
| Async IO | `avis::io` | `include/avis/io/` | [07](07-io-layer.md) |
| Networking (Zenoh wrapper, framing, protocol messages, sensor payload codecs) | `avis::network`, `avis::network::protocol` | `include/avis/network/` | [02](02-communication.md), [02a](02a-world-host-protocol.md) |
| Frames, datum, quadtree, anchors | `avis::geo` | `include/avis/geo/` | [04a §4](04a-mesh-world.md#4-avisgeo) |
| World asset pack reader | `avis::world_asset` | `include/avis/world_asset/` | [04a §6](04a-mesh-world.md#6-world-asset-pack) |
| Simulation time, clock state, run-file model, parameter schemas | `avis::simulation` | `include/avis/simulation/` | [03](03-simulation-core.md), [04](04-scenario-and-dataset.md) |
| Sequence-pack readers (used by the World and tests) | `avis::dataset` | `include/avis/dataset/` | [04 §4](04-scenario-and-dataset.md#4-sequence-pack-format) |
| Scene, components, scene graph, assets, snapshots | `avis::scene`, `avis::scene::components` | `include/avis/scene/` | [08](08-scene-management.md) |
| RHI (public API; D3D12 implementation private), ray tracing | `avis::rhi` (`avis::rhi::d3d12` internal) | `include/avis/rhi/`, `lib/avis/rhi/d3d12/` | [09](09-rhi.md), [19](19-rhi-ray-tracing.md) |
| Render graph | `avis::graphics` | `include/avis/graphics/` | [10](10-render-graph.md) |

Sources mirror the headers under `lib/avis/<feature>/`.

### 2.1.1 Other targets
| Target | Kind | Namespace | Links | Document |
|---|---|---|---|---|
| `AVIS_WORKBENCH` | executable | `avis::workbench` | `AVIS_LIB`, `AVIS_SHADER_LOADING`, Qt | [12](12-workbench.md), [11](11-renderer.md) |
| `AVIS_WORLD` | console executable `avis_world.exe` in `<bin>/world/`, with its `world.yaml`, shaders and logs | `avis::world` | `AVIS_WORLD_COMPONENTS` (`AVIS_LIB`, `AVIS_APPLICATION`, `AVIS_SHADER_LOADING`, `AVIS_YAML_READING`); `AVIS_WORKBENCH_RENDERING` for camera sensors | [05](05-world.md) |
| `AVIS_SHADER_LOADING` | static library (applications only) | `avis::shader_loading` | `AVIS_LIB`, `AVIS_YAML_READING` | [12 §10](12-workbench.md#10-shader-loading) |
| `AVIS_YAML_READING` | static library (applications only) | `avis::yaml_reading` | `AVIS_LIB`, yaml-cpp (public) | §2.1 |
| `AVIS_APPLICATION` | static library (the World and the Driver Host only) | `avis::application` | `AVIS_LIB`, `AVIS_YAML_READING` (both public), dbghelp | Command line, the configuration's common sections, crash handler, stop signal: [05 §12](05-world.md), [05a §10](05a-driver-host.md#10-configuration-and-cli) |
| `AVIS_DRIVER_HOST` | console executable `avis_driver_host.exe` in `<bin>/driver_host/`, with its `driver_host.yaml` and logs | `avis::driver_host` (models in `avis::driver_host::models::*`) | `AVIS_DRIVER_HOST_COMPONENTS` (`AVIS_LIB`, `AVIS_APPLICATION`, `AVIS_YAML_READING`) | [05a](05a-driver-host.md) |
| `AVIS_STEPPER` | executable (headless test CLI) | `avis::stepper` | `AVIS_LIB` | §6 |
| `AVIS_TESTS` | executable | test code | `AVIS_LIB`, `AVIS_WORKBENCH_RENDERING`, Catch2; the World's and Driver Host's components through object libraries of their apps | §6 |

**No plug-in SDK.** Driving models are compiled into the Driver Host (D-217), so the iteration-1 `AVIS_DRIVER_SDK` and `AVIS_PLUGIN_EXAMPLE_*` targets are gone. A model is a directory under `apps/driver_host/models/` added to `AVIS_DRIVER_HOST`'s sources; the registry collects it ([05a §3](05a-driver-host.md#3-model-registry)).

**Testable applications.** `AVIS_WORLD` and `AVIS_DRIVER_HOST` each build their components as an object library (`AVIS_WORLD_COMPONENTS`, `AVIS_DRIVER_HOST_COMPONENTS`) that the executable and `AVIS_TESTS` link, as the Workbench does with its Qt-free libraries, so components are tested against the fakes of §6 without the executable's `main`.

### 2.2 Options
Options declared in the root `CMakeLists.txt`. Each component has an *include* switch (are its targets generated at all) and a *build* switch (are they part of the default `all` build):

| Option | Default | Effect |
|---|---|---|
| `AVIS_INCLUDE_APPS` | ON | Generates the application targets (`add_subdirectory(apps)`): the subdirectories listed in `apps/CMakeLists.txt`. Today that's only `workbench`; the World, the Driver Host and the stepper are added there as they're built. |
| `AVIS_BUILD_APPS` | ON | Builds the application targets by default. If OFF, the targets are generated but built only on request. **Declared but not wired up yet:** nothing reads it. |
| `AVIS_INCLUDE_TESTS` | ON | Generates `AVIS_TESTS` (`add_subdirectory(tests)`) |
| `AVIS_BUILD_TESTS` | **OFF** | Builds the unit tests by default. **Declared but not wired up yet:** nothing reads it, so the tests build whenever `AVIS_INCLUDE_TESTS` is ON. |

Wiring the two *build* switches up means marking the targets `EXCLUDE_FROM_ALL` when the switch is OFF (for example `set_target_properties(AVIS_TESTS PROPERTIES EXCLUDE_FROM_ALL $<NOT:$<BOOL:${AVIS_BUILD_TESTS}>>)`, or passing `EXCLUDE_FROM_ALL` to `add_subdirectory`).

Qt 6.11 is found with `find_package(Qt6 … REQUIRED)` **before** these options are evaluated, so every configure needs Qt, even with `AVIS_INCLUDE_APPS=OFF`. Making Qt optional for library-and-test builds (moving `find_package(Qt6)` under `if(AVIS_INCLUDE_APPS)`) is needed for CI runners without Qt (§10).

Planned options, not in `CMakeLists.txt` yet:

| Option | Default | Effect |
|---|---|---|
| `AVIS_SHADER_DEBUG` | ON in Debug | `-Zi -Qembed_debug -Od` for DXC (§3) |
| `AVIS_ENABLE_ASAN` | OFF | `/fsanitize=address` on Avis targets |

There are no per-application switches: the Workbench, World, Driver Host and stepper are all covered by `AVIS_INCLUDE_APPS` / `AVIS_BUILD_APPS`.

## 3. Shader build pipeline
`avis_add_shaders(TARGET <target> SOURCES <files> OUTPUT_DIRECTORY <directory> [DEFINES …] [INCLUDE_DIRECTORIES …])`. Shaders are application data: the Workbench calls it with `OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin/data/shaders/workbench` and `INCLUDE_DIRECTORIES data/shaders/workbench/include` ([11 §13](11-renderer.md#13-shaders-location-and-build)). The World calls it for its lidar shaders (`data/shaders/world/`, [19 §4](19-rhi-ray-tracing.md#4-use-in-shaders)) and deploys a copy of the renderer's shaders for camera sensors. The Avis library contains no shaders.
- Each `.hlsl` file declares its entry points in a header comment, parsed by the CMake function:
  ```hlsl
  // @avis-shader entry=main stage=cs
  // @avis-shader entry=vertex_main stage=vs  entry=pixel_main stage=ps  permutations=ALPHA_MASK
  ```
  `stage` belongs to the `entry` before it. `permutations` (comma-separated) applies to every entry of its line: each entry is compiled once without them and once per permutation, with that name defined. A malformed comment, or a source without one, fails the configure step with the file and line.
- DXC command per entry and permutation:
  `dxc -T <stage>_6_6 -E <entry> -HV 2021 -enable-16bit-types -WX -O3 -I data/shaders/workbench/include [-D…] -Fo <directory>/<name>.<entry>[.<permutation>].<stage>.cso -Fre <reflection directory>/<name>.<entry>[.<permutation>].<stage>.ref -Qstrip_reflect`
  In debug: `-Zi -Qembed_debug -Od -Fd <directory>/pdb/` instead of `-O3`. `-Fd` is debug-only because DXC rejects it without debug info.
  The permutation appears in lower case in the id and the file name (`gbuffer.vertex_main.alpha_mask.vs`), and its name is the define (`ALPHA_MASK`).
  `-Qstrip_reflect` keeps the deployed `.cso` files small; `-Fre` writes the reflection to a separate file in the build tree (`<current binary dir>/shaders/<target>/reflection/`), which is never deployed.
- Dependency tracking via depfiles (Ninja `DEPFILE`), so header changes recompile the dependent shaders. DXC's `-MD`/`-MF` compile nothing and name the source as the depfile's target, which Ninja would treat as always dirty. So each shader's command runs `dxc -M -MF` first, then a `cmake -P` step (`AvisShaders.cmake` in script mode) rewrites the target to the `.cso`, then the compile.
- The configure step fails with what to install when `uv` or `tools/dxc` (`dxc.exe`, `dxcompiler.dll`) is missing. The manifest step is a custom target `<target>_shaders` that `<target>` depends on; one call per target.
- **Shader list.** At configure time, `avis_add_shaders` writes `<binary dir>/shaders/<target>/shaders.yaml` with `file(GENERATE)`: one entry per compiled shader with its id, stage, entry, defines, `.cso` path and reflection path (`avis_shader_list: 1`).
- **Manifest.** A final custom command writes `<directory>/manifest.yaml` with the `shader-manifest` command of `tools/data-trace`:
  ```
  uv run --project ${CMAKE_SOURCE_DIR}/tools/data-trace dt shader-manifest <list> --output <directory>/manifest.yaml --dxc ${CMAKE_SOURCE_DIR}/tools/dxc/bin/x64
  ```
  It runs after every shader of the target (`DEPENDS` on the `.cso` and `.ref` files and the list), with `WORKING_DIRECTORY` in the build tree, because data-trace writes its `debug.log` to the current directory.
  - Per shader it writes id, file (relative to the manifest), stage, entry, defines, the xxh3 hash of the `.cso` (`xxhash` package), and the `bindings` read from the reflection file ([18 §6](18-graphics-shaders-and-pipelines.md#6-reflection-data-sources)): constant buffers with their size, buffers bound by register, and samplers bound by register. Resources accessed through `ResourceDescriptorHeap` aren't in the reflection and need nothing.
  - The reflection is read through `dxcompiler.dll` from `tools/dxc` with `ctypes` (`IDxcUtils::CreateReflection`, `ID3D12ShaderReflection`), so the tool and the shaders always use the same DXC.
  - **Build errors:** a binding no root signature can provide (a texture, typed buffer or array bound by register, an append/consume buffer) fails the build with the shader id, the resource name and its register. So does a duplicate id or a `.cso` outside the manifest's directory.
  - The manifest is only rewritten when its content changes, so an unchanged manifest doesn't trigger the deployment steps that depend on it.
  - Format `avis_shader_manifest: 2` (version 1 had no `bindings`). YAML rather than JSON, because yaml-cpp is already a dependency. The application reads it at runtime: the Workbench parses it into a `graphics::shader_manifest` ([12 §10](12-workbench.md#10-shader-loading)); the library has no parser for this format.
  - Code: `tools/data-trace/src/data_trace/shaders/` (`manifest.py`, `bindings.py`, `dxc_reflection.py`), tests in `tools/data-trace/tests/shaders/`, including probe shaders compiled with `tools/dxc`.
- The Qt-side shaders (`data/shaders/workbench/qt/*.vert|frag`) keep using `qt_add_shaders`. Qt compiles them to `.qsb`.
- Deployment: the compiled `data/shaders/workbench/` directory (from the build output) is copied next to the executable by the install/deploy step, together with the other runtime data (`data/assets/`).

## 4. Dependency management
- Vendored sources live in `external/<name>-<version>/` with pinned versions. Each gets an entry in `external/README.md` with its version, licence and upstream URL.
- **zenoh-c** needs Rust to build from source. Iteration 1 vendors the **prebuilt release** of zenoh-c (DLL + import lib + headers) plus header-only **zenoh-cpp**, both **1.10.2** (`external/zenoh-c-1.10.2/`, `external/zenoh-cpp-1.10.2/`; the versions must match, and `lib/avis/network/zenoh_glue.h` checks it). The prebuilt Windows package has the `shared-memory` and `unstable` features ([02 §2.1](02-communication.md#21-shared-memory)). `external/CMakeLists.txt` declares `zenohc::lib` (an `IMPORTED` shared library) and `zenohcxx::zenohc` (`INTERFACE`); `AVIS_LIB` links the latter `PRIVATE`, and only private sources include it. The DLL is copied next to each executable by `avis_deploy_runtime_dependencies(<target>)` (`cmake/AvisRuntimeDependencies.cmake`), a post-build step that every executable target calls (`AVIS_TESTS`, `AVIS_WORKBENCH`, and later `AVIS_WORLD`, `AVIS_DRIVER_HOST`, `AVIS_STEPPER`).
- **Jolt is no longer a dependency** (D-211): Avis ships no physics engine. **H3** was unused and is removed from `external/` (D-203, task 16.2).
- **QOI** is implemented in `avis::network` from its one-page specification; nothing is vendored.
- **xxHash** is vendored, built as a static library through upstream's CMake (`xxHash::xxhash`), and used for every xxh3 hash on the C++ side, so C++ and the Python tools (`xxhash` package) produce identical values. The shader manifest's hashes are computed in Python by `dt shader-manifest` (§3).
- **CRC-32** (IEEE 802.3 polynomial, as `zlib.crc32` in Python) for the `.avs` record index is a small table-driven function in `AVIS_LIB` (`include/avis/dataset/crc32.h`). It needs no dependency.
- **fastgltf** brings simdjson. That JSON parser is internal to glTF loading (glTF is a JSON format) and isn't used for any Avis file format: Avis's own files are YAML or binary.
  - Unless a `simdjson::simdjson` target already exists, fastgltf 0.9.1 **downloads** the simdjson 4.6.11 single-header amalgamation from GitHub at configure time, into its own source tree (`external/fastgltf-0.9.1/deps/simdjson`). That breaks offline builds and modifies a vendored directory. So simdjson is vendored too, as the full source tree `external/simdjson-4.6.11/`. `external/CMakeLists.txt` adds it with `add_subdirectory` (static, `SIMDJSON_DEVELOPER_MODE=OFF`, `SIMDJSON_INSTALL=OFF`) **before** `add_subdirectory(fastgltf-0.9.1)`, so simdjson's own `simdjson::simdjson` target exists and fastgltf links it instead of downloading.
  - Options: `FASTGLTF_COMPILE_AS_CPP20=ON`, `FASTGLTF_ENABLE_INSTALL=OFF`; tests, examples and docs stay off (their defaults).
- **spdlog** is built as a compiled static library (`spdlog::spdlog`) with `SPDLOG_USE_STD_FORMAT=ON`, so Avis uses `std::format` only and the bundled fmt isn't compiled. `SPDLOG_INSTALL=OFF`, `SPDLOG_BUILD_EXAMPLE=OFF`.
- **yaml-cpp** is built as a static library (`yaml-cpp::yaml-cpp`) with `YAML_CPP_BUILD_TOOLS=OFF`, `YAML_CPP_BUILD_CONTRIB=OFF`, `YAML_CPP_BUILD_TESTS=OFF`, `YAML_CPP_INSTALL=OFF`, `YAML_CPP_FORMAT_SOURCE=OFF`, `YAML_BUILD_SHARED_LIBS=OFF`. `YAML_MSVC_SHARED_RT` stays `ON` (`/MD`), matching the rest of the build.
- Third-party option values are set in `external/CMakeLists.txt` right before the matching `add_subdirectory`, as is already done for Eigen and EnTT.
- **Configure-time downloads that remain.** A fresh configure still needs the network: `external/stdexec`'s own `CMakeLists.txt` downloads `RAPIDS.cmake` and `execution.bs` with `file(DOWNLOAD)` and pulls rapids-cmake, CPM and icm, and Catch2 comes through `FetchContent` (§6). Once a build folder is populated, re-configuring with `-DFETCHCONTENT_FULLY_DISCONNECTED=ON` works offline. A fully offline fresh configure needs Catch2 vendored and stdexec added through a plain `INTERFACE` target instead of its own CMake project.
- Qt is deployed with the existing `WinDeployQT.cmake`.
- Python tools use `uv` lockfiles (`uv.lock`), with one project per tool under `tools/`.

## 5. Python tools
| Tool | Path | Purpose |
|---|---|---|
| `data-trace` | `tools/data-trace` (existing) | Packing recordings into sequence packs with the ingest adapters (`kitti360`, `raw_files`) and the canonical recording ([04 §5](04-scenario-and-dataset.md#5-packer-and-ingest-toolsdata-trace), [04b §2](04b-world-conversion.md#2-ingest)); `dt shader-manifest` writes the shader manifest during the build (§3); `dt font-atlas` bakes the label font ([08 §8.1](08-scene-management.md#81-labels)) |
| `world-builder` | `tools/world-builder` | The conversion of a canonical recording into a world asset pack: plan step, stages, pack writer, the `avis_world.geo` twin of `avis::geo` ([04b](04b-world-conversion.md)). Heavy dependencies (Open3D or VDBFusion, GTSAM, KISS-ICP, pyproj, segmenters) are allowed here only (D-254). Commands (`uv run` in `tools/world-builder`): `avis-world plan <configuration>` prints what each stage will do; `avis-world build <configuration> --output <worlds root>/<world id> [--threads N]` builds and writes the pack; `avis-world inspect <pack>` is `avis-pack-inspect`. Scripts: `scripts/make_golden_vectors.py` and `scripts/make_synthetic_world.py`, each with `--check`. |
| `avis-pack-inspect` | `tools/world-builder` (second entry point; data-trace can't depend on the world builder's readers) | Print a pack's or world asset pack's manifest, verify hashes, dump records, export a frame or tile to PNG/PLY/glTF for checking. *As implemented (task 18.10), for world asset packs:* the manifest's summary, per-tile quality, every tile file's hash against the index, files outside the index, faces per class and `filled` faces, actors and routes; `--export z/x/y [--lod L] --output file.ply\|.glb` writes one tile. Exit 1 when a check fails. Sequence packs aren't inspected yet. |
| `avis-hashdiff` | `tools/avis-hashdiff` | Compare two `--record-hashes` outputs and report the first diverging step (determinism checks) |

> **As implemented** (task 21.2): `avis-hashdiff` is a second entry point of `data-trace` (`tools/data-trace/src/data_trace/hashdiff/`, `uv run avis-hashdiff <run-a> <run-b> [--camera-and-lidar compare|ignore]`), not a project of its own. A run is a hash file or a directory of them, paired by file name; per process it reports `identical` or the first differing line (item, both hashes, the item's kind), noting when it's a sample, which is comparable only on the same GPU and driver. Exit 0 identical, 1 different, 2 an error.

Tools follow the existing `data-trace` layout (`pyproject.toml`, `src/<package>`, `tests/`, `uv_build` backend) and use `pytest`. They're not embedded in the applications (idea.md: no scripting role).

## 6. Testing strategy
| Level | Scope | Tooling |
|---|---|---|
| Unit | runtime, thread pool, parallel scheduler backend, IO, FSM, virtual clock, scene graph, snapshot buffer, render-graph compiler (null RHI), serializer, scenario validation, sequence-pack readers, the KTX2 reader (valid BC7/BC5/BC4 files with mips; refused supercompressed, Basis Universal and truncated ones) | Catch2, `AVIS_TESTS` |
| GPU integration | RHI resource and barrier smoke tests, small render-graph executions with readback, GTAO/TAA shader unit tests on synthetic inputs | Catch2 tag `[gpu]`, skipped when the capability gate fails |
| Golden image | Render a fixed scenario frame (fixed camera, TAA off, fixed exposure) and compare to a reference PNG with a perceptual threshold (FLIP/PSNR). The golden images are produced with the renderer's own screenshot capture (11 §12.1), so that path is exercised too. | `[gpu][golden]`, references in `tests/data/golden/` |
| Screenshot | The viewport capture equals a direct readback of `ldr_color` byte for byte; a custom-resolution capture has the requested size, its 8-sample accumulation is stable across runs, and its mean luminance matches the viewport capture within a tolerance; the PNG text chunks hold the expected metadata; requests over the size or VRAM limit are refused with a message | `[gpu]` |
| Protocol (Workbench ↔ World) | The lockstep coordinator and scene stream against a **fake World** in-process over a Zenoh loopback session: scouting and `describe` of Worlds and hosts, `connect` (including `busy`), the load order (World, then hosts, then step 0; `not_ready` before), retries with stream re-publication, `out_of_order`, per-source ranges and lidar ranges arriving before or after the reply, `stream_incomplete`, liveliness loss, `host_unresponsive` and a retry that re-sends only the silent host's phase. **Inactivity timeout:** a fake World that waits 20 s for a host while sending `world_status` doesn't pause; one that goes silent pauses after `communication_timeout`. | Catch2 |
| Protocol (World ↔ host) | The World's host coordinator against a **fake host**, and the Driver Host's service against a fake World: two phases in order, host-index ordering of replies, cached phase results on retry, validation of reported states (`host_fault`), `register_vehicle` and `subscribe` only during load, refused privileged requests, `ideal_objects` request indices and published answers | Catch2 |
| World components | The step executor with `fake_host_channel` and `recording_scene_sink` ([05 §2.2](05-world.md#22-components-and-dependencies)); the active-set rule; the CPU BVH and its tie-break; the `ground` rule (bridges, `no_ground`); contacts (tolerance, kerb, start/end events, drivable area); actor interpolation; sensor-model conformance (every registered model: same inputs → same bytes, effective-parameter reporting) | Catch2, `[gpu]` for lidar and cameras |
| Model conformance | Every registered driving model against `fake_world`, twice with the same seed: the contract of [05a §2.1](05a-driver-host.md#21-narrow-interfaces-for-models) and bit-identical outputs; the parameter schema parses | Catch2 |
| Determinism | Run a scenario headless twice (World + Driver Host + the stepper) and compare `--record-hashes` per process; camera and lidar hashes compared on the same GPU and driver only | CTest script + `avis-hashdiff` |
| Model fault | A test model that throws, returns errors, dereferences null, reports a NaN pose or a time other than `t_k`, or sleeps: the Driver Host reports `host_fault`, the World pauses the run, the Workbench shows a marker; after an SEH fault the instance is abandoned and a reload creates a fresh one. **Debug mode:** with `--debug`, a host frozen longer than the timeouts and Zenoh's default lease completes without a pause. | CTest + stepper |
| Geo | `avis::geo` and `avis_world.geo` against the shared golden vectors ([04a §4](04a-mesh-world.md#4-avisgeo)) | Catch2 + pytest |
| Conversion | The world builder's degraded variants on a short KITTI-360 window, the plan step's fallbacks, determinism regardless of thread count, and C++ tests reading its output tiles and manifest ([04b §11](04b-world-conversion.md#11-configuration-and-testing-with-kitti-360-alone)) | pytest + Catch2 |
| Python | Packer on synthetic mini-sequence fixtures (training and test split), blob files and lidar channels, rig files, and a format round trip with the C++ reader | pytest + Catch2 |

**Synthetic test world.** `tests/data/worlds/synthetic/` is a small world asset pack ([04a §6](04a-mesh-world.md#6-world-asset-pack)) made for tests: a few leaf tiles in one anchor cell with road, a kerb, a wall, a bridge deck over a road and a hole in the mesh, two recorded actors and a stationary one, a route and two spawns. Every face has a class and a reflectivity, and each class a small procedural texture, so the manifest lists every capability (`textures`, `semantics`, `reflectivity`, `recorded_actors`, `stationary_actors`) and every sensor model can run on it ([02a §4.2](02a-world-host-protocol.md#42-sensor-models)). It's written by a world-builder test (`tools/world-builder/tests/test_synthetic_world.py`) from procedural geometry, so it needs no dataset, and checked in with its manifest hash; regenerating it must give the same bytes ([04b §10](04b-world-conversion.md#10-determinism-and-repeatable-builds)), which the test checks. The World's component and protocol tests, the `ground` and contact tests, the lidar tests ([19 §6](19-rhi-ray-tracing.md#6-testing)), the C++ pack-reader tests and the determinism test (§10) use it. As implemented (task 18.9): `tools/world-builder/scripts/make_synthetic_world.py` writes it and the test runs its `--check`. In milestone 1 it has no textures, so `textures` isn't listed until task 22. Its manifest records `uv.lock`'s hash, so a dependency change means regenerating it.

A small **headless stepper** (`apps/stepper`, a CLI) implements the Workbench side of the protocol without UI or rendering: it binds a World and hosts, loads run files and steps them. It's used for determinism tests and CI.

> **As implemented** (task 21.1): `avis_stepper --scenario <file> [--world <id>] [--host <scenario id>=<process id>]... [--steps N | --until-marker <kinds>] [--connect <endpoint>]... [--configuration stepper.yaml] [--record-hashes <file>] [--log-level <level>]`. It links the Workbench's `AVIS_WORKBENCH_SIMULATION` and reuses its connection thread for binding, `open_run_provider::make_settings` for the protocol mapping, `network_run` (coordinator, scene stream, sensor observer, watches), the tick controller at `max` and the scene applier, so it runs what the Workbench runs. It stops at the end of data, after `N` committed steps or at the first `--until-marker` marker (the scenario's `pause_on` is ignored), then unloads. Exit codes: 0 done, 2 command line, 3 startup, 4 not bound, 5 load refused, 6 fault, 7 lockstep failure. Its `--record-hashes` file has, per committed step, the applied stream messages (`stream`, `{source}/{channel}`), every observed lidar's samples (`sample`, `{host}/{sensor}`) and the `step_result` without timings (`reply`). Tests: `[stepper]`, against the fake World and a fake host.

> **As implemented** (task 21.3): the system tests are Python scripts in `tests/system/`, registered with CTest by `tests/system/CMakeLists.txt` (only when `uv` is found). They run in `tools/data-trace`'s uv project, so they call `avis-hashdiff` directly. `avis_system.py` starts the World, a Driver Host and the stepper as processes on loopback, with ports picked per run, multicast scouting off and a configuration written per process. Each run's directory under `<build>/system_tests/` keeps every configuration, output, log and hash file. Processes are stopped by their stop event and put in a job object, so a timed-out test leaves none behind. Exit code 77 skips a test (`gpu_unsupported`, a missing world). The labels are `system`, `gpu` and `local`: `ctest --test-dir <build>/tests -L system`. `system_determinism_synthetic` runs the synthetic world three times, the third with the host started first and sleeping before each observe, and finds every process's file identical. `system_determinism_kitti360` runs the first KITTI-360 world's whole drive twice; it is local only and disabled in Debug builds. The Driver Host's test-only parts (`driver_host.yaml`'s `testing` section, then task 21.4's fault models) need the CMake option `AVIS_BUILD_TEST_MODELS` (ON), declared in `apps/driver_host/CMakeLists.txt`.

> **As implemented** (task 21.4): four more system tests, under the same option (labels `system`, `gpu`). `system_model_faults` runs one World and one host for every fault test model (05a §8): a fault ends the stepper with exit code 6, and both the World's log and the stepper's line give `host_fault` with the fault text at the model's step. `test_null_dereference` runs twice, so the second run proves a fresh instance, and `test_sleeps` (3 s) is a silent slowdown. `system_debug_mode` freezes the host for 12 s: with `--debug` the run completes, without it the World reports `host_unresponsive`. `system_world_lost` and `system_host_lost` kill a process at step 100 of the slowed synthetic run. The stepper then ends with `world_lost` or `host_lost` (exit code 6), and after a World's loss the host unloads. The killed process is started again and a new run completes. Each takes 5–30 s.

> **As implemented** (task 21.5): `system_determinism_synthetic` gained a fourth run with shared memory on in every process, which must be identical too and must log that shared memory carried the samples. The stepper's `--record-timings <file>` writes a CSV of each committed step's request-to-commit time, the World's and the hosts' phase timings, and the scene stream and sample bytes. `tests/system/performance.py` summarizes it into each run's `performance.txt`, with shared memory on and off. It is registered as `system_performance_synthetic` and `system_performance_kitti360` (label `performance`; the KITTI-360 one is local and disabled in Debug), which measure and never fail on a number. The first baseline is in task 21.5: about 120 steps/s for the KITTI-360 drive in Release on the development machine, and about 190 steps/s once Zenoh's message batching was turned off (02 §2.1).

## 7. Logging
- **spdlog**, with named loggers per component: `core`, `io`, `network`, `rhi`, `graph`, `render`, `scene`, `simulation`, `ui`, `world`, `world.sensors`, `driver_host`, `model.<name>`.
- Sinks: a rotating file (`logs/<application>-<date>.log`, 5 × 10 MiB), an MSVC debug output sink, a console sink (World, Driver Host), and a UI ring-buffer sink (Workbench log panel), which the application adds to every logger with `avis::log::add_output` at the configured levels.
- The World and the Driver Host additionally forward `info` and above to Zenoh (`…/log`), tagged with the step index.
- Format: `[2026-10-16 14:03:22.123] [rhi] [warn] [t:avis-worker-3] message`.
- Levels are configurable per logger in the app configuration.

## 8. Diagnostics
- Crash handling: `SetUnhandledExceptionFilter` writes a minidump to `logs/` (both apps).
- PIX: debug and release builds carry PIX event markers. A `--pix-capture` flag loads `WinPixGpuCapturer.dll` if present, for programmatic captures.
- A statistics overlay in the viewport shows CPU frame, GPU per-pass timings, the point budget in use, and memory (aliased and non-aliased).

## 9. Coding standards
- `.clang-format` (existing) is enforced by `clang-format-all.ps1` and a CI check.
- `clang-tidy` (from `tools/llvm`) runs with a curated profile: modernize, bugprone, performance, and readability-identifier-naming for `snake_case`.
- Public headers must not include `<d3d12.h>`, `<dxgi*.h>`, Qt or Zenoh headers (except for app code). A CI grep rule enforces this for `include/avis/` ([09 §1](09-rhi.md#1-goals-and-constraints)). For the RHI, the compile test `tests/test_rhi_public_headers.cpp` also checks that no public RHI header pulls in `<windows.h>`, D3D12, D3D12MemoryAllocator, asio or the IO layer ([09 §2.1](09-rhi.md#21-public-headers)).
- `avis/threading/thread_pool.*` and `thread_handle.*` must not include the parallel scheduler headers (`parallel_configuration.h`, `parallel_backend.h`, `parallel_helpers.h`) or stdexec. This keeps the thread pool independent of the parallel scheduler ([06 §5](06-thread-pool.md#5-relation-to-the-parallel-scheduler)).
- `STDEXEC_PARALLEL_SCHEDULER_HEADER_ONLY` stays undefined and stdexec's `STDEXEC_BUILD_PARALLEL_SCHEDULER` stays `OFF`, because `AVIS_LIB` provides the parallel scheduler backend ([15 §3.1](15-parallel-scheduler.md#31-replacing-the-backend-at-link-time)).
- Every public API returning a failure path uses `avis::result<T>` or a sender with `set_error(avis::error)`.

### 9.1 One variable per declaration
Declare **one variable per declaration statement**. Never declare several variables on one line with a single type:

```cpp
// not allowed
std::uint32_t width = 1, height = 1;
float x, y, z;

// required
std::uint32_t width = 1;
std::uint32_t height = 1;
float x;
float y;
float z;
```

This applies to local variables, struct and class members (including one-line C structs), and function-scope statics. Function parameter lists aren't declarations in this sense. clang-tidy's `readability-isolate-declaration` check enforces it.

### 9.2 No abbreviations in names
Names are written out in full words: types, functions, variables, members, enumerators, namespaces, files, configuration keys and CLI flags. For example `description` not `desc`, `configuration` not `config`, `context` not `ctx`, `command_list` not `cl`, `simulation` not `sim`, `network` not `net`, `parameters` not `params`, `maximum`/`minimum` not `max`/`min`, `previous`/`current` not `prev`/`curr`, `source`/`destination` not `src`/`dst`, `delta_time` not `dt`, `synchronization` not `sync`, `information` not `info`.

Exceptions apply only in these extreme cases:

| Exception | Examples | Rationale |
|---|---|---|
| Established acronyms of the problem domain | `gpu`, `cpu`, `io`, `rhi`, `sdk`, `id`, `uuid`, `luid`, `ui`, `rpc`, `pso`, `srv`, `uav`, `rtv`, `dsv`, `ao`, `gtao`, `taa`, `csm`, `pbr`, `ibl`, `hdr`, `ldr`, `lod`, `aabb`, `fov`, `fps`, `gltf`, `yaml`, `hlsl`, `oxts`, `gnss`, `imu` | These are the names the domain uses. Spelling them out (`unordered_access_view`) hurts readability. |
| SI unit suffixes | `_ns`, `_ms`, `_hz`, `_px`, `_m` | Units are part of the value's meaning and are universally recognised |
| Names fixed by external APIs or formats | `com_ptr`, `sync_wait`, `D3D12_BARRIER_SYNC_*`, Qt's `adapterLuidLow`, KITTI-360 field names | Must match the external definition |
| Mathematical notation in formulas and pseudocode | `t_k`, `alpha`, loop indices `i`, `j`, `k`, components `x`, `y`, `z`, `w` | Conventional notation, not names in the API |
| Existing type names explicitly kept | `com_ptr` (existing class) | Retained by decision |

clang-tidy's `readability-identifier-naming` can't detect abbreviations, so this guideline is checked in code review. A list of banned name fragments (`desc`, `config`, `ctx`, `cfg`, `tmp`, `idx`, `cnt`, `num`, `prev`, `curr`, `src`, `dst`, …) is kept in `tools/naming-check/banned.txt` for an optional CI grep.

### 9.3 Layering between IO, the RHI and the shared helpers
The RHI doesn't depend on the IO layer: it owns no execution context and creates pipelines from bytecode ([09 §5.2](09-rhi.md#52-driving-completions), [09 §12](09-rhi.md#12-pipelines-rhipipelineh)). Both share only the sender helpers in `avis/detail/` ([07 §4.8](07-io-layer.md#48-shared-sender-helpers-avisdetail)).

| Rule | Check |
|---|---|
| No public RHI header includes `avis/io/`, `<windows.h>`, D3D12, DXGI, D3D12MemoryAllocator or asio | `tests/test_rhi_public_headers.cpp` includes every header under `include/avis/rhi/` first, from a list `tests/CMakeLists.txt` generates from the directory, then fails to compile if one of their include guards (or a macro the header always defines) is set ([09 §2.1](09-rhi.md#21-public-headers)) |
| No RHI source includes `avis/io/` | Convention, checked in review |
| `avis/detail/` includes neither `avis/io/` nor `avis/rhi/` | Convention, checked in review |

There is no configure-time scan of the private sources: the header test is the only automated check (D-81). The graphics layer may include both the IO layer and the RHI; the compositions that need both live there: `graphics::load_shader_library` ([18 §4](18-graphics-shaders-and-pipelines.md#4-graphicsshader_loadingh)) and `graphics::gpu_completion_thread` ([09 §5.2](09-rhi.md#52-driving-completions)).

```mermaid
flowchart TD
    graphics[avis::graphics<br/>load_shader_library, gpu_completion_thread] --> io
    graphics --> rhi
    io[avis::io] --> helpers[avis/detail<br/>receiver_stop_callback, safe_error]
    rhi[avis::rhi] --> helpers
    helpers --> base[avis/error.h, stdexec]
```

## 10. Continuous integration (suggested)
GitHub Actions on `windows-2025` runners:
1. Configure and build Debug and Release (Ninja).
2. Install the Windows "Graphics Tools" optional feature, which provides the D3D12 debug layer: `Add-WindowsCapability -Online -Name Tools.Graphics.DirectX~~~~0.0.1.0`. The RHI's device tests fail without it rather than skip ([09 §19.5](09-rhi.md#195-testing-hooks)).
3. Unit tests. Hosted runners have no GPU, so the RHI's device tests run on WARP (`AVIS_TEST_ADAPTER=warp`). The inbox WARP passes the RHI's capability gate on build 26200 ([09 §19.5](09-rhi.md#195-testing-hooks)); the runners' build 26100 is confirmed by the first CI run.
4. Format and clang-tidy checks.
5. `uv run pytest` for each tool.
6. CPU-only World and Driver Host tests: the `ground` rule, contacts, the protocol against fakes and the model conformance suite. GPU tests (DXR lidar, camera renders, and the determinism test with the stepper on the synthetic test world, §6) are tagged `[gpu]`, skipped on hosted runners and run on the developer's machine until a self-hosted GPU runner exists (D-303).

A self-hosted GPU runner can be added later for `[gpu]` and golden-image tests, and for tests too slow on WARP or whose output differs from a hardware GPU.
