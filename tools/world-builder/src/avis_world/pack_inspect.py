"""Inspecting a world asset pack (task 18.10, 13 §5): ``avis-world inspect`` and ``avis-pack-inspect``.

``inspect_pack`` reads a pack whole and checks it:
- **hashes**: every index entry's ``.glb`` exists, is named by its xxh3 and has it; no ``.glb`` is left
  out of the index; every anchor in the index has a cell version in the manifest;
- **contents**: per tile and LOD, triangles, faces per class and ``filled`` faces; the actors and routes.

``format_report`` prints the manifest's summary, the per-tile quality, the checks and the counts.
``export_tile`` writes one tile at one LOD as glTF (the pack's own file) or as binary PLY: vertices
relative to the tile's origin in Avis axes (x east, y north, z up of the anchor frame) and, per face, its
class, reflectivity and flags, for any viewer.

The tool lives in the world builder rather than in data-trace, since data-trace can't depend on
``avis_world``'s readers (the world builder depends on data-trace). Sequence packs aren't inspected yet.
"""

from __future__ import annotations

from argparse import ArgumentParser
from dataclasses import dataclass, field
from pathlib import Path
import struct
import sys

import numpy as np
import xxhash
import yaml

from avis_world.class_table import load_class_table
from avis_world.geo import CellId
from avis_world.gltf_writer import read_glb
from avis_world.mesh import FILLED
from avis_world.pack import cell_name, hex16, read_actors, read_index


class InspectError(ValueError):
    pass


@dataclass
class TileReport:
    tile: CellId
    lod: int
    path: str
    triangles: int = 0
    vertices: int = 0
    classes: dict[int, int] = field(default_factory=dict)
    filled: int = 0


@dataclass
class PackReport:
    directory: Path
    manifest: dict
    manifest_hash: str
    tiles: list[TileReport]
    problems: list[str]
    actors: dict
    routes: dict
    size_bytes: int

    @property
    def ok(self) -> bool:
        return not self.problems


def is_world_pack(directory: Path) -> bool:
    return (directory / "index.bin").is_file() and (directory / "manifest.yaml").is_file()


def _tile_path(entry: dict) -> str:
    return f"tiles/{cell_name(entry['anchor'])}/{cell_name(entry['tile'])}.{entry['lod']}.{hex16(entry['gltf_hash'])}.glb"


def inspect_pack(directory: Path) -> PackReport:
    directory = Path(directory)
    if not is_world_pack(directory):
        raise InspectError(f"{directory} isn't a world asset pack (no index.bin and manifest.yaml)")
    manifest_bytes = (directory / "manifest.yaml").read_bytes()
    manifest = yaml.safe_load(manifest_bytes)
    problems = []
    tiles = []
    indexed = set()
    for entry in read_index(directory / "index.bin"):
        path = _tile_path(entry)
        indexed.add(path)
        report = TileReport(entry["tile"], entry["lod"], path)
        tiles.append(report)
        file = directory / path
        if not file.is_file():
            problems.append(f"{path}: missing")
            continue
        data = file.read_bytes()
        if xxhash.xxh3_64_intdigest(data) != entry["gltf_hash"]:
            problems.append(f"{path}: its xxh3 is {xxhash.xxh3_64_hexdigest(data)}, not the index's {hex16(entry['gltf_hash'])}")
            continue
        try:
            mesh = read_glb(data)
        except (ValueError, KeyError) as error:
            problems.append(f"{path}: not a readable tile ({error})")
            continue
        report.triangles, report.vertices = len(mesh["triangles"]), len(mesh["vertices"])
        values, counts = np.unique(mesh["class"], return_counts=True)
        report.classes = {int(v): int(c) for v, c in zip(values, counts)}
        report.filled = int(np.count_nonzero(mesh["flags"] & FILLED))
    on_disk = {path.relative_to(directory).as_posix() for path in (directory / "tiles").rglob("*.glb")} \
        if (directory / "tiles").is_dir() else set()
    problems += [f"{path}: not in the index" for path in sorted(on_disk - indexed)]
    versions = {str(anchor) for anchor in (manifest.get("cell_versions") or {})}
    problems += [f"anchor {anchor}: no cell version in the manifest"
                 for anchor in sorted({str(t.tile.ancestor(16)) for t in tiles} - versions)]
    actors = read_actors(directory / "actors.bin") if (directory / "actors.bin").is_file() else {"recorded": [], "stationary": []}
    routes = yaml.safe_load((directory / "routes.yaml").read_text(encoding="utf-8")) if (directory / "routes.yaml").is_file() else {}
    size = sum(path.stat().st_size for path in directory.rglob("*") if path.is_file())
    return PackReport(directory, manifest, xxhash.xxh3_64_hexdigest(manifest_bytes), tiles, problems, actors,
                      routes or {}, size)


def _megabytes(size: int) -> str:
    return f"{size / 1e6:.1f} MB"


def format_report(report: PackReport) -> str:
    table = load_class_table()
    manifest = report.manifest
    lines = [f"World asset pack {report.directory}",
             f"  world_id       {manifest.get('world_id')}",
             f"  name           {manifest.get('name')}",
             f"  licence        {manifest.get('licence')}",
             f"  format         {manifest['format_version']['major']}.{manifest['format_version']['minor']}",
             f"  manifest_hash  {report.manifest_hash}",
             f"  size           {_megabytes(report.size_bytes)}",
             f"  capabilities   {', '.join(manifest.get('capabilities') or []) or '(none)'}"]
    for drive in manifest.get("drives") or []:
        window = drive["time_window"]
        lines.append(f"  drive          {drive['id']}: {drive['recording_id']}, "
                     f"{(window['end_ns'] - window['start_ns']) / 1e9:.1f} s, sun at "
                     f"{drive['sun']['azimuth_deg']} deg azimuth, {drive['sun']['elevation_deg']} deg elevation")
    tool = manifest.get("tool") or {}
    lines.append(f"  tool           avis_world {tool.get('version')}, configuration {tool.get('configuration_hash')}, "
                 f"lock {tool.get('lock_hash')}")

    by_lod: dict[int, list[TileReport]] = {}
    for tile in report.tiles:
        by_lod.setdefault(tile.lod, []).append(tile)
    lines.append("")
    lines.append("Tiles")
    for lod in sorted(by_lod, reverse=True):
        group = by_lod[lod]
        lines.append(f"  level {lod}: {len(group)} cells, {sum(t.triangles for t in group):,} triangles, "
                     f"{sum(t.filled for t in group):,} filled")

    qualities = manifest.get("tile_quality") or []
    lines.append("")
    if qualities:
        lines.append("Tile quality (coverage, pose quality, absolute accuracy)")
        coverage = np.array([q["coverage"] for q in qualities])
        lines.append(f"  {len(qualities)} of {len(by_lod.get(20, []))} leaf tiles; coverage median {np.median(coverage):.3f}, "
                     f"lowest {coverage.min():.3f}")
        for quality in qualities:
            lines.append(f"  {quality['tile']:<22} {quality['coverage']:.3f}  {quality['pose_quality']:.3f}  "
                         f"{quality['absolute_accuracy_m']:.3f} m")
    else:
        lines.append("Tile quality: none (no pose near the tiles states its accuracy)")

    leaves = by_lod.get(20, [])
    totals: dict[int, int] = {}
    for tile in leaves:
        for class_id, count in tile.classes.items():
            totals[class_id] = totals.get(class_id, 0) + count
    faces = sum(totals.values())
    lines.append("")
    lines.append("Faces per class (full detail)")
    for class_id in sorted(totals):
        info = table.find(class_id)
        name = info.name if info else f"(id {class_id} isn't in the class table)"
        lines.append(f"  {class_id:>3} {name:<22} {totals[class_id]:>10,}  {100.0 * totals[class_id] / max(faces, 1):5.1f} %")
    filled = sum(tile.filled for tile in leaves)
    lines.append(f"  filled faces: {filled:,} ({100.0 * filled / max(faces, 1):.2f} %)")

    lines.append("")
    recorded, stationary = report.actors["recorded"], report.actors["stationary"]
    flagged = sum(1 for actor in recorded + stationary if actor["flags"] & 1)
    lines.append(f"Actors: {len(recorded)} recorded ({sum(len(a['samples']) for a in recorded):,} samples), "
                 f"{len(stationary)} stationary; {flagged} with a large height offset")
    routes = report.routes.get("routes") or []
    spawns = report.routes.get("spawns") or []
    lines.append(f"Routes: {', '.join(r['name'] for r in routes) or '(none)'}; spawns: "
                 f"{', '.join(s['name'] for s in spawns) or '(none)'}")
    lines.append("")
    if report.problems:
        lines.append(f"Checks: {len(report.problems)} problems")
        lines += [f"  {problem}" for problem in report.problems]
    else:
        lines.append(f"Checks: every hash matches ({len(report.tiles)} tile files)")
    return "\n".join(lines) + "\n"


# =====================================================================================================
# Export
# =====================================================================================================


def find_tile(directory: Path, tile: CellId, lod: int | None) -> tuple[dict, bytes]:
    """The index entry and file of ``tile`` at ``lod`` (its level when None; a coarser LOD is the ancestor's)."""
    lod = tile.level if lod is None else lod
    if lod > tile.level:
        raise InspectError(f"LOD {lod} is finer than the tile {tile} itself")
    cell = tile.ancestor(lod)
    for entry in read_index(directory / "index.bin"):
        if entry["tile"] == cell and entry["lod"] == lod:
            return entry, (directory / _tile_path(entry)).read_bytes()
    raise InspectError(f"the pack has no tile {cell} at LOD {lod}")


def ply_bytes(mesh: dict) -> bytes:
    vertices = np.asarray(mesh["vertices"], dtype="<f4")
    triangles = mesh["triangles"]
    header = "\n".join([
        "ply", "format binary_little_endian 1.0",
        "comment Avis world tile: vertices relative to the tile origin, anchor frame (x east, y north, z up)",
        f"element vertex {len(vertices)}", "property float x", "property float y", "property float z",
        f"element face {len(triangles)}", "property list uchar uint vertex_indices",
        "property uchar class", "property uchar reflectivity", "property uchar flags", "end_header", ""]).encode()
    face = np.dtype([("n", "u1"), ("v", "<u4", 3), ("class", "u1"), ("reflectivity", "u1"), ("flags", "u1")])
    faces = np.zeros(len(triangles), dtype=face)
    faces["n"], faces["v"] = 3, triangles
    faces["class"], faces["reflectivity"], faces["flags"] = mesh["class"], mesh["reflectivity"], mesh["flags"]
    return header + vertices.tobytes() + faces.tobytes()


def export_tile(directory: Path, tile: CellId, lod: int | None, output: Path) -> Path:
    """Writes the tile as ``.glb`` (the pack's file as it is) or ``.ply``, by ``output``'s suffix."""
    _, data = find_tile(Path(directory), tile, lod)
    output = Path(output)
    if output.suffix.lower() in (".glb", ".gltf"):
        output = output.with_suffix(".glb")
        output.write_bytes(data)
    elif output.suffix.lower() == ".ply":
        output.write_bytes(ply_bytes(read_glb(data)))
    else:
        raise InspectError(f"{output}: export as .glb or .ply")
    return output


# =====================================================================================================
# Command line
# =====================================================================================================


def add_arguments(parser: ArgumentParser) -> None:
    parser.add_argument("pack", type=Path, help="the world asset pack's directory")
    parser.add_argument("--export", metavar="TILE", help="a tile to export, as z/x/y (e.g. 20/548766/360062)")
    parser.add_argument("--lod", type=int, help="the LOD to export (17 to 20; default the tile's level)")
    parser.add_argument("--output", "-o", type=Path, help="the exported file: .ply or .glb")


def run(arguments) -> int:
    if arguments.export:
        if arguments.output is None:
            raise InspectError("--export needs --output (a .ply or .glb file)")
        if not is_world_pack(arguments.pack):
            raise InspectError(f"{arguments.pack} isn't a world asset pack (no index.bin and manifest.yaml)")
        written = export_tile(arguments.pack, CellId.from_string(arguments.export), arguments.lod, arguments.output)
        sys.stdout.write(f"Wrote {written}\n")
        return 0
    if (arguments.pack / "manifest.yaml").is_file() and not (arguments.pack / "index.bin").is_file():
        raise InspectError(f"{arguments.pack} looks like a sequence pack: inspecting those isn't implemented yet")
    report = inspect_pack(arguments.pack)
    sys.stdout.write(format_report(report))
    return 0 if report.ok else 1


def main(argv: list[str] | None = None) -> int:
    """``avis-pack-inspect``: the same as ``avis-world inspect``."""
    parser = ArgumentParser(prog="avis-pack-inspect", description="Prints a world asset pack's manifest and verifies its hashes")
    add_arguments(parser)
    arguments = parser.parse_args(argv)
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="replace")
    try:
        return run(arguments)
    except (InspectError, OSError, ValueError) as error:
        sys.stderr.write(f"avis-pack-inspect: {error}\n")
        return 1


if __name__ == "__main__":
    sys.exit(main())
