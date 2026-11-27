"""The world asset pack writer (04a §6, appendices B to E; task 18.7), and readers for its tests.

``write_pack(context, directory)`` takes a finished build (the surface with classes and reflectivity, the
actors, routes and spawns) and writes, into ``directory`` (whose name is the world id):

- ``tiles/<anchor z_x_y>/<tile z_x_y>.<lod>.<hash>.glb``: every leaf tile (level 20) and every LOD cell
  (levels 19, 18, 17, ``avis_world.lod``), each in its anchor frame (``gltf_writer``);
- ``index.bin`` (appendix C): one entry per tile and LOD, cell version 1, sorted by (tile, lod, version);
- ``actors.bin`` (appendix D), with each actor's height offset measured on the ground (D-225);
- ``routes.yaml`` (appendix E), numbers written with ``repr`` so they read back exactly;
- ``manifest.yaml`` (appendix B), last.

Every file depends only on the build's results, so the same build writes the same bytes. Glb files of an
earlier build that this one doesn't write are removed.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from pathlib import Path
import re
import struct

import numpy as np
import xxhash
import yaml

from avis_world import __version__
from avis_world.actors import Actors, measure_height_offsets
from avis_world.class_table import ClassTable, load_class_table
from avis_world.geo import ANCHOR_LEVEL, DEFAULT_DATUM, CellId, anchor_to_geodetic, owning_tile
from avis_world.gltf_writer import vertex_normals, write_glb
from avis_world.lod import LodSettings, build_lods
from avis_world.mesh import FILLED, TileMesh, slopes_deg
from avis_world.routes import Route, Spawn
from avis_world.sun import sun_position
from avis_world.tiling import move_points, polygon_distance_xy

FORMAT_VERSION = (1, 0)
INDEX_MAGIC, ACTORS_MAGIC = b"AVWI", b"AVWA"
INDEX_HEADER = struct.Struct("<4sHHIIIIQ")  # 32 bytes
INDEX_ENTRY = struct.Struct("<QQdddQQffffffIIIHBB8x")  # 104 bytes
ACTORS_HEADER = struct.Struct("<4sHHIIIIIIQQ")  # 48 bytes
RECORDED_ACTOR = struct.Struct("<QQffffIIBB6x")  # 48 bytes
STATIONARY_ACTOR = struct.Struct("<QdddddddffffIHBB8x")  # 96 bytes
TRACK_SAMPLE = struct.Struct("<qddddddd")  # 64 bytes
HEIGHT_OFFSET_LARGE = 1
CELL_VERSION = 1
WORLD_ID = re.compile(r"^[A-Za-z0-9_.-]+$")
QUALITY_RADIUS_M = 40.0  # poses this close to a tile make its pose quality and accuracy
LOCK_FILE = Path(__file__).resolve().parents[2] / "uv.lock"


class PackError(ValueError):
    pass


def cell_name(cell: CellId) -> str:
    return f"{cell.level}_{cell.x}_{cell.y}"


def hex16(value: int) -> str:
    return f"{value:016x}"


# =====================================================================================================
# Ground below the actors
# =====================================================================================================


@dataclass
class GroundSurface:
    """The ground faces of the leaf tiles (ground classes, and flat ``unknown`` ones), for height queries."""

    tiles: dict[CellId, TileMesh]
    table: ClassTable

    def __post_init__(self):
        self._ground: dict[CellId, tuple[np.ndarray, np.ndarray]] = {}
        unknown = self.table.id_of("unknown")
        for tile, mesh in self.tiles.items():
            flat = slopes_deg(mesh.positions, mesh.triangles) <= self.table.slope_limit_deg
            ground = np.array([self._is_ground(int(c)) for c in mesh.classes], dtype=bool)
            keep = flat & (ground | (mesh.classes == unknown))
            self._ground[tile] = (mesh.positions[mesh.triangles[keep]], mesh.flags[keep])

    def _is_ground(self, class_id: int) -> bool:
        info = self.table.find(class_id)
        return bool(info and info.ground)

    def height(self, anchor: CellId, point: np.ndarray) -> float | None:
        """The ground's z below (or nearest above) ``point`` in ``anchor``'s frame: the face whose plane at the
        point's x, y is closest to its z."""
        tile = owning_tile(point, anchor)
        if tile not in self._ground:
            return None
        mesh = self.tiles[tile]
        local = move_points(np.asarray(point, dtype=np.float64).reshape(1, 3), anchor, mesh.anchor)[0]
        corners, _ = self._ground[tile]
        if len(corners) == 0:
            return None
        a, b, c = corners[:, 0], corners[:, 1], corners[:, 2]
        v0, v1 = b[:, :2] - a[:, :2], c[:, :2] - a[:, :2]
        v2 = local[:2] - a[:, :2]
        denominator = v0[:, 0] * v1[:, 1] - v0[:, 1] * v1[:, 0]
        with np.errstate(divide="ignore", invalid="ignore"):
            s = (v2[:, 0] * v1[:, 1] - v2[:, 1] * v1[:, 0]) / denominator
            t = (v0[:, 0] * v2[:, 1] - v0[:, 1] * v2[:, 0]) / denominator
        inside = (np.abs(denominator) > 1e-12) & (s >= -1e-9) & (t >= -1e-9) & (s + t <= 1 + 1e-9)
        if not inside.any():
            return None
        z = a[inside, 2] + s[inside] * (b[inside, 2] - a[inside, 2]) + t[inside] * (c[inside, 2] - a[inside, 2])
        best = z[np.argmin(np.abs(z - local[2]))]
        # Back into the asked frame: the same point with the ground's height
        ground = move_points(np.array([[local[0], local[1], best]]), mesh.anchor, anchor)[0]
        return float(ground[2])


# =====================================================================================================
# Files
# =====================================================================================================


@dataclass
class _Tile:
    cell: CellId
    anchor: CellId
    origin: np.ndarray
    vertices: np.ndarray  # f32, relative to origin
    glb: bytes

    @property
    def gltf_hash(self) -> int:
        return xxhash.xxh3_64_intdigest(self.glb)

    @property
    def path(self) -> str:
        return f"tiles/{cell_name(self.anchor)}/{cell_name(self.cell)}.{self.cell.level}.{hex16(self.gltf_hash)}.glb"


def _tile(frame, positions, triangles, classes, reflectivity, flags) -> _Tile:
    vertices = (positions - frame.origin).astype(np.float32)
    glb = write_glb(vertices, vertex_normals(positions, triangles), triangles, classes, reflectivity, flags)
    return _Tile(frame.tile, frame.anchor, frame.origin, vertices, glb)


def index_bytes(tiles: list[_Tile]) -> bytes:
    entries = []
    for tile in sorted(tiles, key=lambda t: (t.cell.value, t.cell.level, CELL_VERSION)):
        low, high = tile.vertices.min(axis=0), tile.vertices.max(axis=0)
        entries.append(INDEX_ENTRY.pack(tile.cell.value, tile.anchor.value, *map(float, tile.origin), tile.gltf_hash, 0,
                                        *map(float, low), *map(float, high), CELL_VERSION, 0, 0, 0, tile.cell.level, 0))
    header = INDEX_HEADER.pack(INDEX_MAGIC, *FORMAT_VERSION, INDEX_HEADER.size, INDEX_ENTRY.size, len(entries), 0,
                               INDEX_HEADER.size + INDEX_ENTRY.size * len(entries))
    return header + b"".join(entries)


def actors_bytes(actors: Actors) -> bytes:
    recorded, samples = [], []
    for actor in sorted(actors.recorded, key=lambda a: a.track_id):
        offset = float(actor.height_offset or 0.0)
        recorded.append(RECORDED_ACTOR.pack(actor.anchor.value, len(samples), *map(float, actor.extent), offset,
                                            actor.track_id, len(actor.samples), actor.class_id,
                                            HEIGHT_OFFSET_LARGE if actor.height_offset_large else 0))
        samples.extend(TRACK_SAMPLE.pack(int(s.time_ns), *map(float, s.position), *map(float, s.rotation))
                       for s in actor.samples)
    stationary = [
        STATIONARY_ACTOR.pack(actor.anchor.value, *map(float, actor.position), *map(float, actor.rotation),
                              *map(float, actor.extent), float(actor.height_offset or 0.0), actor.track_id,
                              actor.source_drive, actor.class_id, HEIGHT_OFFSET_LARGE if actor.height_offset_large else 0)
        for actor in sorted(actors.stationary, key=lambda a: (a.track_id, a.source_drive))]
    table_offset = ACTORS_HEADER.size + RECORDED_ACTOR.size * len(recorded) + STATIONARY_ACTOR.size * len(stationary)
    header = ACTORS_HEADER.pack(ACTORS_MAGIC, *FORMAT_VERSION, ACTORS_HEADER.size, RECORDED_ACTOR.size,
                                STATIONARY_ACTOR.size, TRACK_SAMPLE.size, len(recorded), len(stationary), len(samples),
                                table_offset)
    return header + b"".join(recorded) + b"".join(stationary) + b"".join(samples)


def _numbers(values) -> str:
    return "[" + ", ".join(repr(float(v)) for v in values) + "]"


def routes_bytes(routes: list[Route], spawns: list[Spawn]) -> bytes:
    lines = ["# Routes and spawns (04a appendix E), written by avis_world.", "format_version: { major: 1, minor: 0 }"]
    lines.append("routes:" if routes else "routes: []")
    for route in sorted(routes, key=lambda r: r.name):
        lines += [f"  - name: {route.name}", f"    anchor: \"{route.anchor}\"",
                  "    points: [" + ", ".join(_numbers(p) for p in route.points) + "]"]
        if route.speed_hints_mps is not None:
            lines.append("    speed_hints_mps: " + _numbers(route.speed_hints_mps))
        if route.timed:
            lines.append("    timed:")
            lines += [f"      - {{ time_ns: {int(p.time_ns)}, position: {_numbers(p.position)}, "
                      f"orientation: {_numbers(p.orientation)} }}" for p in route.timed]
    lines.append("spawns:" if spawns else "spawns: []")
    for spawn in sorted(spawns, key=lambda s: s.name):
        if spawn.on_route is not None:
            speed = f", speed_mps: {float(spawn.speed_mps)!r}" if spawn.speed_mps is not None else ""
            lines.append(f"  - {{ name: {spawn.name}, on_route: {spawn.on_route}, at_m: {float(spawn.at_m)!r}{speed} }}")
        else:
            lines.append(f"  - {{ name: {spawn.name}, anchor: \"{spawn.anchor}\", position: {_numbers(spawn.position)}, "
                         f"orientation: {_numbers(spawn.orientation)} }}")
    return ("\n".join(lines) + "\n").encode()


def _plain(value):
    """Settings as YAML-safe values: numpy scalars to Python, tuples and sets to lists, non-finite floats to text."""
    if isinstance(value, dict):
        return {str(key): _plain(item) for key, item in value.items()}
    if isinstance(value, (list, tuple, set)):
        items = sorted(value) if isinstance(value, set) else value
        return [_plain(item) for item in items]
    if isinstance(value, np.generic):
        value = value.item()
    if isinstance(value, float) and not math.isfinite(value):
        return str(value)
    if isinstance(value, (bool, int, float, str)) or value is None:
        return value
    return str(value)


def tile_quality(mesh: TileMesh, trajectory) -> dict | None:
    """Coverage (observed upward area over the tile's), and the quality and accuracy of the poses within 40 m."""
    p, t = mesh.positions, mesh.triangles
    normals = np.cross(p[t[:, 1]] - p[t[:, 0]], p[t[:, 2]] - p[t[:, 0]])
    observed = (mesh.flags & FILLED) == 0
    up_area = 0.5 * np.clip(normals[observed, 2], 0.0, None).sum()
    corners = mesh.frame.corners[:, :2]
    tile_area = 0.5 * abs(np.sum(corners[:, 0] * np.roll(corners[:, 1], -1) - np.roll(corners[:, 0], -1) * corners[:, 1]))
    positions = move_points(trajectory.positions, trajectory.anchor, mesh.anchor)
    near = polygon_distance_xy(positions[:, :2], corners) <= QUALITY_RADIUS_M
    if not near.any():
        return None
    sigma = np.asarray(trajectory.sigma, dtype=np.float64)[near, :3]
    accuracy = np.linalg.norm(sigma, axis=1)
    if not np.all(np.isfinite(accuracy)):
        return None
    return {"tile": str(mesh.tile), "coverage": round(float(min(1.0, up_area / tile_area)), 4),
            "pose_quality": round(float(np.mean(trajectory.quality[near] > 0)), 4),
            "absolute_accuracy_m": round(float(np.median(accuracy)), 4)}


def _licence(context) -> str:
    configured = context.plan.configuration.world.get("licence") if context.plan else None
    if configured:
        return configured
    return "CC BY-NC-SA 3.0" if "kitti" in context.recording.dataset.lower() else "unknown"


def manifest_bytes(context, world_id: str, anchors: list[CellId], qualities: list[dict], lod_settings: LodSettings) -> bytes:
    trajectory = context.results["trajectory"]
    recording = context.recording
    configuration = context.plan.configuration if context.plan else None
    middle = len(trajectory) // 2
    place = anchor_to_geodetic(trajectory.positions[middle], trajectory.anchor)
    azimuth, elevation = sun_position(int(trajectory.times_ns[middle]), place.latitude_deg, place.longitude_deg)
    actors = context.results.get("actors")
    capabilities = set(context.results.get("capabilities", set()))
    if actors is not None and actors.recorded:
        capabilities.add("recorded_actors")
    if actors is not None and actors.stationary:
        capabilities.add("stationary_actors")
    reconstruction = {stage: context.settings[stage] for stage in context.settings}
    reconstruction["lods"] = lod_settings.as_dict()
    lock_hash = xxhash.xxh3_64_hexdigest(LOCK_FILE.read_bytes()) if LOCK_FILE.is_file() else "0" * 16
    manifest = {
        "format_version": {"major": FORMAT_VERSION[0], "minor": FORMAT_VERSION[1]},
        "world_id": world_id,
        "name": (configuration.world.get("name") or configuration.name) if configuration else world_id,
        "licence": _licence(context),
        "datum": {"realisation": DEFAULT_DATUM.realisation.name.lower(), "epoch": float(DEFAULT_DATUM.epoch)},
        "drives": [{
            "id": "drive_0", "recording_id": recording.directory.name,
            "time_window": {"start_ns": int(trajectory.times_ns[0]), "end_ns": int(trajectory.times_ns[-1])},
            "epoch": float(recording.epoch),
            "sun": {"azimuth_deg": round(azimuth, 3), "elevation_deg": round(elevation, 3)},
            "main": True}],
        "cell_versions": {str(anchor): CELL_VERSION for anchor in sorted(anchors)},
        "capabilities": sorted(capabilities),
        "class_table_version": load_class_table().version,
        "reconstruction": _plain(reconstruction),
        "tile_quality": qualities,
        "tool": {"version": __version__, "configuration_hash": configuration.digest if configuration else "0" * 16,
                 "lock_hash": lock_hash},
    }
    header = "# A world asset pack's manifest (04a appendix B), written by avis_world.\n"
    return (header + yaml.safe_dump(manifest, sort_keys=False, allow_unicode=True, width=120)).encode()


def write_pack(context, directory: Path, lod_settings: LodSettings = LodSettings()) -> dict:
    """Writes the pack of a finished build into ``directory``; returns a summary."""
    directory = Path(directory)
    world_id = directory.name
    configured = context.plan.configuration.world.get("id") if context.plan else None
    if configured and configured != world_id:
        raise PackError(f"the configuration's world id {configured!r} isn't the output directory's name {world_id!r}")
    if not WORLD_ID.match(world_id):
        raise PackError(f"the world id {world_id!r} (the output directory's name) has characters other than "
                        "letters, digits, '_', '-' and '.'")
    surface = context.results["surface"]
    trajectory = context.results["trajectory"]
    table = load_class_table()
    if not surface.tiles:
        raise PackError("the build made no tile, so there's no world to write")

    actors = context.results.get("actors") or Actors()
    ground = GroundSurface(surface.tiles, table)
    measure_height_offsets(actors, ground.height)

    lods, lod_statistics = build_lods(surface.tiles, lod_settings)
    tiles = [_tile(mesh.frame, mesh.positions, mesh.triangles, mesh.classes, mesh.reflectivity, mesh.flags)
             for _, mesh in sorted(surface.tiles.items())]
    tiles += [_tile(lod.frame, lod.positions, lod.triangles, lod.classes, lod.reflectivity, lod.flags)
              for _, lod in sorted(lods.items())]
    qualities = []
    for _, mesh in sorted(surface.tiles.items()):
        quality = tile_quality(mesh, trajectory)
        if quality is not None:
            qualities.append(quality)
    if len(qualities) < len(surface.tiles):
        context.warn("pack", f"{len(surface.tiles) - len(qualities)} tiles have no tile quality: no pose near them "
                             "states its accuracy")
    anchors = sorted({mesh.anchor for mesh in surface.tiles.values()})
    context.settings["pack"] = {"lods": lod_statistics}

    files = {tile.path: tile.glb for tile in tiles}
    files["index.bin"] = index_bytes(tiles)
    files["actors.bin"] = actors_bytes(actors)
    files["routes.yaml"] = routes_bytes(context.results.get("routes", []), context.results.get("spawns", []))
    manifest = manifest_bytes(context, world_id, anchors, qualities, lod_settings)

    tiles_directory = directory / "tiles"
    stale = ({path.relative_to(directory).as_posix() for path in tiles_directory.rglob("*.glb")}
             if tiles_directory.is_dir() else set()) - files.keys()
    for name in sorted(stale):
        (directory / name).unlink()
    for name, data in sorted(files.items()) + [("manifest.yaml", manifest)]:
        path = directory / name
        path.parent.mkdir(parents=True, exist_ok=True)
        if not path.is_file() or path.read_bytes() != data:
            path.write_bytes(data)
    return {"world_id": world_id, "tiles": len(surface.tiles), "lods": len(lods), "files": len(files) + 1,
            "manifest_hash": xxhash.xxh3_64_hexdigest(manifest)}


# =====================================================================================================
# Readers (for the tests and `avis-world inspect`)
# =====================================================================================================


def read_index(path: Path) -> list[dict]:
    data = Path(path).read_bytes()
    magic, major, minor, header_size, entry_size, count, texture_count, texture_offset = INDEX_HEADER.unpack_from(data, 0)
    if magic != INDEX_MAGIC:
        raise ValueError("not an index.bin")
    names = ("tile", "anchor", "ox", "oy", "oz", "gltf_hash", "asset_hash", "min_x", "min_y", "min_z",
             "max_x", "max_y", "max_z", "cell_version", "texture_first", "texture_count", "source_drive", "lod", "kind")
    entries = []
    for i in range(count):
        values = dict(zip(names, INDEX_ENTRY.unpack_from(data, header_size + i * entry_size)))
        values["tile"], values["anchor"] = CellId(values["tile"]), CellId(values["anchor"])
        values["origin"] = np.array([values.pop("ox"), values.pop("oy"), values.pop("oz")])
        entries.append(values)
    return entries


def read_actors(path: Path) -> dict:
    data = Path(path).read_bytes()
    (magic, major, minor, header_size, recorded_size, stationary_size, sample_size, recorded_count,
     stationary_count, sample_count, sample_offset) = ACTORS_HEADER.unpack_from(data, 0)
    if magic != ACTORS_MAGIC:
        raise ValueError("not an actors.bin")
    samples = [TRACK_SAMPLE.unpack_from(data, sample_offset + i * sample_size) for i in range(sample_count)]
    recorded = []
    for i in range(recorded_count):
        anchor, first, ex, ey, ez, offset, track, count, actor_class, flags = RECORDED_ACTOR.unpack_from(
            data, header_size + i * recorded_size)
        recorded.append({"anchor": CellId(anchor), "extent": (ex, ey, ez), "height_offset": offset, "track_id": track,
                         "class": actor_class, "flags": flags, "samples": samples[first:first + count]})
    stationary = []
    start = header_size + recorded_count * recorded_size
    for i in range(stationary_count):
        values = STATIONARY_ACTOR.unpack_from(data, start + i * stationary_size)
        stationary.append({"anchor": CellId(values[0]), "position": values[1:4], "rotation": values[4:8],
                           "extent": values[8:11], "height_offset": values[11], "track_id": values[12],
                           "source_drive": values[13], "class": values[14], "flags": values[15]})
    return {"recorded": recorded, "stationary": stationary}
