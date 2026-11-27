# 04a — The Mesh World

> This document fixes **what the world is** at run time: a geo-referenced triangle mesh built from a recording. It covers the reference frames and the axis convention every Avis component shares, the quadtree index that names and places every piece of the world, the `avis::geo` component, Avis's class table, and the **world asset pack** format that the conversion tool writes ([04b](04b-world-conversion.md)) and the World reads ([05](05-world.md)). Source: [`idea-world.md`](../idea-world.md) §1, §3, §5, §6; decisions D-202, D-203, D-251 to D-272 ([99](99-decisions-and-open-questions.md)).

> **Status:** the run-time side is implemented in [task 16](../tasks/16-geo-and-world-assets.md) (2026-11-27): `avis::geo`, the class table, `AVIS_face_attributes` and the world asset pack reader. The binary layouts it fixed are in the appendices, and **As implemented** notes record where the code departs from the first draft. The writer is [task 18](../tasks/18-world-builder.md).

## Code placement

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| Frames, datum, quadtree ids, anchors, conversions (`avis::geo`) | `avis::geo` | `AVIS_LIB` | `include/avis/geo/`, `lib/avis/geo/` |
| Golden test vectors shared by C++ and Python | — | — | `tests/data/geo/golden_vectors.json` |
| World asset pack reader (index, manifest, tiles, actors, routes) | `avis::world_asset` | `AVIS_LIB` | `include/avis/world_asset/`, `lib/avis/world_asset/` |
| Class table (§5), generated at build time from `data/world/class_table.yaml`, which the world builder reads too | `avis::world_asset` | `AVIS_LIB` (generator `AVIS_CLASS_TABLE_GENERATOR`) | `include/avis/world_asset/class_table.h`, `lib/avis/world_asset/class_table*.cpp`, `data/world/class_table.yaml` |
| `AVIS_face_attributes` glTF extension (reading) | `avis::world_asset` | `AVIS_LIB` | `lib/avis/world_asset/face_attributes.*` |
| `AVIS_texture_ktx2` glTF extension and the KTX2 reader (tile textures by hash) | `avis::scene` | `AVIS_LIB` | `lib/avis/scene/assets/` ([08 §5](08-scene-management.md#5-assets-gltf)) |
| Python twin of `avis::geo` and the pack writer | `avis_world` (Python) | — | `tools/world-builder/src/avis_world/geo.py`, `…/pack.py` ([04b](04b-world-conversion.md)) |

## 1. The world

| Part | What it is | Made from |
|---|---|---|
| **Static mesh tiles** | Triangles per quadtree leaf tile (about 25 m, §3.2), with LODs, cut at tile borders so neighbours match without cracks | Lidar (and optionally images), after removing what moves and what could move ([04b §5](04b-world-conversion.md#5-removing-what-moves-and-what-could-move)) |
| **Per-face attributes** | Class, material, lidar reflectivity, `filled` and `changed` flags; texture coordinates into colour textures | Labels, recorded intensities, camera images ([04b §8](04b-world-conversion.md#8-appearance-labels-and-reflectivity)) |
| **Ground and drivable surface** | Two flags per class (§5): **ground** is every surface a wheel can stand on, below the slope limit; **drivable** is where a car should be, a subset. Everything that isn't ground is an **obstacle**. | Classes on the mesh |
| **Geo-reference** | Placement through the quadtree index; each tile stored in its anchor cell's ENU frame; one run frame per run (§2, §3) | Poses and GNSS |
| **Actors** | Everything of a movable class, never part of the static mesh: **recorded actors** with a track, **stationary actors** (parked vehicles and bicycles) with one pose; a box each (§7) | Boxes or detections |
| **Routes and spawns** | Polylines on the drivable surface (for example the recorded drive), and named start poses (§7) | Poses |
| **Provenance** | Recordings, pipeline version and configuration, per-tile quality (coverage, pose quality, absolute accuracy), each drive's sun position | The conversion |

What travelling through the world means at run time ([05](05-world.md)):
- **Ground**: a ray cast downwards onto the ground faces, drivable or not; the answer says whether the face is drivable. Bridges and overpasses work, because the mesh isn't 2.5D.
- **Contacts**: a vehicle's contact mesh against obstacle faces, actors and other vehicles, as plain geometry.
- **Leaving the world**: where the mesh ends, `ground` reports `no_ground` and the Workbench shows the boundary. The mesh covers only what the recording saw.
- **Point clouds, ground grids and annotation boxes** are **inputs** of the conversion, not world content ([04 §4](04-scenario-and-dataset.md#4-sequence-pack-format)).

## 2. Reference frames

### 2.1 The standard
Decided in D-203:

1. **Reference**: geodetic coordinates on the WGS84 ellipsoid, realised as **ITRF2020 at reference epoch 2020.0** for everything stored globally. A recording keeps its own epoch in its manifest; the conversion corrects plate motion with the ITRF2020 plate-motion model when recordings years apart are merged (it may be left off until then, but epochs are recorded from the start). Heights are **ellipsoidal**; a geoid model id is stored only for showing heights to people and for map import and export.
2. **Working frames are all ENU** (x east, y north, z up, right-handed): an **anchor frame** per level-16 cell for storage (§3.4) and one **run frame** per run for computation (§2.3).
3. **Map projections** (UTM, national grids, a source's own frame such as KITTI-360's Mercator) appear **only at the boundary**: adapters convert from them at ingest, map import and export convert to them. Never inside Avis.
4. **Angles**: yaw is counter-clockwise about z from the frame's x axis (east), so a vehicle with yaw 0 faces east. Records for people and GNSS-style outputs add a compass heading (clockwise from north) as a separate field, never in place of yaw.

| Frame | Defined by | Used for | Precision |
|---|---|---|---|
| Geodetic reference | WGS84 ellipsoid, ITRF2020, epoch 2020.0 | Manifests, GNSS records, map exchange, cell definitions | `f64` degrees and metres |
| Anchor frame | ENU at the centre of a level-16 cell, on the ellipsoid | Storing tiles, actor tracks, routes; fusing drives | `f64` tile origins, `f32` vertices |
| Run frame | ENU at the anchor of the run's start cell; its origin is the only origin at run time | Everything at run time: poses, sensors, queries, scene stream, rendering | `f64` motion, `f32` geometry (§2.4) |
| Body frames (vehicle, actor, sensor) | The run frame's convention carried by the body | Mounts, sensor payloads, model inputs | `f32` within a body |

### 2.2 One axis convention for every frame
Every Cartesian frame is right-handed, z up, in metres, and differs from the others only by a rigid transform, never by an axis swap:

| Frame | x | y | z | Identity pose means |
|---|---|---|---|---|
| World frames (anchor, run) | East | North | Up | — |
| Body frames (vehicle, actor) | Forward | Left | Up | Facing east, level, at the frame origin |
| Sensor frames | Along the boresight (camera viewing direction, lidar 0° azimuth) | Left | Up | Looking along the body's x axis |

- The **vehicle origin** is the rear-axle centre on the ground. A vehicle's pose is the transform from the vehicle frame to the run frame, nothing else.
- **Camera optical axes** (z forward, x right, y down) are confined to camera models and the renderer's view matrix; intrinsics stay standard.
- **glTF y up → z up** is applied once per stored tile at load (glTF requires y up). Everything the World hands out is already z up.
- Source conventions (optical frames, vendor lidar frames, NED, projections) are converted **only at ingest**, in the adapter ([04b §2.3](04b-world-conversion.md#23-adapters)).

### 2.3 Run frame
A run computes in **one** ENU frame, anchored at the centre of the level-16 cell that contains the first spawn point (or a cell the scenario names). At load the World transforms each needed tile from its anchor frame into the run frame with one `f64` rigid transform per anchor cell (`anchor_to_run`), then works in run-frame coordinates directly. Poses, samples and query answers reach hosts and the Workbench in the run frame; only tiles stay in their anchor frame, so they can be cached across runs, with `anchor_to_run` alongside.

- The run frame exists only once a scenario is loaded: the World reports it in its `load` reply and in `world_info` ([02 §5.5](02-communication.md#55-load-world)), as `run_frame {anchor_cell, origin_wgs84, datum, epoch}`.
- A run stays within **10 km** of its anchor (at 10 km "up" is off by about 0.09°); the World warns beyond that. A floating origin is out of scope.

### 2.4 Precision
**`f64` for motion, `f32` for geometry, one origin** (D-203). Poses, velocities, actor tracks and routes are `f64` in the run frame. Geometry (mesh vertices, sensor points, render data, BVH) is `f32` in the run frame, or relative to a tile origin for stored tiles. At 10 km an `f32` resolves about 1 mm (0.06 mm at 500 m). Stored tiles keep an `f64` tile origin with `f32` vertices; the World converts them at load into `f32` run-frame vertices. That load-time step is the only coordinate conversion between storage and simulation. Time stays `int64` nanoseconds.

## 3. Geospatial index

A custom **quadtree over the Web Mercator plane** (EPSG:3857 tiling, `z/x/y`) names and places every piece of the world. Mercator defines only the cells, never geometry, which is ENU. No S2, no H3: a few hundred lines of Avis code, no dependency (D-203).

### 3.1 What it brings
- No world-size limit: every cell is small, so `f32` geometry is precise anywhere.
- Global, deterministic names: a 64-bit cell id names the same place everywhere; tile keys are `cell id + content hash`.
- Finding what exists ("which worlds cover this street?") is set operations on cell ids.
- The anchor cell is the unit of fusion and versioning ([04b §9](04b-world-conversion.md#9-fusing-several-drives)); a world asset pack is a selection of cells.

### 3.2 Levels
Edge length = 40 075 km × cos(latitude) / 2^level. **Fixed worldwide** (D-260):

| Level | Edge at the equator | Edge at 49° (Karlsruhe) | Role |
|---|---|---|---|
| 14 | 2.4 km | 1.6 km | Coarse catalogue and coverage |
| **16** | 611 m | 401 m | **Anchor cell**: one ENU frame; unit of fusion and versioning |
| 17–19 | 306–76 m | 200–50 m | Coarser LODs |
| **20** | 38 m | 25 m | **Leaf tile**: one mesh tile |

Between the equator and 60° the size varies by a factor of 2, which streaming, LODs and per-tile budgets absorb. Changing the levels later means re-cutting every mesh.

### 3.3 Ids
A 64-bit integer: the level in the top 5 bits, then the `x` and `y` bits interleaved (Morton order), so a parent is a shift away and nearby cells have nearby ids. Logs, files and people use the `z/x/y` string form.

### 3.4 Anchor frames
Each level-16 cell has an ENU frame whose origin is the cell's centre on the ellipsoid (height 0). It follows from the cell id alone; nothing is stored per cell except the datum. Neighbouring anchor frames differ by rotations of about 0.005°, small but never ignored.

### 3.5 Tiles and borders
Decided in D-251:

- Each level-20 tile stores its triangles in its **anchor cell's frame**: an `f64` tile origin, `f32` vertices relative to it. LODs (levels 17 to 19) are merged and simplified children, in the same anchor frame.
- **Cutting**: each tile edge is the **vertical plane** through its two corners that contains the up direction at the edge's midpoint (over 25 m a parallel differs from that straight line by about 0.01 mm). Corners are computed once, in `f64` ECEF, from the cell id, so neighbours' shared edges match in any frame. The same rule decides which tile owns a point on a border.
- Border vertices are snapped to their edge, **never moved or removed by simplification**, and welded at load, so every LOD of a tile meets its neighbours without cracks or skirts.
- **Welding at load** (task 16.6, `world_asset::weld_borders`): a border vertex is one within 1 mm of one of its tile's border planes, found in ECEF. Neighbouring tiles of the same level (sharing an edge or a corner) match each border vertex to the nearest of the neighbour's on that edge or corner. Matches within 1 mm take the value of the copy in the tile with the lowest id; the others are reported as data warnings and left where they are.

## 4. `avis::geo`

One small component with every conversion, used by the World, the Driver Host and the Workbench:

```cpp
namespace avis::geo
{
    struct geodetic { double latitude_deg, longitude_deg, height_m; };        // ellipsoidal height
    enum class realisation : std::uint8_t { itrf2020 = 1 };
    struct datum    { geo::realisation realisation; double epoch; };          // ITRF2020 at 2020.0 by default

    inline constexpr std::uint8_t catalogue_level = 14, anchor_level = 16;    // §3.2
    inline constexpr std::uint8_t coarsest_lod_level = 17, finest_lod_level = 19, leaf_level = 20;

    class cell_id                                                             // §3.3
    {
    public:
        static result<cell_id> from_xyz(std::uint8_t level, std::uint32_t x, std::uint32_t y);
        static result<cell_id> from_value(std::uint64_t value);
        static result<cell_id> from_string(std::string_view text);            // "z/x/y"
        static cell_id containing(const geodetic& point, std::uint8_t level);
        std::uint8_t level() const; std::uint32_t x() const, y() const;
        cell_id parent() const; cell_id ancestor(std::uint8_t level) const;
        std::array<cell_id, 4> children() const; bool contains(cell_id other) const;
        std::string to_string() const;                                        // "z/x/y"
        std::uint64_t value() const;
        auto operator<=>(const cell_id&) const = default;                     // by value
    };

    Eigen::Vector3d to_ecef(const geodetic& point);
    geodetic        to_geodetic(const Eigen::Vector3d& ecef);
    Eigen::Matrix3d enu_basis(const geodetic& point);

    struct rigid_transform                                                    // apply, inverse, * to compose
    { Eigen::Vector3d translation; Eigen::Quaterniond rotation; };
    rigid_transform anchor_frame(cell_id anchor);                             // ENU of the anchor → ECEF
    rigid_transform anchor_to_run(cell_id anchor, cell_id run_anchor);
    std::array<Eigen::Vector3d, 4> tile_corners_ecef(cell_id tile);           // §3.5: SW, SE, NE, NW
    std::array<border_plane, 4>    tile_border_planes(cell_id tile);
    cell_id owning_tile(const Eigen::Vector3d& point_in_anchor, cell_id anchor, std::uint8_t level = leaf_level);
    cell_id owning_tile_ecef(const Eigen::Vector3d& point_ecef, std::uint8_t level = leaf_level);

    struct run_frame { cell_id anchor; geodetic origin_wgs84; geo::datum datum; };   // §2.3
    result<run_frame> make_run_frame(cell_id cell, datum datum = default_datum);
    double distance_from_run_anchor(const Eigen::Vector3d& point_in_run);

    double yaw_to_heading_deg(double yaw_rad);                                // §2.1 rule 4
    double heading_deg_to_yaw(double heading_deg);
    geodetic shift_epoch(const geodetic& point, double from_epoch, double to_epoch,
                         geo::plate plate = geo::plate::eurasia);             // ITRF2020 plate motion
}
```

- No dependency beyond Eigen. PROJ (through `pyproj`) is used only by the Python tools, for map projections at the boundary.
- **As implemented** (task 16.1, `include/avis/geo/`): the block above is the API in short; the headers have the rest (`geodetic_to_anchor`, `border_plane`, `plate_velocity_ecef`, the WGS84 constants).
  - **Fallible construction:** `from_xyz`, `from_value` and `from_string` return `result<cell_id>`, since their input comes from files and people: a level or coordinate out of range is `invalid_configuration`, and a malformed string a `parse` error. `containing` can't fail: latitudes beyond the Mercator square are clamped to the edge rows, and longitude 180° maps to −180°.
  - **The id's bits:** the level in bits 59–63, then bit `i` of `x` at bit `2i + 1` and of `y` at bit `2i`, so levels 0–29.
  - **Ownership:** a tile owns its west and north borders. The column is decided with the meridian planes first, then the row with that column's parallel planes.
  - **Programming errors** (`parent` of the level-0 cell, an anchor frame of a cell that isn't at level 16) are `AVIS_CHECK`s.
- The Python tools implement the same maths in `avis_world.geo`. Both are tested against **one shared set of golden test vectors** (points, cells, corners, anchors, transforms, epoch shifts) in `tests/data/geo/golden_vectors.json`, so C++ and Python can't drift apart.

## 5. Classes, ground and drivable

Every face carries one class from **Avis's own table** (D-253); each source's labels and each segmenter's are mapped onto it, so no world depends on a dataset's label ids. Class ids are stable within the pack's major version.

| Group | Classes | Ground | Drivable | Default friction |
|---|---|---|---|---|
| Driving surfaces | road, parking | yes | yes | 0.8 |
| Other ground | sidewalk, kerb, terrain, rail track | yes, below the slope limit | no | 0.7, 0.7, 0.5, 0.4 |
| Structures | building, wall, fence, guard rail, bridge, tunnel | no | no | — |
| Street furniture | pole, traffic sign, traffic light, other static object | no | no | — |
| Vegetation | vegetation | no | no | — |
| Movable (never in the static mesh) | car, truck, bus, van, caravan, trailer, motorcycle, bicycle, person, rider | — | — | — |
| Fallback | unknown | from geometry | from geometry | 0.7 |

- **Slope limit: 30°.** A ground-class face steeper than that is an obstacle: kerb sides are obstacles, kerb tops ground. Bridge decks and tunnel floors are labelled road where they carry traffic.
- **Drivable** (road, parking) is where a car should be; leaving it is a timeline event, not a contact (D-258).
- **Materials**: each class has a default material with a friction coefficient and a rolling-resistance hint, reported by `world_info`; models may override them.
- How faces get their class is part of the conversion ([04b §8.2](04b-world-conversion.md#82-classes-on-faces)).

## 6. World asset pack

### 6.1 Layout

```
<pack_root>/<world_id>/
  manifest.yaml                 # format version, provenance, drives, datum, capabilities, settings (§6.2)
  index.bin                     # tile index (§6.2)
  tiles/<anchor z_x_y>/<tile z_x_y>.<lod>.<hash>.glb     # one glTF per tile and LOD
  textures/<hash>.ktx2          # colour textures: KTX2, BC7 sRGB, full mip chain, no supercompression (D-304); shared between LODs
  actors.bin                    # recorded and stationary actors (§7)
  routes.yaml                   # routes and spawns (§7)
```

### 6.2 Index and manifest
Decided in D-256:

- **Tiles**: glTF 2.0 per tile and LOD: full detail at level 20, coarser LODs at 17 to 19. Per-face attributes (class, material, reflectivity, `filled`, `changed`) are stored in the Avis glTF extension **`AVIS_face_attributes`**, one array per attribute indexed by triangle, since glTF has only per-vertex attributes. Textures are KTX2 files referenced through a second Avis extension, **`AVIS_texture_ktx2`**: glTF's own `KHR_texture_basisu` is for Basis Universal data, which Avis doesn't use (D-304). Both Avis extensions are listed as used, never as required, and a tile references each texture by its hash, resolved by the loader ([08 §5](08-scene-management.md#5-assets-gltf), D-305).
  - **`AVIS_face_attributes`** (fixed by task 16.4, schema in [appendix A](#appendix-a-avis_face_attributes)): on each mesh primitive with triangles, four accessor indices: `class`, `material`, `reflectivity` and `flags`. Each accessor is `SCALAR` `UNSIGNED_BYTE` with one element per triangle, in glTF's triangle order.
    - **Values:** `class` is an id of the class table (§5). `material` is 0 for the class's default material; other values are reserved. `reflectivity` is 0–255 for 0–1. `flags` has bit 0 `filled` and bit 1 `changed`; the other bits are reserved (written 0, ignored when read).
    - **Refused:** a count that differs from the triangle count, or a class id outside the table, fails the tile with `face_attributes_invalid`.
- **Index**, keyed by tile id, LOD and cell version: each entry has the anchor cell, the tile origin (`f64x3`, anchor frame), the AABB, the xxh3 hash of the glTF, the texture hashes, the source drive, and an optional, empty-by-default **appearance slot** (asset reference, kind, hash) reserved for a later camera appearance layer; readers ignore kinds they don't know (D-257).
  - **`index.bin`** (fixed by task 16.5, byte layout in [appendix C](#appendix-c-indexbin)): a 32-byte header (`"AVWI"`, format version, sizes, counts), then 104-byte entries sorted by `(tile, lod, cell version)`, then a table of `u64` texture hashes that entries refer to by range. Little-endian, memory-mapped by the reader.
    - **Tiles and LODs:** an entry's tile is the cell its mesh covers, and its LOD is that cell's level (17–20). Every tile lies in one anchor cell, whose frame it's stored in.
    - **Versions:** the file may hold several cell versions of a tile; the reader answers only for the version the manifest pins for the tile's anchor. An anchor the manifest doesn't pin is refused.
    - **Growing:** a newer minor version may make the header or the entries longer (their sizes are in the header); readers skip what they don't know.
  - **A tile's glTF** (task 16.6): positions are relative to the entry's tile origin, in the anchor frame's axes as glTF's y up (glTF `(x, y, z)` is anchor `(x, −z, y)`). Every mesh node of the file is part of the tile, with its transform, in node and then primitive order; each primitive has triangles and `AVIS_face_attributes`. The loader checks the file's xxh3 against the entry before parsing it.
- **Manifest**: `format_version {major, minor}`, `world_id`, name, licence, the datum and the recordings' epochs, the drives (id, recording id (the directory of its sequence pack under the World's dataset roots, [04 §4.1](04-scenario-and-dataset.md#41-layout)), time window, sun position, and which is the **main drive**), the pinned **cell version** per anchor cell, capabilities (`recorded_actors`, `stationary_actors`, `semantics`, `textures`, `reflectivity`), the class table version, the reconstruction settings, per-tile quality, the tool version, configuration and `uv` lock-file hash. The schema is in [appendix B](#appendix-b-manifestyaml) (fixed by task 16.5).
- A scenario pins its world by **id and manifest hash** ([04 §2.3](04-scenario-and-dataset.md#23-world-setup)): xxh3 over the bytes of `manifest.yaml`.
- **The catalogue:** the World scans each of its `worlds.roots` ([01 §7](01-system-architecture.md#7-configuration)) for directories with a `manifest.yaml` and opens each as a pack. A pack it can't use (an unknown major version, a broken index, a world id another root already serves) is listed with the reason, not skipped silently.

### 6.3 Tile payloads
**Tile payloads** for hosts ([02a §7.2](02a-world-host-protocol.md#72-tile-fetch-by-key)) are **derived** from a stored tile, never stored: converted to z up in the anchor frame, laid out as positions, indices and the per-face arrays, filtered by class and LOD. The derivation is pure and deterministic, so a payload is content-addressed by the stored tile's hash plus filter and LOD, and every run gets the same bytes.

As implemented (task 16.6, `world_asset::derive_tile_payload`): the bytes are the `tile_payload` message body (02a §7.2). The LOD is the stored tile's.
- **Filters**, with each face's slope from its winding:
  - `ground` keeps ground-class faces, and `unknown` ones, at most the slope limit steep (§5);
  - `drivable` keeps drivable-class faces at most the slope limit steep;
  - `obstacle` keeps every face that isn't ground, and `all` every face.
- **Layout:** the faces that pass in the tile's order, and only the vertices they use, in the tile's order, with the indices renumbered. Normals are always present.

### 6.4 Versions
- The pack and its manifest carry a **format version**: append-only changes keep the major version, and readers refuse an unknown major.
- Every fusion of a cell produces a new, **immutable cell version**; tiles are content-addressed, so older versions stay readable. A world's manifest pins one version per anchor cell. Adding a drive creates new cell versions and a new world manifest; scenarios that pin the old manifest keep working and keep their results (D-259).
- Builds are **deterministic regardless of thread count** ([04b §10](04b-world-conversion.md#10-determinism-and-repeatable-builds)), so hashes change only when something changed.

## 7. Actors, routes and spawns

- **Recorded actors**: `track_id`, class, box extent, and a track of `{time_ns, pose f64}` samples in the anchor frame of the cell where the track starts, plus the measured **height offset** to the ground below (flagged above 10 cm, including stationary actors on filled road) for the Workbench to show (D-225).
- **Stationary actors**: `track_id`, class, box extent and one pose. Kept per drive, never merged across drives.
- **Routes**: named polylines (`f64` anchor-frame points with optional speed hints per vertex), for example `recorded_drive`, which also keeps the recorded drive's timed poses.
- **Spawns**: named start poses, either a pose on the drivable surface or a distance along a route.
- All of them belong to the world's **main drive** for a fused world.

As implemented (task 16.7, `world_asset/actors.h` and `routes.h`):
- **`actors.bin`** ([appendix D](#appendix-d-actorsbin)): a 48-byte header (`"AVWA"`, format version, sizes, counts), the recorded actors, the stationary actors, then the track samples, which each recorded actor refers to by range. Little-endian, every field naturally aligned.
  - **Poses** are the box's centre and orientation (body x forward, z up), box frame → the anchor frame of the cell where the actor starts; rotations are unit quaternions `(w, x, y, z)`, as in `avis_world.geo`. The extent is the box's full length, width and height.
  - **Order:** recorded actors by track id; stationary actors by track id and source drive, since they're kept per drive.
  - **`height_offset`** is the box's bottom above the ground below, in metres; `height_offset_large` is the 10 cm flag (D-225).
- **`routes.yaml`** ([appendix E](#appendix-e-routesyaml)): a route has an anchor cell, its points in that cell's frame, optional speed hints, and optional timed poses (`recorded_drive`); a spawn is either a pose in an anchor frame or `on_route` with `at_m`, and may give a speed.
- **Reading:** `read_actors` and `parse_routes`, or `world_asset_pack::read_actors` and `read_routes`. A pack without `actors.bin` has no actors, unless its manifest lists `recorded_actors` or `stationary_actors`; one without `routes.yaml` has no routes. The catalogue's summary lists the route and spawn names.
- **Interpolation** (05 §6.1): `pose_at(track, t)` returns a sample's own pose at its time, and between two samples the position linear in `f64` and the rotation by slerp; nothing before the first sample or after the last. `route_point_at(route, distance)` gives the point, the unit tangent of its segment and the interpolated speed hint, the first point exactly at 0 and the last at the route's length.
- **Run frame:** `to_run_frame` carries actors, routes and spawns through `anchor_to_run` into the run frame, which is the run anchor's anchor frame.

## 8. Appearance

- **Textures** come from camera images, **one drive per tile**: the most recent drive that saw the tile well enough, which is also the one that wins geometry conflicts, so no tile mixes lighting from different days. Each tile's index entry names its source drive, whose sun position is in the manifest (§6.2).
- **Baked lighting is accepted** (D-269). Each drive's sun position (from time and place) is in the manifest. **A run renders with one sun**: the main drive's; tiles textured from another drive keep their own baked lighting, and the Workbench's debug view can mark them. A scenario may override the sun (`visualization.environment.sun`), which raises a warning marker that baked shadows won't match (D-272).
- **Holes in camera images** (D-271): rays that leave the mesh upward see a sky drawn from the sun; small holes (up to the configured size, about 1 m²) are filled at conversion with Poisson patches and flagged `filled`; large gaps, the world's edge and anything beyond the cameras' far ring show a neutral backdrop colour, and label images mark those pixels `void`.
- **Camera realism target: the textured mesh** (D-257). Photoreal appearance layers aren't planned; the appearance slot (§6.2) keeps a place for them.
- **Licence**: a mesh built from KITTI-360 is a derived work under CC BY-NC-SA 3.0 (D-09). Images of own recordings are blurred for privacy before texturing ([04b §8](04b-world-conversion.md#8-appearance-labels-and-reflectivity)).

## Appendix A. `AVIS_face_attributes`

The extension's JSON, as the world builder writes it (task 18.7) and `avis::world_asset::read_face_attributes` reads it (task 16.4). It's on a mesh primitive whose `mode` is triangles, strip or fan. The file lists the extension in `extensionsUsed`, never in `extensionsRequired`.

```json
"meshes": [{ "primitives": [{
    "attributes": { "POSITION": 0, "NORMAL": 1 },
    "indices": 2,
    "extensions": {
        "AVIS_face_attributes": { "class": 3, "material": 4, "reflectivity": 5, "flags": 6 }
    }
}]}]
```

| Member | Accessor | Meaning |
|---|---|---|
| `class` | `SCALAR`, `UNSIGNED_BYTE` (5121), `count` = triangles | Class id of the class table (§5), checked against it |
| `material` | the same | 0 = the class's default material; 1–255 reserved for a pack's material table |
| `reflectivity` | the same | Lidar reflectivity ρ, `round(ρ · 255)` |
| `flags` | the same | Bit 0 `filled` (hole-filled, not observed), bit 1 `changed` (differs from the earlier cell version); bits 2–7 reserved, written 0 and ignored when read |

- **All four members are required**, and each is a non-negative integer accessor index. Other members are ignored, so they can be added later without a new major version.
- **Accessors:** `normalized` isn't checked. Sparse accessors are read like any other, but the writer doesn't use them.
- **Triangle order:** element *i* belongs to triangle *i* in glTF's order. For strips and fans, that's the order in which the triangles are formed, after the last incomplete triangle is dropped.

## Appendix B. `manifest.yaml`

As the world builder writes it (task 18.7) and `avis::world_asset::parse_manifest` reads it (task 16.5). Keys this version doesn't list are ignored, so a minor version can add them.

```yaml
format_version: { major: 1, minor: 0 }     # another major is refused (unsupported_format_version)
world_id: kitti360_2013_05_28_drive_0000   # letters, digits, '_', '-', '.'; also the pack's directory name
name: KITTI-360 drive 0000
licence: CC BY-NC-SA 3.0
datum: { realisation: itrf2020, epoch: 2020.0 }
drives:                                     # at least one; index.bin's source_drive counts in this list
  - id: drive_0000                          # unique
    recording_id: 2013_05_28_drive_0000_sync   # <dataset root>/<recording id>/ (04 §4.1)
    time_window: { start_ns: 0, end_ns: 120000000000 }   # on the recording's clock, end ≥ start
    epoch: 2013.41                          # the recording's epoch (decimal year)
    sun: { azimuth_deg: 151.5, elevation_deg: 58.2 }      # azimuth 0 … 360 from north, elevation −90 … 90
    main: true                              # exactly one drive; false when left out
cell_versions:                              # at least one; level-16 cells
  "16/34297/22504": 2
capabilities: [semantics, reflectivity, textures]   # names this build doesn't know are kept apart, not refused
class_table_version: 1                      # newer than the reader's table: unsupported_format_version
reconstruction:                             # optional, any nesting; read as dotted keys with text values
  tsdf: { truncation_voxels: 3 }
tile_quality:                               # optional; level-20 tiles in a pinned anchor, each once
  - { tile: "20/548759/360071", coverage: 0.95, pose_quality: 0.97, absolute_accuracy_m: 0.04 }
tool: { version: 0.1.0, configuration_hash: 00112233445566ff, lock_hash: 8899aabbccddeeff }   # 16 lowercase hex digits
```

- **Errors:** YAML that doesn't parse, a missing or mistyped key, or a value out of range is `manifest_invalid`, with the line, column and key path.
- **Checked when a pack opens:** `world_id` is the directory's name, and the class table version isn't newer than the reader's.

## Appendix C. `index.bin`

As the world builder writes it (task 18.7) and `avis::world_asset::tile_index` reads it (task 16.5). Little-endian, no padding beyond what's listed.

**Header** (32 bytes in version 1.0):

| Offset | Type | Field |
|---|---|---|
| 0 | `char[4]` | `"AVWI"` |
| 4 | `u16`, `u16` | format version major, minor (1, 0); another major is refused |
| 8 | `u32` | header size: 32, or more in a newer minor version (a multiple of 8) |
| 12 | `u32` | entry size: 104, or more (a multiple of 8) |
| 16 | `u32` | entry count |
| 20 | `u32` | texture-hash count |
| 24 | `u64` | texture-hash table offset: 8-aligned, at or after the end of the entries |

**Entry** (104 bytes in version 1.0), sorted by `(tile, lod, cell_version)`, each key once:

| Offset | Type | Field |
|---|---|---|
| 0 | `u64` | `tile`: the cell id of the mesh's cell (§3.3), at level `lod` |
| 8 | `u64` | `anchor_cell`: the tile's level-16 ancestor |
| 16 | `f64x3` | `origin`: the tile origin in the anchor frame |
| 40 | `u64` | `gltf_hash`: xxh3 of the `.glb`, also in its file name (§6.1) |
| 48 | `u64` | appearance `asset_hash` (0 when empty) |
| 56 | `f32x3` | AABB minimum, in the anchor frame relative to `origin` |
| 68 | `f32x3` | AABB maximum |
| 80 | `u32` | `cell_version` |
| 84 | `u32` | first texture hash in the table |
| 88 | `u32` | texture hash count |
| 92 | `u16` | `source_drive`: an index into the manifest's `drives` |
| 94 | `u8` | `lod`: 17 … 20 |
| 95 | `u8` | appearance `kind`: 0 none; readers ignore kinds they don't know (D-257) |
| 96 | `u8[8]` | reserved, written 0 |

**Texture-hash table:** `u64` xxh3 hashes, `textures/<hash>.ktx2`; an entry's textures are a range of it.

- **Errors:** another major version is `unsupported_format_version`. Anything else that doesn't fit (sizes, the magic, the order, a cell that doesn't parse, an anchor that isn't the tile's or isn't pinned, a texture range past the table, a source drive the manifest doesn't list, bounds that aren't finite or are inside out) is `index_invalid`, naming the entry.

## Appendix D. `actors.bin`

As the world builder writes it (task 18.7) and `avis::world_asset::read_actors` reads it (task 16.7). Little-endian, no padding beyond what's listed.

**Header** (48 bytes in version 1.0):

| Offset | Type | Field |
|---|---|---|
| 0 | `char[4]` | `"AVWA"` |
| 4 | `u16`, `u16` | format version major, minor (1, 0); another major is refused |
| 8 | `u32` | header size: 48, or more in a newer minor version (a multiple of 8) |
| 12 | `u32` | recorded actor size: 48, or more (a multiple of 8) |
| 16 | `u32` | stationary actor size: 96, or more (a multiple of 8) |
| 20 | `u32` | sample size: 64, or more (a multiple of 8) |
| 24 | `u32` | recorded actor count |
| 28 | `u32` | stationary actor count |
| 32 | `u64` | sample count |
| 40 | `u64` | sample table offset: 8-aligned, at or after the end of the stationary actors |

The recorded actors start at the header's end, and the stationary actors right after them.

**Recorded actor** (48 bytes), sorted by `track_id`, each once:

| Offset | Type | Field |
|---|---|---|
| 0 | `u64` | `anchor_cell`: the level-16 cell where the track starts, whose frame its samples are in |
| 8 | `u64` | first sample in the table |
| 16 | `f32x3` | `extent`: the box's length, width and height, in metres, all positive |
| 28 | `f32` | `height_offset`: the box's bottom above the ground below, in metres (negative below it) |
| 32 | `u32` | `track_id`: the source's object id |
| 36 | `u32` | sample count, at least 1 |
| 40 | `u8` | `class`: an id of the class table (§5) |
| 41 | `u8` | `flags`: bit 0 `height_offset_large` (above 10 cm, D-225); bits 1–7 reserved, written 0 and ignored |
| 42 | `u8[6]` | reserved, written 0 |

**Stationary actor** (96 bytes), sorted by `(track_id, source_drive)`, each pair once:

| Offset | Type | Field |
|---|---|---|
| 0 | `u64` | `anchor_cell` |
| 8 | `f64x3` | pose position, in the anchor frame |
| 32 | `f64x4` | pose rotation, a unit quaternion `(w, x, y, z)` |
| 64 | `f32x3` | `extent` |
| 76 | `f32` | `height_offset` |
| 80 | `u32` | `track_id` |
| 84 | `u16` | `source_drive`: an index into the manifest's `drives` |
| 86 | `u8` | `class` |
| 87 | `u8` | `flags`, as for recorded actors |
| 88 | `u8[8]` | reserved, written 0 |

**Track sample** (64 bytes):

| Offset | Type | Field |
|---|---|---|
| 0 | `i64` | `time_ns`, on the recording's clock |
| 8 | `f64x3` | position: the box's centre in the anchor frame |
| 32 | `f64x4` | rotation, a unit quaternion `(w, x, y, z)`: box frame (x forward, z up) → anchor frame |

- **Sample ranges:** each recorded actor's samples are the next ones in the table, in actor order, and together they're the whole table. Within a track, times strictly increase.
- **Errors:** another major version is `unsupported_format_version`. Anything else that doesn't fit (sizes, the magic, the order, a range, a cell that isn't a level-16 cell, a class the table doesn't have, a source drive the manifest doesn't list, values that aren't finite, an extent that isn't positive, a rotation whose norm differs from 1 by more than 1e-6, times that don't increase) is `actors_invalid`, naming the actor.

## Appendix E. `routes.yaml`

As the world builder writes it (task 18.7) and `avis::world_asset::parse_routes` reads it (task 16.7). Keys this version doesn't list are ignored, so a minor version can add them.

```yaml
format_version: { major: 1, minor: 0 }     # another major is refused (unsupported_format_version)
routes:                                     # may be empty; sorted by name when read
  - name: recorded_drive                    # letters, digits, '_', '-', '.'; unique
    anchor: "16/34297/22504"                # the level-16 cell whose frame the points and poses are in
    points: [[-30.0, 12.0, 115.6], [-20.0, 12.0, 115.6], [-10.0, 13.0, 115.6]]   # f64, at least two, no repeats in a row
    speed_hints_mps: [8.0, 9.0, 10.0]       # optional, one per point, ≥ 0
    timed:                                  # optional: the recorded timing, at least two poses, times increasing
      - { time_ns: 0, position: [-30.0, 12.0, 115.6], orientation: [1.0, 0.0, 0.0, 0.0] }   # (w, x, y, z)
      - { time_ns: 100000000, position: [-29.0, 12.0, 115.6], orientation: [1.0, 0.0, 0.0, 0.0] }
spawns:                                     # may be empty; sorted by name when read
  - { name: start, on_route: recorded_drive, at_m: 0.0 }                 # 0 … the route's length (+1 mm)
  - { name: middle, on_route: recorded_drive, at_m: 12.5, speed_mps: 6.5 }   # speed_mps optional, ≥ 0
  - { name: junction, anchor: "16/34298/22504", position: [-185.0, 10.0, 116.0], orientation: [0.7071067811865476, 0.0, 0.0, 0.7071067811865476] }
```

- **Numbers** are written with Python's `repr`, and read as the nearest `f64`, so they round-trip exactly.
- **A spawn** has either `on_route` and `at_m`, or `anchor`, `position` and `orientation`, not both.
- **Errors:** YAML that doesn't parse, a missing or mistyped key, a value out of range or not finite, a name listed twice, a route with fewer than two points or two equal ones in a row, speed hints that aren't one per point, timed poses that don't increase in time, a rotation that isn't a unit quaternion (within 1e-6), or a spawn on a route the file doesn't have or past its end is `routes_invalid`, with the line, column and key path.
