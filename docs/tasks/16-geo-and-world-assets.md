# Task 16 — Geo, world asset packs and sequence-pack readers

| | |
|---|---|
| Milestone | **1** (the first end-to-end run): stage R0's `avis::geo` and the run-time side of R1 ([04b §12](../design/04b-world-conversion.md#12-stages-of-work)). Texture reading (KTX2, `AVIS_texture_ktx2`) is milestone 2, [task 22](22-milestone-2-cameras.md). |
| Design | [04a — The Mesh World](../design/04a-mesh-world.md) §2–§7; [08 §5](../design/08-scene-management.md#5-assets-gltf) (Avis glTF extensions in the importer); [04 §4](../design/04-scenario-and-dataset.md#4-sequence-pack-format) (sequence-pack format, readers). Decisions D-202, D-203, D-251, D-253, D-256, D-260, D-305 ([99](../design/99-decisions-and-open-questions.md)). |
| Namespace | `avis::geo`, `avis::world_asset`, `avis::dataset`, `avis::scene` (the importer's extension hook) |
| New public headers | `include/avis/geo/`: `geodetic.h`, `cell_id.h`, `frames.h`, `plate_motion.h`<br>`include/avis/world_asset/`: `error.h`, `class_table.h`, `manifest.h`, `tile_index.h`, `world_asset_pack.h`, `face_attributes.h`, `tile_mesh.h`, `tile_payload.h`, `actors.h`, `routes.h`<br>`include/avis/dataset/`: `error.h`, `pack_file.h`, `stream_reader.h`, `blob_reader.h`, `box_reader.h`, `sequence_manifest.h`, `rig.h`<br>`include/avis/scene/assets/gltf_extensions.h` |
| New sources | `lib/avis/geo/*.cpp`, `lib/avis/world_asset/*.cpp` (including `face_attributes.cpp`), `lib/avis/dataset/*.cpp` (with the private `little_endian.h` and `yaml_text.h`, 16.8), `lib/avis/detail/yaml_reader.h` (the YAML checks shared by `world_asset` and `dataset`, 16.8), `lib/avis/scene/assets/avis_extensions.cpp` |
| Data | `tests/data/geo/golden_vectors.json` (written by [task 18.1](18-world-builder.md)), `data/world/class_table.yaml` (the class table, read by C++ and Python), `tests/data/world_asset/` (a hand-made two-tile pack until task 18.9's synthetic world exists), `tests/data/dataset/` (a tiny sequence pack from task 18.2's fixture) |
| Changed | `lib/avis/scene/assets/gltf_import.cpp` (extension hook; the expected file hash, 16.6), `include/avis/scene/assets/asset_cache.h` and `gltf.h` (16.6), `lib/avis/world_asset/manifest.cpp` (its YAML checks in the private `yaml_reader.h`, shared with `routes.cpp`, 16.7; since 16.8 a wrapper of `lib/avis/detail/yaml_reader.h`), `include/avis/error.h` and `lib/avis/error.cpp` (`error_domain::dataset`, 16.8), `lib/avis/CMakeLists.txt`, `tests/CMakeLists.txt`, `external/CMakeLists.txt` and `external/README.md` (H3 removed, D-203), `tools/world-builder/pyproject.toml` (`xxhash`, 16.6) |
| Tests | `tests/geo/test_geo_golden_vectors.cpp`, `test_geo_cell_id.cpp`, `test_geo_frames.cpp`; `tests/world_asset/test_world_asset_class_table.cpp` (16.3), `test_world_asset_manifest.cpp`, `test_world_asset_index.cpp`, `test_world_asset_tiles.cpp`, `test_world_asset_payload.cpp`, `test_world_asset_actors_routes.cpp`, `test_world_asset_synthetic.cpp` (waits for task 18.9); `tests/dataset/test_dataset_pack_file.cpp`, `test_dataset_blobs.cpp`, `test_dataset_boxes.cpp`, `test_dataset_manifest.cpp` (16.8); `tests/scene/test_gltf_avis_extensions.cpp` |
| Prerequisites | [Task 1](01-foundations.md), [Task 5](05-io-layer.md) (`read_file`, `mapped_file`, `async_file`), [Task 8.1](08-graphics-shaders-and-pipelines.md) (xxHash), [Task 10](10-scene-management.md) (asset cache, glTF import, `mesh_data`). The golden vectors come from [task 18.1](18-world-builder.md); the pack readers' end-to-end tests read task 18's output. |

This task is the run-time side of the mesh world: the maths every component shares (`avis::geo`), the reader of the world asset pack the World loads (`avis::world_asset`), the Avis glTF extension that carries per-face attributes, and the readers of sequence packs the World uses for recorded frames and sensor checks (`avis::dataset`). The Python twin of `avis::geo` and the pack writer are task 18; both sides are kept in step by the shared golden vectors and by C++ tests that read the tool's output.

**Not in this task.**
- The World's world store: residency, active set, BVHs, acceleration structures (task 19). This task gives it pure functions that turn a stored tile into run-frame geometry.
- KTX2 textures and `AVIS_texture_ktx2` (task 22, milestone 2).
- The Workbench's tile cache (task 12 Part B), which uses the same tile loader through the asset cache.

```mermaid
flowchart LR
    g1[16.1 avis::geo] --> g2[16.2 Remove H3]
    g1 --> w1[16.3 Class table]
    s1[16.4 glTF extension hook,<br/>AVIS_face_attributes] --> w3[16.6 Tiles: run-frame mesh,<br/>payloads]
    w1 --> w2[16.5 Pack: manifest,<br/>index, scan]
    w2 --> w3
    g1 --> w3
    w2 --> w4[16.7 Actors, routes,<br/>spawns]
    d1[16.8 Sequence-pack readers]
    w3 --> e[16.9 Round trip with<br/>the world builder, docs]
    w4 --> e
    d1 --> e
```

**Order.** `avis::geo` (16.1) comes first: the run frame, tile placement and every conversion depend on it. The extension spike (16.4) is early, because its outcome (does fastgltf pass the extension through?) shapes the importer change. The sequence-pack readers (16.8) are independent of the rest.

## Conventions for this task
- **One axis convention** (04a §2.2): right-handed, z up; body x forward; frames differ only by rigid transforms. glTF's y up is converted once, at tile load (`R = RotX(+90°)`, 00 §4.1).
- **Precision** (04a §2.4): `f64` for motion and tile origins, `f32` for vertices; the load-time conversion to `f32` run-frame vertices is the only coordinate conversion between storage and simulation.
- **Pure and deterministic.** Readers and conversions have no global state and give the same bytes for the same input on any thread count; anything iterated is in id order.
- **Binary formats are little-endian and versioned**; a reader refuses an unknown major version (04a §6.4).
- **Errors** are `error_domain::world` (`world_asset_error_kind`: `pack_not_found`, `unsupported_format_version`, `manifest_invalid`, `index_invalid`, `tile_missing`, `hash_mismatch`, `tile_invalid`, `face_attributes_invalid`, and since 16.7 `actors_invalid` and `routes_invalid`) and `error_domain::io` / `parse` from the layers below; `avis::dataset` has its own kinds (`pack_invalid`, `stream_layout_mismatch`, `record_out_of_range`, `blob_invalid`, and since 16.8 `hash_mismatch`) in its own domain, `error_domain::dataset` (16.8).
- **Tags.** `[geo][unit]`, `[world_asset][unit]` (in memory), `[world_asset]` (files, on the runtime fixture), `[dataset]`.

## 16.1 `avis::geo`
04a §2, §3, §4.

- [x] `geo/geodetic.h`: `geodetic`, `datum { realisation; epoch; }` (ITRF2020 at 2020.0 by default), WGS84 constants, `to_ecef(geodetic)`, `to_geodetic(ecef)` (an iterative or closed-form inverse accurate to 0.1 mm), `enu_basis(geodetic)`.

  *As implemented:* the maths follows 18.1's Python twin step by step, so both give the same results within the golden vectors' tolerances.
  - **The inverse:** a fixed-point iteration on the latitude, with the height taken along the normal.
  - **The datum:** `datum { realisation; epoch; }` with `enum class realisation { itrf2020 = 1 }` and `default_datum`.
  - **Helpers:** `up_direction`, and `degrees` and `radians`, which use the same constants as Python's `math`.
- [x] `geo/cell_id.h`: `cell_id` over the Web Mercator quadtree (EPSG:3857 tiling, `z/x/y`): the level in the top 5 bits, then `x` and `y` interleaved in Morton order (04a §3.3); `from_xyz`, `containing(geodetic, level)`, `level`, `parent`, `children`, `to_string` (`"z/x/y"`), `from_string`, `value`, ordering. Levels: 14 catalogue, 16 anchor, 17–19 LODs, 20 leaf (04a §3.2), as named constants.

  *As implemented:* the level is in bits 59–63, with bit `i` of `x` at bit `2i + 1` and bit `i` of `y` at bit `2i`, so levels 0–29 (`maximum_level`).
  - **Construction:** the default is the level-0 cell. `from_xyz`, `from_value` and `from_string` return `result<cell_id>`, since their input comes from files and people. 04a §4 had `from_xyz` returning a plain `cell_id`; 16.9 updated it.
  - **Errors:** a level or coordinate out of range is `generic_error_kind::invalid_configuration`. `from_string` fails with `error_domain::parse` and takes only `z/x/y` with decimal digits, ignoring whitespace around it.
  - **`containing`:** half-open like `floor`. Latitudes beyond the Mercator square are clamped to the edge rows, and longitude 180° maps to −180°, with Python's floored remainder so the two agree.
  - **Programming errors:** `parent` of the level-0 cell, `children` at level 29 and `ancestor` with a finer level are `AVIS_CHECK`s on the `geo` logger; in release they return the cell itself.
  - **Added:** `x`, `y`, `ancestor`, `contains`, `mercator_fractions`, `grid_corner_geodetic` and `cell_centre_geodetic`. Ids order by their value (`<=>`).
- [x] `geo/frames.h`: `rigid_transform` (`f64` translation, `Eigen::Quaterniond`), `anchor_frame(cell)` (ENU at the level-16 cell's centre on the ellipsoid, height 0 → ECEF), `anchor_to_run(anchor, run_anchor)`, `tile_corners_ecef(tile)` (computed once, in `f64` ECEF), `owning_tile(point_in_anchor, anchor)` with the border rule of 04a §3.5 (the vertical plane through an edge's corners containing the up direction at its midpoint), `yaw_to_heading_deg`, `run_frame { anchor; origin_wgs84; datum; }` and `make_run_frame(cell)`, `distance_from_run_anchor` (for 04a §2.3's 10 km warning).

  *As implemented:*
  - **Transforms:** `rigid_transform` has `from_matrix` (Shepperd's method, `w ≥ 0`, as the twin), `rotation_matrix`, `apply`, `apply_direction`, `inverse` and `*` for composition. There's also `rotation_angle_between`.
  - **Anchors:** `anchor_frame` and `anchor_to_run` work on rotation matrices and convert to a quaternion once, as the twin does. A cell that isn't at level 16 is an `AVIS_CHECK`. Added: `geodetic_to_anchor` and `anchor_to_geodetic`.
  - **Corners and borders:** corners come from integer grid positions only (south-west, south-east, north-east, north-west), so neighbours share bit-identical corners and planes. `border_plane`, `meridian_border`, `parallel_border` and `tile_border_planes` are public for the world store and the tests.
  - **Ownership:** a tile owns its west and north borders. `owning_tile_ecef(point, level)` decides the column with the meridian planes first, then the row with that column's parallel planes, wrapping columns at the antimeridian. `owning_tile(point_in_anchor, anchor, level)` goes through ECEF, and both default to `leaf_level`.
  - **Run frame:** `make_run_frame(cell, datum)` returns `result<run_frame>` and fails for a cell coarser than level 16. `run_frame_warning_distance_m` is 10 km, and `distance_from_run_anchor` is horizontal.
  - **Headings:** headings are in [0, 360), and `heading_deg_to_yaw` gives yaws in (−π, π].
- [x] `geo/plate_motion.h`: `shift_epoch(point, from_epoch, to_epoch)` with the ITRF2020 plate-motion model's Euler poles for the plates Avis's data can lie on (start with Eurasia; a table makes adding plates a data change). It may stay unused until milestone 5 (04a §2.1), but it's tested now.

  *As implemented:* `enum class plate { eurasia }` and `plate_rotation_rates()`, a table of `{ plate, name, omega_mas_per_year }` rows in enumeration order. `plate_velocity_ecef` gives ω × X in metres per year, and `shift_epoch(point, from, to, plate = eurasia)` moves the point linearly. The model's origin rate bias is left out, as in the twin.
- [x] No dependency beyond Eigen.

  *As implemented:* the headers include only Eigen, the standard library and `avis/error.h`. The sources are `lib/avis/geo/geodetic.cpp`, `cell_id.cpp`, `frames.cpp` and `plate_motion.cpp`.

**Tests** (`[geo][unit]`):
- [x] `test_geo_golden_vectors.cpp` reads `tests/data/geo/golden_vectors.json` (task 18.1) and checks every vector: geodetic ↔ ECEF (within 0.1 mm), cell ids and strings, parents and children, tile corners (within 0.01 mm), anchor frames and `anchor_to_run` (within 1e-9 rad, 0.1 mm), owning tiles, headings, epoch shifts (within 0.1 mm).

  *As implemented:* the tolerances are read from the file. The JSON is read with simdjson, which is already vendored for fastgltf and is now linked to `AVIS_TESTS` too, through a new `AVIS_TEST_GEO_DIRECTORY` define.
  - **Counts:** there's one test case per section, and each checks its vector count (12, 51, 14, 7 + 6, 36, 14, 3).
  - **Checks:** cells are checked through `containing`, `from_xyz`, `from_value` and `from_string`, and also the hex form. Anchor rotations are checked as quaternions and as matrices. The file's plate table must equal the library's.
  - **Longitudes:** compared across the antimeridian, and not at the poles, where the round trip to ECEF is checked instead.
- [x] `test_geo_cell_id.cpp`: the Morton layout (a parent is a shift away), `from_string(to_string(c)) == c`, level bounds.

  *As implemented:* 6 test cases.
  - **Layout:** exact values for small cells and for the largest level-29 cell.
  - **Random cells (1,000):** parents, ancestors, `contains`, and children in id order.
  - **Strings:** 1,000 random round trips, and 16 malformed strings refused as `parse` errors.
  - **Bounds:** levels, coordinates and Morton bits above a cell's level.
  - **`containing`:** at the equator, the poles' rows and ±180°.
  - **Ordering:** by level, then along the Z curve.
- [x] `test_geo_frames.cpp`: neighbouring anchors' frames differ by ≈ 0.005° at Karlsruhe (04a §3.4); a point on a shared edge is owned by exactly one tile; the transform from one anchor to another and back is the identity within 1e-12.

  *As implemented:* 6 test cases.
  - **Round trips:** 2,000 random geodetic ↔ ECEF round trips. The ENU basis is orthonormal and right-handed.
  - **Neighbouring anchors:** 0.003°–0.007° apart and about 401 m apart.
  - **Anchor to anchor and back:** the identity, with the rotation within 1e-12 rad and the translation within 1e-8 m (1e-12 relative to the 10 km between them), and in agreement with going through ECEF.
  - **Shared corners and planes:** bit-identical between neighbours.
  - **Ownership:** 400 points exactly on the edges, at the corners and 30 m above them each get one owner, one of the tiles around the point. Along an edge, the owner's own borders accept the point. A corner can lie exactly on the owner's east plane, because the column is decided with the first row's meridian edge; the twin does the same.
  - **Anchor frame vs ECEF:** compared 1 mm inside the tile, since rounding can move a point that lies exactly on a border across it.
  - **Run frames, headings and plate motion:** the run frame from a leaf cell, refused for a level-14 cell; yaw ↔ heading round trips; Eurasia's velocity at Karlsruhe (19.0 mm/yr east, 15.5 mm/yr north).

## 16.2 Remove H3
D-203, 00 §6.

- [x] Remove `external/h3-4.4.1`, its options and `add_subdirectory` in `external/CMakeLists.txt`, and its entry in `external/README.md`. Grep for `h3` in the build and sources; nothing should use it.

  *As implemented:* no source included H3. The only uses were `AVIS_LIB`'s public link to `h3` in `lib/avis/CMakeLists.txt` and `h3` in `.clang-format`'s include-group regex; both are gone. 00 §6 marks H3 as removed, and 13 §4 says so. The other `h3` hits are xxh3 and HTML headings.

## 16.3 Class table
04a §5, D-253.

- [x] `data/world/class_table.yaml`: the single source of Avis's class table: version, then per class `id`, `name`, `group`, `ground`, `drivable`, `default_friction`, `default_rolling_resistance`, `default_reflectivity` (for actors and vehicles, 05 §8.1), `movable`, and the slope limit (30°). Ids are stable within the pack's major version. *As implemented: written by task 18.1, which reads it in `avis_world.class_table` (see 18.1 for the ids and defaults).*
- [x] `world_asset/class_table.h`: `class_id` (`u8`), `class_info`, `class_table` with `find(id)`, `find(name)`, `is_ground`, `is_drivable`, `is_obstacle(id, face_slope)` (ground classes steeper than the slope limit are obstacles). The C++ table is generated from the YAML at build time (a CMake step through `dt` or a tiny CMake script), so it can't drift from what Python writes (see Open points).

  *As implemented:*
  - **The generator:** neither `dt` nor a CMake script. `dt` would need Python at build time, and a CMake script could only match the YAML line by line. `AVIS_CLASS_TABLE_GENERATOR` (`lib/avis/world_asset/class_table_generator.cpp`, linking only yaml-cpp) is a small build-time program.
    - **What it does:** reads the YAML, checks it as `avis_world.class_table` does (keys, duplicate ids and names, u8 ids, snake_case names, groups, `drivable` ⇒ `ground`, `movable` only in the movable group, friction and rolling resistance for ground classes, reflectivity in [0, 1]) and writes `class_table_data.inc`, sorted by id, into the build tree.
    - **In the build:** a custom command that depends on the YAML, so an edit regenerates the table and a wrong file fails the build with the file and entry named. Only `class_table.cpp` includes the generated file.
  - **The API:** `class_group` (the YAML's seven groups) with `to_string`, and `class_info` (id, name, group, the three flags, optional default friction and rolling resistance, default reflectivity). `class_table` has `version()`, `slope_limit_deg()` and `classes()` by id; `find` returns `nullptr` when the class isn't there.
    - **`avis_class_table()`:** returns the generated table. A `class_table` can also be made over any sorted span, which tests use.
    - **Ids the table doesn't have:** neither ground nor drivable, and an obstacle at any slope. A face exactly at the slope limit is still ground, as in the world builder. `unknown` (id 0) is an obstacle by class; its faces take ground or obstacle from geometry before the question is asked (04b §8.2).

**Tests** (`[world_asset][unit]`): every class of 04a §5's table is there with its flags; a kerb face of 45° is an obstacle, of 5° ground; the generated header's version equals the YAML's.

*As implemented:* `tests/world_asset/test_world_asset_class_table.cpp`, 3 test cases.
- **04a §5's classes:** each row's classes with their group, flags and friction, and nothing else in the table.
- **The slope limit:** for kerbs (45°, 5°, exactly 30°), roads, classes that aren't ground, and a hand-made table with its own limit.
- **Against the YAML:** the generated table equals `data/world/class_table.yaml` read with yaml-cpp (version, slope limit and every field of every class).

The generator was also run by hand on broken copies of the YAML, and refused each of them. The Python side checks the version in `tools/world-builder/tests/test_class_table.py`.

## 16.4 glTF extension hook and `AVIS_face_attributes`
08 §5, 04a §6.2, D-305.

- [x] **Spike first** (08 §5): check how fastgltf 0.9.1 treats an extension listed in `extensionsUsed` and not in `extensionsRequired` — that it loads the file and leaves the extension's JSON reachable (or not). Record the result in 08 §5.

  *As implemented:* fastgltf loads the file and keeps the extension's name in `extensionsUsed`, but none of its JSON (`src/fastgltf.cpp`: unknown extension objects are skipped). So the importer reads the extension objects itself. A required unknown extension stops fastgltf's parse (`UnknownRequiredExtension`), whether a handler is registered or not. Both results are recorded in 08 §5.1.
- [x] `scene/assets/gltf_extensions.h`: an extension hook in the importer: the caller registers handlers by extension name; the importer reads each extension object from the document's JSON with simdjson (next to fastgltf) and hands it to the handler with the mesh and primitive it belongs to. Unknown extensions that are required still fail with `gltf_unsupported`.

  *As implemented:*
  - **Registering:** `gltf_extension_handlers::add<T>(name, handler)` takes a handler, `result<T>(const gltf_primitive_extension&)`, and `asset_cache::load_gltf(path, handlers = {})` uses it.
  - **What the handler gets:** the extension's name, its object as minified JSON, the file, the mesh and primitive indices (the same as in `gltf_asset_set::meshes` and `mesh_data::primitives`), the topology, the converted primitive's triangle count, and a `gltf_accessor_reader` (`read_u8`, which checks `SCALAR` `UNSIGNED_BYTE`).
  - **When:** in the prepare stage, after the primitive's geometry is converted, on the parallel worker.
  - **Results:** kept in `gltf_asset_set::extensions` (`gltf_extension_data`, with the value's type) and read with `extension<T>(name, mesh, primitive)`. A handler's error fails the load and releases what was created.
  - **Deduplication:** the sorted handler names seed the file's xxh3. A registered extension no longer gets the "isn't supported" warning.
  - **Not done:** only primitive-level objects are handed over; the hook can grow when `AVIS_texture_ktx2` needs texture-level ones (task 22).
  - **Files:** the registry is in `lib/avis/scene/assets/gltf_extensions.cpp` (the table's `avis_extensions.cpp`), and the reading is in `gltf_import.cpp`. `AVIS_LIB` now links `simdjson::simdjson` itself.
- [x] `world_asset/face_attributes.h` and `lib/avis/world_asset/face_attributes.cpp`: the handler for `AVIS_face_attributes`. Its layout (to be fixed here and written into 04a §6.2): per primitive, accessor indices for `class` (`u8`), `material` (`u8`), `reflectivity` (`u8`, 0–255 for 0–1), `flags` (`u8` bits: `filled`, `changed`), one element per triangle. Validation: each array's count equals the primitive's triangle count, class ids are in the class table.

  *As implemented:* `face_attributes` holds the four arrays, with `size()`, `reflectivity_of(i)`, `filled(i)` and `changed(i)` (`face_filled`, `face_changed`).
  - **Reading:** `read_face_attributes(extension, table)` is the pure reader, and `add_face_attributes_handler(handlers, table = avis_class_table())` registers it.
  - **Members:** all four are required; other members are ignored. `material` 0 is the class's default material, and other values are reserved. Bits 2–7 of `flags` are reserved and ignored.
  - **`face_attributes_invalid`:** a primitive without triangles, a missing or non-integer member, an accessor that isn't `SCALAR` `UNSIGNED_BYTE`, a count that isn't the triangle count, or a class outside the table. The message names the file, mesh, primitive and member.
  - **Errors header:** `world_asset/error.h` has every `world_asset_error_kind` of this task's conventions.
  - **Layout:** written into 04a §6.2.
- [x] The extension's JSON schema is documented in a short `docs/design/04a` appendix (or in the extension's own markdown file next to the pack format), so the world builder (task 18.7) writes exactly that.

  *As implemented:* 04a appendix A.

**Tests** (`test_gltf_avis_extensions.cpp`, `[scene][unit]`): a glTF with `AVIS_face_attributes` in `extensionsUsed` loads, and the handler receives every array; a count mismatch or an unknown class is `face_attributes_invalid`; the same file loads without a registered handler (the extension is ignored); an unknown *required* extension still fails.

*As implemented:* `tests/scene/test_gltf_avis_extensions.cpp`, tagged `[scene][gltf]` like the other import tests, since they load through the runtime's IO. The test writes a two-triangle tile as `.gltf` + `.bin` and as `.glb`. 5 test cases:
- **Every array:** the face handler returns all four arrays for both forms.
- **What a handler is given:** a strip's four triangles, the minified JSON, the accessor reader and its refusals. Deduplication returns the earlier result without calling the handler; a load without handlers isn't deduplicated with one that had them; a handler's error fails the load.
- **Refused as `face_attributes_invalid`:** eight bad tiles (counts, an unknown class, a missing member, a float accessor, a member that isn't an index, an array instead of an object, lines), plus a custom table without kerbs.
- **No handler:** the file loads with bad arrays. An unknown required extension (`AVIS_unknown`, or `AVIS_face_attributes` made required) is `gltf_unsupported`.
- **Errors:** the names and domain of `world_asset_error_kind`.

## 16.5 World asset pack: manifest, index, scan
04a §6.1, §6.2, §6.4.

- [x] Fix the binary layout of `index.bin` (04a §6.2 lists the fields, not the bytes) and write it into 04a §6.2: a header (`"AVWI"`, format major/minor, entry count, texture-hash table offset), then entries sorted by `(tile_id, lod, cell_version)`: `tile_id u64`, `lod u8`, `cell_version u32`, `anchor_cell u64`, `origin f64x3`, `aabb f32x6` (anchor frame, relative to the origin), `gltf_hash u64`, texture-hash range into the table, `source_drive u16`, appearance slot (`kind u8`, `asset_hash u64`, reserved), then the texture-hash table. Readers ignore appearance kinds they don't know (D-257).

  *As implemented:* 04a appendix C, summarised in §6.2.
  - **Header:** 32 bytes, with the header and entry sizes added to the listed fields, so a minor version can make either longer.
  - **Entries:** 104 bytes, the fields ordered by size so every one is naturally aligned, with 8 reserved bytes.
  - **Tiles and LODs:** `tile_id` is the cell the mesh covers and `lod` its level (17–20), checked to agree.
  - **`source_drive`:** an index into the manifest's `drives`.
- [x] `world_asset/manifest.h`: parse `manifest.yaml`: `format_version`, `world_id`, name, licence, datum and epochs, `drives[]` (id, recording id, time window, sun position, `main`), the pinned `cell_versions` per anchor cell, `capabilities`, class table version, reconstruction settings, per-tile quality, tool version, configuration and lock-file hash. `manifest_hash` is xxh3 over the file's bytes (the value a world setup pins, 04 §2.3).

  *As implemented:* `parse_manifest(bytes or text, source)` → `manifest`; the schema is in 04a appendix B.
  - **Version first:** `format_version` is read before anything else, so a newer major is `unsupported_format_version` even when the rest is in a shape this build doesn't know. A newer minor is read, and unknown keys are ignored.
  - **Shapes:** each drive has its own `epoch`, and the sun is an azimuth (from north) and an elevation.
    - `cell_versions` is a mapping from `"z/x/y"` to the version, sorted by anchor.
    - Unknown capability names go to `unknown_capabilities` rather than failing.
    - `reconstruction` is free-form, read as dotted keys with their values' text.
    - `tile_quality` is a list of level-20 tiles with `coverage`, `pose_quality` and `absolute_accuracy_m`.
    - `tool` has `version`, `configuration_hash` and `lock_hash`, the hashes as 16 hexadecimal digits.
  - **Helpers:** `main_drive()`, `pinned_version(anchor)`, `quality_of(tile)`, `has(capability)`.
  - **Errors:** `manifest_invalid` with `file:line:column: key path: message`.
- [x] `world_asset/tile_index.h`: memory-maps `index.bin` (`io::mapped_file`), checks the header, and answers `find(tile_id, lod)` for the manifest's pinned cell version of the tile's anchor, `tiles_in(anchor_cell)`, `tiles_near(run-frame point, radius, run_frame)`, and iteration in id order.

  *As implemented:* `tile_index::open(path, manifest)`, and `from_bytes` for indices in memory.
  - **Checks at open:** every entry is checked once, against 04a appendix C's errors. The indices of the pinned entries are kept; the entries themselves are read from the mapping when asked for.
  - **Iteration:** `size()`, `at(i)` and `tiles()` iterate the pinned entries in `(tile, lod)` order, and `entry_count()` and `entry(i)` give every version.
  - **`find(tile, lod)`:** also takes a finer tile and returns the LOD mesh covering it (its ancestor at `lod`).
  - **`tiles_near(point, radius, run_frame, lod = 20)`:** carries each tile's box into the run frame (`anchor_to_run`, once per anchor) and tests the circle against those bounds in x and y; height is ignored.
- [x] `world_asset/world_asset_pack.h`: `open(pack_root / world_id)` reads the manifest and the index; `scan_roots(roots)` lists every pack under the World's `worlds.roots` (01 §7) with its manifest summary, for `world_describe`'s catalogue (02 §5.2); a pack with an unknown major version is listed as unusable with the reason, not skipped silently.

  *As implemented:* `world_asset_pack::open(directory)`, synchronous.
  - **Refused:** `world_id` must be the directory's name (`manifest_invalid`), and a class table version newer than the built-in one is `unsupported_format_version`. A missing directory or manifest is `pack_not_found`; a missing `index.bin` is `index_invalid`.
  - **Paths:** `tile_path(entry)` and `texture_path(hash)` give 04a §6.1's file names.
  - **`scan_roots(roots)`:** returns `pack_scan {packs, root_errors}`. It lists each root's directories that have a `manifest.yaml`, by name.
    - **Summary:** each listing carries its `pack_summary` when the manifest parsed: id, name, manifest hash, version, capabilities, the main drive and its window, the anchors and their WGS84 box. Since 16.7 it also has the route and spawn names, from `routes.yaml`.
    - **Problems:** an unusable pack also carries the reason. A world id an earlier pack already serves is `already_exists`. A root that doesn't exist is a `root_errors` entry.

**Tests** (`test_world_asset_manifest.cpp`, `test_world_asset_index.cpp`): the hand-made fixture's manifest parses field by field; an unknown major version is refused; the manifest hash is stable; the index finds every tile, honours the pinned cell version when two versions of a tile exist, and `tiles_near` returns exactly the tiles whose AABB intersects the circle.

*As implemented:*
- **The fixture:** `tests/data/world_asset/two_tiles/` has a manifest and an index, since 16.6 its tiles (the texture hashes stay placeholders until task 22), and since 16.7 its actors and routes. It's written by `tools/world-builder/scripts/make_world_asset_fixture.py` with `avis_world.geo`, and `--check` tells whether it's current. `.gitattributes` keeps its bytes, since the test pins the manifest hash.
  - **Anchor P**, pinned at version 2: leaf tiles A and B at versions 1 and 2, and A's level-19 LOD.
  - **Anchor Q**, pinned at version 1: tile C at version 1 and an unpinned version 2.
- **Manifest tests:** 6 cases, shared helpers in `world_asset_test_support.h`.
  - The fixture's manifest field by field.
  - The pinned hash.
  - Major versions 0 and 2 refused, a newer minor read.
  - 19 invalid manifests naming their key.
  - `open` and its refusals.
  - A scan over two roots: usable packs, a newer major, a broken index, a shadowed world id and a missing root.
- **Index tests:** 3 cases.
  - The fixture: every pinned tile found, the pinned version over older and newer ones, LOD lookups, `tiles_in`.
  - `tiles_near`: edge and corner distances to ±1 mm, so the test is against a circle and not a box; height ignored; a tile in another anchor through `anchor_to_run`.
  - An in-memory index writer for a newer minor with longer entries, an unknown appearance kind, no pinned version, another major, and 18 malformed indices.
- **Tags:** the tests that read the fixture are `[world_asset]`; they don't need the runtime, since the reader is synchronous.

## 16.6 Tiles: run-frame meshes and payloads
04a §2.3, §2.4, §3.5, §6.3, 05 §5.1, 02a §7.2.

- [x] `world_asset/tile_mesh.h`: `load_tile(pack, tile_id, lod) → sender of tile_mesh` through the asset cache's glTF import (task 10) with the `AVIS_face_attributes` handler: checks the glTF's xxh3 against the index (`hash_mismatch`), converts y up to z up, and keeps the mesh **in its anchor frame** (`f64` origin, `f32` vertices relative to it) with its per-face arrays.

  *As implemented:* `load_tile(cache, pack, entry)` returns a named `tile_load_sender`; `load_tile(cache, pack, tile, lod)` finds the pinned entry first and returns `result<tile_load_sender>` (`tile_missing` when the index has none).
  - **The hash:** `load_gltf` takes an optional expected hash and checks it right after the read, before parsing, with the new scene error `gltf_hash_mismatch`; `gltf_asset_set::file_hash` is the file's XXH3-64. The tile loader turns that into `hash_mismatch` and a missing file into `tile_missing`, both naming the tile.
  - **y up → z up** is the importer's (00 §4.1); the loader only copies the meshes out of the cache and releases them.
  - **`tile_mesh`:** the entry's ids and origin, positions, unit normals, indices and one `face_attributes` for the whole tile. Every mesh node is merged into one triangle list in node and primitive order, with the node transforms applied.
  - **Refused** as `tile_invalid`: a file without a mesh, a primitive that isn't triangles or has no `AVIS_face_attributes`, a face-array count that differs.
  - **Texture coordinates** are left out until the textures come (task 22).
- [x] `to_run_frame(tile_mesh, anchor_to_run) → run_tile`: `f32` run-frame vertices (the load-time conversion of 04a §2.4), the per-face arrays, the AABB, and the border-vertex list for welding.

  *As implemented:* also `to_run_frame(mesh, run_frame)`. Each vertex is `origin + position` carried in `f64`, then rounded once; normals are rotated.
  - **Border vertices** (`border_vertex {vertex, edges}`) are found in ECEF against the tile's four border planes (`geo::tile_border_planes`): within `border_tolerance_m` (1 mm) of a plane and inside the others. So the list doesn't depend on the run frame; a corner is on two edges.
- [x] `weld_borders(std::span<run_tile>)`: snap border vertices of neighbouring tiles that the cutting rule puts on the same edge (04a §3.5) to one position, deterministically (the lower tile id's value wins), so no cracks open at any LOD. Report vertices further apart than a tolerance (1 mm) as a data warning.

  *As implemented:* neighbours are tiles of the same level that share a grid edge or a grid corner (diagonal neighbours too; columns wrap at the antimeridian).
  - **Matching:** each border vertex is matched to the nearest border vertex of each neighbour on the same edge or corner. Matches within the tolerance join one group, which takes the position of its member in the lowest tile id, then the lowest vertex index, so the result doesn't depend on the span's order.
  - **The report:** `weld_report {welded_vertices, moved_vertices, warnings}`. A vertex without a copy within the tolerance is a `weld_warning {tile, vertex, neighbour, distance_m}` and isn't moved. The bounds of changed tiles are recomputed.
  - **Not neighbours:** tiles of different levels (no T-junction handling), and two entries of the same tile.
- [x] `world_asset/tile_payload.h`: `derive_tile_payload(tile_mesh, filter, lod) → bytes` (04a §6.3, 02a §7.2): z up in the anchor frame, positions relative to the tile origin, indices, per-face class, material, filled, optional normals; filtered by class (`ground`, `drivable`, `obstacle`, `all`); pure, so it's content-addressed by the stored tile's hash, filter and LOD. `tile_payload_key(world_id, tile_id, lod, hash, filter)` builds the session-independent key (13.9).

  *As implemented:* `make_tile_payload(mesh, filter)` gives task 13's `protocol::world_host::tile_payload`, and `derive_tile_payload(mesh, filter)` its bytes (`network::to_bytes`, the message body without the frame header). There's no `lod` parameter: the LOD is the loaded tile's.
  - **Filters** (`passes(filter, class, slope, table)`), with the slope from the face's winding in `f64` (`face_slope_deg`):
    - `ground` is a ground class, or `unknown` (whose faces take ground or obstacle from geometry, 04a §5), at most the slope limit steep;
    - `drivable` is a drivable class at most the slope limit steep;
    - `obstacle` is everything that isn't ground, and `all` is every face.
  - **Layout:** the faces that pass in the tile's order, and only the vertices they use, in the tile's order, with the indices renumbered. `face_filled` is the `filled` flag as 0 or 1.
  - **Normals** are always included: an imported tile always has them.
  - **The key:** `tile_payload_key(world_id, tile, lod, hash, filter)` and `tile_payload_key(world_id, mesh, filter)` wrap `network::keys::world_tile`.
- [x] `world_bounds(pack)`: the world's extent in the run frame, for `world_tiles` and the scene's world bounds.

  *As implemented:* `world_bounds(pack, run_frame) → scene::aabb`, in `world_asset_pack.h`. It's the union of every pinned entry's box, every LOD, each carried into the run frame through its eight corners in `f64` and rounded outwards to `f32`. Empty for a pack without tiles.

**Tests** (`test_world_asset_tiles.cpp`, `test_world_asset_payload.cpp`):
- [x] A fixture tile loads with its face arrays; its vertices in the run frame of another anchor match `avis::geo`'s transform within 0.1 mm; a corrupted file is `hash_mismatch`.
- [x] Two neighbouring fixture tiles weld with no gap; a deliberately moved border vertex is reported.
- [x] `derive_tile_payload` is byte-identical across two calls and two thread counts; the `ground` filter keeps only ground-class faces below the slope limit.

*As implemented:*
- **The fixture's tiles:** `make_world_asset_fixture.py` now writes one `.glb` per entry content and puts their real xxh3 into `index.bin`; the world builder depends on `xxhash`, like `data-trace`.
  - Each tile is a 4 × 4 grid of quads, at 115 m plus a bump that's 0 on every leaf grid line, so the border vertices lie on the border planes and neighbours share them.
  - The faces are road, with a sidewalk row, a vegetation quad, one unknown face, one filled face, and one changed face in A's version 2. Tile C is steep enough that some of its road faces are above the slope limit.
  - The boxes are the vertices' bounds now. The manifest's comment changed, so its pinned hash did too.
- **Tile tests:** 6 cases, `[world_asset]` (the loads use a small runtime).
  - A's pinned version field by field: ids, vertices in its box, face arrays in glTF's order. Also its LOD through a finer tile, an unpinned version by its entry, a second load, and no assets left in the cache.
  - Refusals: a changed byte is `hash_mismatch` before parsing; a missing file and a tile the index doesn't have are `tile_missing`; a glTF loaded without the handler is `tile_invalid`; the importer's own `gltf_hash_mismatch` and `file_hash`.
  - The run frame: Q's frame against `anchor_to_run` and against a round trip through geodetic coordinates, within 0.1 mm. P's frame keeps the stored values, and the border list is the same in both frames.
  - Welding A and B: no warnings, a zero gap, A's values kept, idempotent, independent of order. A vertex moved 5 mm along the edge is reported on both sides and stays; one moved 0.5 mm is welded.
  - In memory (`[world_asset][unit]`): four tiles around a corner on the P/Q border weld across anchors, the centre corner taking the lowest id's value in any order. Tiles of different levels and duplicates don't weld.
  - `world_bounds` holds every pinned box from P's and Q's frames; an empty pack has empty bounds.
- **Payload tests:** 4 cases.
  - The slope of up, down, vertical, 45° and degenerate faces. The filters against a table of classes and slopes: the limit inclusive, unknown by slope, movable and unknown ids are obstacles.
  - An in-memory tile with kerb top and side, gentle and steep road, wall and unknown faces: each filter's faces, materials and filled flags, the kept vertices in order, shared vertices kept once, an empty payload.
  - Tiles A and C: bytes equal across two calls, and across eight threads deriving the four filters at once. They decode back to the payload. On C, ground and obstacle split the faces, kept faces are gentle, and some steep road faces are obstacles; on A, only the vegetation quad isn't ground.
  - The key against `keys::world_tile`, and an invalid world id refused.

## 16.7 Actors, routes and spawns
04a §7, 05 §6.

- [x] Fix the layout of `actors.bin` and write it into 04a §7: a header (`"AVWA"`, version, counts), recorded actors (`track_id u32`, `class u8`, `extent f32x3`, `anchor_cell u64`, `height_offset f32`, `flags u8` with `height_offset_large`, sample range), stationary actors (`track_id`, class, extent, anchor, pose `f64x3` + `f64x4`, height offset, flags, drive), and the track samples (`time_ns i64`, position `f64x3`, orientation `f64x4`) in the anchor frame of the cell where the track starts.

  *As implemented:* 04a appendix D, summarised in §7.
  - **Header:** 48 bytes, with the header's, each actor's and the sample's sizes, so a minor version can make any of them longer, and the sample table's offset.
  - **Records:** recorded actors 48 bytes, stationary actors 96, samples 64, the fields ordered by size so every one is naturally aligned, with reserved bytes.
  - **Ranges:** each recorded actor's samples are the next ones in the table, so the ranges cover it in actor order.
  - **Poses:** the box's centre, its rotation a unit quaternion `(w, x, y, z)` as in `avis_world.geo`; the extent is the full box.
- [x] `world_asset/actors.h`: read `actors.bin` into `recorded_actor` and `stationary_actor` lists, sorted by track id.

  *As implemented:* `read_actors(bytes or path, manifest, …)` → `actor_set {recorded, stationary}`, with `find_recorded(track_id)`. Both share `actor_box`: track id, class, extent, anchor, height offset and its flag.
  - **Order:** stationary actors are sorted by track id and then source drive, since one parked car can be listed by each drive that saw it.
  - **Refused:** another major is `unsupported_format_version`; anything else that doesn't fit is the new `actors_invalid` (sizes, order, ranges, cells, classes, drives, values that aren't finite, a rotation's norm off by more than 1e-6, times that don't increase).
  - **The pack:** `world_asset_pack::read_actors()` (and `actors_path()`). Without `actors.bin` a pack has no actors, unless its manifest lists `recorded_actors` or `stationary_actors`.
- [x] `world_asset/routes.h`: read `routes.yaml`: named routes (`f64` anchor-frame points, optional speed hints per vertex, and for `recorded_drive` its timed poses at the recorded rate), named spawns (a pose on the drivable surface, or a distance along a route). Conversion helpers to the run frame.

  *As implemented:* `parse_routes(text or bytes)` → `route_set {routes, spawns}`, both sorted by name, with `find_route` and `find_spawn`; the schema is in 04a appendix E.
  - **A route** has its own anchor cell, at least two points with no repeats in a row, speed hints one per point or none, and its timed poses as `track_sample`s.
  - **A spawn** is a `spawn_pose {anchor, pose}` or a `spawn_on_route {route, at_m}`, checked against the route's length, with an optional `speed_mps`.
  - **Refused:** another major is `unsupported_format_version`; anything else is the new `routes_invalid`, with the line, column and key path. The manifest's YAML checks moved into a private `yaml_reader.h` that both parsers share; numbers are read with `std::from_chars`, so Python's `repr` round-trips exactly.
  - **The pack:** `world_asset_pack::read_routes()`; a pack without `routes.yaml` has none. `scan_roots` reads each pack's routes for the summary's names, and lists a pack whose routes don't parse with the reason.
  - **Run frame:** `to_run_frame(route or spawn, run_frame)`, and for actors too: poses are carried through `anchor_to_run`, and the anchor becomes the run frame's. Something already in that frame is returned as it is.
- [x] Interpolation helpers used by the World (05 §6.1) and the world builder's tests: `pose_at(track, t)` (position `lerp` in `f64`, orientation `slerp`), `route_point_at(route, distance)` with the tangent.

  *As implemented:* in `actors.h` and `routes.h`.
  - **`pose_at(track or actor, time_ns)`** returns `std::optional<rigid_transform>`: a sample's own pose at its time, the interpolated one between samples (Eigen's slerp, the shorter way round), and nothing outside the track.
  - **`route_point_at(route, distance)`** returns `route_point {position, tangent, segment, speed_hint_mps}`, the distance clamped to the route. A vertex belongs to the segment after it. `route_length` sums the segments in the same order, so the length gives the last point exactly.

**Tests** (`test_world_asset_actors_routes.cpp`): the fixture's actors and routes read back; `pose_at` at a sample time returns the sample exactly and halfway the interpolated pose; `route_point_at(0)` is the first point and `route_point_at(length)` the last.

*As implemented:*
- **The fixture:** `make_world_asset_fixture.py` writes `actors.bin` and `routes.yaml` too, and the manifest lists `stationary_actors`, so its pinned hash changed again.
  - **Actors:** a person walking in Q and a car driving and turning in P, recorded; a parked van in Q, and a car parked in P that both drives list.
  - **Routes:** `recorded_drive` in P, with speed hints and timed poses, and `detour` in Q. **Spawns:** `start` and `middle` on `recorded_drive`, and `junction` at a pose.
- **Tests:** 9 cases.
  - **Actors:** the fixture's field by field. `pose_at`: every sample exactly, a half and a quarter between two samples, nothing outside, one sample, and the short way across 180°. The run frame against `anchor_to_run`, unchanged in its own frame, and a round trip.
  - **`actors.bin` in memory** (`[unit]`): a writer of its own, a newer minor with longer records and a reserved flag, another major, 24 malformed files and truncations.
  - **Routes:** the fixture's routes and spawns. `route_point_at` at 0, at the length, beyond both ends, inside a segment, on a vertex and at the middle spawn; a vertical segment. The run frame for routes, timed poses and spawns.
  - **`routes.yaml` in memory** (`[unit]`): an empty file, a newer minor with unknown keys, another major, and 27 invalid files naming their key.
  - **The pack:** the paths, missing `actors.bin` with and without actor capabilities, missing and broken `routes.yaml`. The scan test now checks the summary's names and a pack whose routes don't parse.

## 16.8 Sequence-pack readers
04 §4, §4.2, §4.3, §4.7, §4.8.

- [x] `dataset/pack_file.h`: the `.avs` pack file of format **3** (04 §4.2): header, stream descriptors, pages; memory-mapped. `stream_reader<Record>` checks the stream's field layout against the record type's declared layout (`stream_layout_mismatch`), and offers `size()`, `at(index)`, `find(timestamp)` (binary search over pages by their first record, then within the page), iteration.

  *As implemented:* `pack_file::open(path)` maps the file, and `from_bytes` reads one in memory. Either way the whole file is checked before anything is read, so the readers trust every page and timestamp afterwards.
  - **Checked** (`pack_invalid`): the signature and version 3; the page size; the descriptors (field 0 the `int64` timestamp, known types, each size its type's, fields packed in order, records that fit a page); the file size; each stream's pages (contiguous, linked both ways, in descriptor order, none empty, all full but the last); and timestamps that increase.
  - **`stream_reader<Record>`** is in `stream_reader.h`. A record type declares its field types (`layout`, timestamp first) and a `decode`. Besides the task's list, the reader has `operator[]` and `timestamp(index)`; `at(index)` and a stream that isn't there are `record_out_of_range`. `find` returns the last record at or before a time, empty before the first.
  - **Record types:** `frame_record`, `pose_record` (with `pose()` as a `geo::rigid_transform`), `ins_record`, `blob_index_record` (`camera_index` and `lidar_index` share it) and `camera_index_exposure_record`. `gps` and `orientation` aren't there: no pack writes them yet.
- [x] `dataset/blob_reader.h`: variable-size records (04 §4.2): an index stream `{timestamp, offset, size}` plus the `.avd` blob file (`"AVBL"` header); `read(index) → sender of bytes` through `async_file` (async reads for records, 04 §5). Payload decoders: camera image bytes (the source's encoding, unchanged) and `lidar_sweep` (`u32 point_count`, `u8 channel_mask`, positions as one block, channels in bit order).

  *As implemented:* `blob_reader::open(index pack file, blob path, stream)` copies the index entries, so the pack file needn't outlive it. It takes either index layout (`stream_layout_mismatch` otherwise).
  - **Checked at open** (`blob_invalid`): the header (`"AVBL"`, version 1, one payload per index record), and payloads back to back from offset 16 to the end of the file. A truncated file fails here. The header is read through a mapping that's closed again before any payload is read.
  - **`read(index)`** returns a `blob_read_sender` that completes with `std::vector<std::byte>` on an IO thread. An index past the end is `record_out_of_range`, and a short read (a file that shrank) is `blob_invalid`. The reader must outlive its reads: closing its file stops the reads that haven't finished.
  - **Payloads:** `decode_lidar_sweep` → `lidar_sweep {channels, positions, intensity, ring, time_offset_ns}`, `blob_invalid` for unknown channel bits or a size that isn't exactly what its points and channels take. A camera image needs no decoder at this layer: it's the encoded image unchanged (WIC decodes it), and its exposure and gain are in its `camera_index_exposure_record`s. Task 22 adds `camera_frames(sensor_id)`.
- [x] `dataset/box_reader.h`: the `.avb` box file (04 §4.3): static object table and the dynamic instance stream.

  *As implemented:* `read_boxes(bytes or path)` → `box_file {objects, frames, instances}`, with `find_object(id)` and `instances_of(frame)`. Rotations are `Eigen::Quaternionf` (stored w, x, y, z), corners are kept as the file has them.
  - **Checked** (`pack_invalid`): the signature, version 1 and the size the counts give; object ids increasing; `dynamic` 0 or 1; frame timestamps increasing; instance ranges consecutive and complete; instances in object id order within a frame, each of a dynamic object; finite values and extents that aren't negative. Rotations aren't checked for unit length: they're `f32`.
- [x] `dataset/sequence_manifest.h` and `rig.h`: `manifest.yaml` (04 §4.7: `avis_pack: 2`, `time_base_ns`, epoch, geo frame, frames, split, products, streams with hashes, content hash) and `rig.yaml` (04 §4.8: sensors with kind, model and intrinsics — `pinhole` with distortion, `mei`, `kannala_brandt` — extrinsics in Avis's convention, time source, kind-specific properties).

  *As implemented:* both parse through the YAML checks the world asset pack uses, which moved from `world_asset/yaml_reader.h` into `lib/avis/detail/yaml_reader.h`, now generic over the error kind. Errors are `pack_invalid` with the line, column and key path. Unknown keys are ignored, as in the world asset pack's files (the Python rig reader refuses them).
  - **`parse_sequence_manifest`** → `sequence_manifest`, with `find_stream`, `files()` (every file the manifest names, sorted) and `computed_content_hash()`. It checks the version, `local_enu`, the split and product names (or `products: none`), lidar channel names, `blob` with `blob_xxh3`, and that no file is named twice. `converted_from` is kept as its kind only.
  - **`parse_rig`** → `rig {vehicle, sensors}`, sensors sorted by id, with `find_sensor`. Intrinsics are a variant of the three camera models, exactly the model's keys, with positive integer sizes. Extrinsics are a `geo::rigid_transform` (unit within 1e-6, `w ≥ 0`). `properties` and `vehicle` are kept as text by key (nested values in YAML flow style), with `number_property(name)`.
  - **`open_sequence_pack(directory)`** → `sequence_pack {directory, manifest, rig}` reads the manifest and the rig it names.
- [x] `verify_hashes(pack) → sender`: checks each file's xxh3 against the manifest, for `avis-pack-inspect` and the World's load of recorded frames.

  *As implemented:* `verify_hashes(sequence_pack)` → `verify_hashes_sender`, which completes with `set_value()` and runs `check_hashes` (also public, on the calling thread) on a parallel worker.
  - **What it checks:** every file the manifest names, then the content hash against the files' hashes, like `verify_sequence_pack` in Python. It fails with the new `hash_mismatch` kind, whose message lists every file that differs; a missing file is an io error.
  - **Not checked:** the point cloud's tiles. The index's own hash is checked, but reading `tiles.avt` is the tile reader's, which this task doesn't have.

**Tests** (`[dataset]`, on task 18.2's tiny synthetic sequence fixture, checked into `tests/data/dataset/straight_drive/`; its layouts are in 04 §4.2, §4.3, §4.7, §4.8; its `rig.yaml` came with task 18.3, and `products` is a mapping of `{source, caveats}`):
- [x] Every stream of the fixture reads with the right record count, first and last timestamps; `find` returns the record at or before a timestamp.
- [x] A lidar sweep with `intensity | ring | time_offset` decodes with the channels in bit order; one without channels decodes too.
- [x] A wrong record type for a stream is `stream_layout_mismatch`; a truncated blob is `blob_invalid`; a changed byte fails `verify_hashes`.

*As implemented:* 16 cases in four files; the fixture's tests are `[dataset]`, the in-memory ones `[dataset][unit]`. `dataset_test_support.h` has the fixture's constants and writers of `.avs` bytes as `format_pack.py` writes them.
- **`test_dataset_pack_file.cpp`:**
  - **The fixture:** every fixed-size stream field by field, `ins` across its six pages, and `find` at, just before and just after every record.
  - **Errors:** wrong record types and missing streams or records.
  - **In memory:** three streams in 64-byte pages (one of them empty), and 23 malformed files.
- **`test_dataset_blobs.cpp`:**
  - **The fixture:** the camera's PNGs read back to back, two reads at once, and the lidar sweeps point by point.
  - **Sweeps in memory:** sweeps with no channels, some channels or no points, and five malformed payloads.
  - **Blob files:** the fixture's sweeps one byte short, six malformed blob files, an index with a gap, a stream that isn't an index, and a missing file.
- **`test_dataset_boxes.cpp`:** the fixture's two cars with their corners and per-frame instances, then 18 malformed files in memory.
- **`test_dataset_manifest.cpp`:**
  - **The fixture:** the manifest and rig field by field, with the content hash as recorded.
  - **`verify_hashes`:** passes on the fixture; fails on a flipped byte and on a changed content hash; and a missing file or manifest is an io error.
  - **In memory:** the optional parts of a manifest, the other camera models, and 17 invalid manifests and 15 invalid rigs, each naming its key.

## 16.9 Round trip with the world builder, docs
- [ ] `test_world_asset_synthetic.cpp` (`[world_asset]`): once task 18.9 has written `tests/data/worlds/synthetic/`, read it whole: manifest, every tile and LOD, face attributes, actors, routes, spawns; check the welded borders at every LOD and the classes the synthetic world was built with (road, kerb, wall, bridge deck, hole). This is the C++ side of 04b §11's "C++ tests reading the tool's output tiles".

  *Not done yet:* tasks 18.4–18.9 haven't been implemented, so there's no synthetic world to read. Until then the readers are tested on the hand-made `tests/data/world_asset/two_tiles/` pack (16.5–16.7), which `make_world_asset_fixture.py` writes with the same `avis_world.geo`. It has no bridge deck, hole or kerb, and no LOD beyond one level-19 mesh. This item stays open for when 18.9 lands, and 18.7's and 18.9's tests point here. *18.9 has landed:* the pack is checked in at `tests/data/worlds/synthetic/` (manifest hash `267bc9a2e2fcbc68` since 18.10, `65f103f46cd94f4e` before; `tools/world-builder/scripts/make_synthetic_world.py` documents its geometry, and its Python test checks the borders, the ground rule under the bridge and in the hole, and the `filled` faces). There's only one cell per LOD level, so "welded borders at every LOD" means between the four leaf tiles and against each LOD's cell border.
- [x] Update [04a](../design/04a-mesh-world.md) with the `index.bin`, `actors.bin` and `AVIS_face_attributes` layouts, and [08 §5](../design/08-scene-management.md#5-assets-gltf) with the extension spike's outcome and the hook.

  *As implemented:* the layouts went in with the steps that fixed them: `AVIS_face_attributes` in §6.2 and appendix A (16.4), `index.bin` in §6.2 and appendix C (16.5), and `actors.bin` in §7 and appendix D (16.7), as did `manifest.yaml` (appendix B) and `routes.yaml` (appendix E). 08 §5.1 has had the spike's outcome and the hook since 16.4, and the expected file hash since 16.6. This step adds:
  - **04a:** a status line, and §4's API block brought up to what 16.1 implemented (`result<cell_id>` from `from_xyz`, `from_value` and `from_string`, the level constants, `owning_tile`'s level, `run_frame`, the plate argument of `shift_epoch`), with an **As implemented** note on the id's bits, the ownership rule and the checks.
  - **08 §5.1:** the spike's sentence is in the past tense, and says why the importer reads the extensions itself.
- [x] Add rows to the [README](README.md), and an **As implemented** section here.

  *As implemented:* the README's three open points for 16 were already marked resolved. This step adds the plate-motion point (settled) and four rows for what 16 found, and the task's row says what 16.9 is waiting for.

## As implemented
Each step's differences from the plan are recorded in its own section, and 04a, 04 §5 and 08 §5 were updated as the steps went, so those notes are the history and the design documents the reference. Across the steps:
- **Done:** 16.1–16.8, and 16.9's documents. 16.9's synthetic-world test waits for task 18.9.
- **The components** (`AVIS_LIB`):
  - `avis::geo`: geodetic and ECEF, cell ids, anchor frames, tile corners, border planes and ownership, run frames, headings and plate motion, matching the Python twin through the golden vectors
  - H3 removed
  - the class table, generated at build time from `data/world/class_table.yaml` by `AVIS_CLASS_TABLE_GENERATOR`
  - the importer's glTF extension hook, and the `AVIS_face_attributes` handler
  - the world asset pack: manifest, index, `scan_roots`, tile loading, run-frame conversion and welding, tile payloads, world bounds, actors, routes and spawns
  - `avis::dataset`: pack files and typed stream readers, blob readers and lidar sweeps, boxes, the sequence manifest, the rig and hash verification
- **The data:** the hand-made world asset pack `tests/data/world_asset/two_tiles/` (written by `tools/world-builder/scripts/make_world_asset_fixture.py`); task 18.1's golden vectors and task 18.2's sequence fixture.
- **Found on the way:**
  - fastgltf keeps no JSON of extensions it doesn't know, so the importer reads Avis's extensions from the document itself (16.4).
  - `cell_id`'s constructors from files and strings return `result`, unlike 04a §4's first draft (16.1).
  - The class table is generated by a small C++ program, not by `dt` or a CMake script (16.3).
  - The glTF importer checks an expected file hash before parsing, for the tile loader (16.6).
  - Welding matches diagonal neighbours too, and doesn't join tiles of different levels (16.6).
  - The world asset pack's YAML checks are shared with the dataset readers in `lib/avis/detail/yaml_reader.h`, and the dataset readers have their own error domain, with a `hash_mismatch` kind (16.7, 16.8).
- **Tests:** 71 test cases: 19 `[geo]`, 32 `[world_asset]`, 16 `[dataset]` and 4 glTF extension tests. The full Debug suite passed in 16.8 (1,065 test cases). The Release and ASan runs are left to you.
- **Open for later tasks:**
  - the synthetic-world test (16.9, after 18.9)
  - point-cloud tiles: verifying `tiles.avt` and a tile reader (when a component reads the fused points)
  - `gps` and `orientation` stream types, once a pack writes them
  - texture-level extension objects and `AVIS_texture_ktx2` (task 22), and camera frames from a sequence pack (task 22)
  - tiles of different levels aren't welded to each other

## Acceptance criteria
- `avis::geo` passes every shared golden vector; its tile corners and ownership rule make neighbouring tiles meet exactly.
- The world asset pack reader reads the manifest, the index (with pinned cell versions), tiles with their per-face attributes, actors, routes and spawns, and refuses unknown major versions.
- Tiles convert to welded `f32` run-frame meshes, and tile payloads are byte-identical for the same tile, filter and LOD.
- The sequence-pack readers read format 3 packs with variable-size records and verify their hashes.
- H3 is gone from `external/`.
- All tests pass in Debug, Release and ASan.

## Open points
- *(Resolved in 16.3: as proposed, through a build-time generator.)* **One class table for C++ and Python.** Proposed: `data/world/class_table.yaml` as the only source, compiled into a C++ header at build time and read by the world builder; a test on each side checks the version. Alternative: a C++ table and a Python table checked against each other by a test.
- *(Resolved: binary as proposed. `AVIS_face_attributes` in 16.4, `index.bin` in 16.5 and `actors.bin` in 16.7, in 04a §6.2, §7 and appendices A, C and D.)* **The binary layouts** of `index.bin`, `actors.bin` and `AVIS_face_attributes` aren't fixed by 04a; this task fixes them (16.4, 16.5, 16.7) and writes them back into 04a, so task 18 writes them. A YAML or JSON index would be simpler to write from Python but slower to search; the index is memory-mapped, so binary is proposed.
- *(Resolved in 16.6: as proposed.)* **Where tile conversion lives.** 05 §5.1 puts the load-time conversion in the World's world store. Proposed: the pure parts (load, run-frame conversion, welding, payload derivation) in `avis::world_asset`, so the Workbench and tests share them; residency and BVHs stay in the World.
- *(Settled in 16.1: implemented, with Eurasia's ITRF2020 rotation rate as the table's one row, tested against the golden vectors.)* **Plate motion.** Implemented and tested now, used from milestone 5 (fusion of drives years apart). It can be left as a stub that returns the point unchanged if the pole table needs a source decision.
