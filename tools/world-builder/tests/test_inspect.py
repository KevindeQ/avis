"""Inspecting a world asset pack (task 18.10): ``avis-world inspect`` and ``avis-pack-inspect``."""

import shutil

import numpy as np
import pytest

from avis_world import cli
from avis_world.geo import CellId
from avis_world.gltf_writer import read_glb
from avis_world.pack_inspect import InspectError, export_tile, find_tile, format_report, inspect_pack, main
import make_synthetic_world as synthetic

PACK = synthetic.DEFAULT_OUTPUT
LEAF = sorted(CellId.containing(synthetic.PLACE, 19).children())[0]


def read_ply(data: bytes) -> tuple[list[str], np.ndarray, np.ndarray]:
    end = data.index(b"end_header\n") + len(b"end_header\n")
    header = data[:end].decode().splitlines()
    vertices = int(next(line for line in header if line.startswith("element vertex")).split()[-1])
    faces = int(next(line for line in header if line.startswith("element face")).split()[-1])
    points = np.frombuffer(data, "<f4", vertices * 3, end).reshape(-1, 3)
    face = np.dtype([("n", "u1"), ("v", "<u4", 3), ("class", "u1"), ("reflectivity", "u1"), ("flags", "u1")])
    records = np.frombuffer(data, face, faces, end + vertices * 12)
    assert end + vertices * 12 + faces * face.itemsize == len(data)
    return header, points, records


def test_the_synthetic_world_passes_every_check():
    report = inspect_pack(PACK)
    assert report.ok, report.problems
    assert len(report.tiles) == 7 and report.manifest["world_id"] == "synthetic"
    text = format_report(report)
    assert f"manifest_hash  {report.manifest_hash}" in text and "every hash matches (7 tile files)" in text
    assert "road" in text and "bridge" in text and "filled faces: 16" in text
    assert "4 of 4 leaf tiles" in text and "spawns: start, under_bridge" in text


def test_both_commands_print_the_report(capsys):
    assert main([str(PACK)]) == 0
    first = capsys.readouterr().out
    assert cli.main(["inspect", str(PACK)]) == 0
    assert capsys.readouterr().out == first


def test_broken_or_stray_tiles_are_reported(tmp_path):
    copy = tmp_path / "synthetic"
    shutil.copytree(PACK, copy)
    tile = sorted((copy / "tiles").rglob("*.glb"))[0]
    data = bytearray(tile.read_bytes())
    data[-1] ^= 0xFF
    tile.write_bytes(bytes(data))
    (tile.parent / "stray.glb").write_bytes(b"x")
    report = inspect_pack(copy)
    assert not report.ok and len(report.problems) == 2
    assert any("not the index's" in problem for problem in report.problems)
    assert any("stray.glb: not in the index" in problem for problem in report.problems)
    assert main([str(copy)]) == 1


def test_a_tile_exports_as_ply_and_glb(tmp_path):
    _, data = find_tile(PACK, LEAF, None)
    mesh = read_glb(data)
    header, points, faces = read_ply(export_tile(PACK, LEAF, None, tmp_path / "leaf.ply").read_bytes())
    assert header[1] == "format binary_little_endian 1.0"
    assert np.array_equal(points, mesh["vertices"])
    assert np.array_equal(faces["v"], mesh["triangles"]) and np.all(faces["n"] == 3)
    assert np.array_equal(faces["class"], mesh["class"]) and np.array_equal(faces["flags"], mesh["flags"])
    assert export_tile(PACK, LEAF, None, tmp_path / "leaf.glb").read_bytes() == data


def test_a_coarser_lod_is_the_ancestors(tmp_path, capsys):
    entry, _ = find_tile(PACK, LEAF, 18)
    assert entry["tile"] == LEAF.ancestor(18) and entry["lod"] == 18
    output = tmp_path / "lod18.ply"
    assert cli.main(["inspect", str(PACK), "--export", str(LEAF), "--lod", "18", "--output", str(output)]) == 0
    assert output.is_file() and "Wrote" in capsys.readouterr().out
    with pytest.raises(InspectError):
        find_tile(PACK, LEAF.ancestor(18), 20)
    with pytest.raises(InspectError):
        find_tile(PACK, LEAF.ancestor(18), 16)


def test_what_isnt_a_world_pack_is_refused(tmp_path):
    assert main([str(tmp_path)]) == 1
    (tmp_path / "manifest.yaml").write_text("pack: sequence\n", encoding="utf-8")
    assert main([str(tmp_path)]) == 1
    assert main([str(PACK), "--export", str(LEAF)]) == 1  # no --output
    assert main([str(PACK), "--export", str(LEAF), "--output", str(tmp_path / "leaf.obj")]) == 1
