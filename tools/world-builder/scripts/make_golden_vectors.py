"""Writes ``tests/data/geo/golden_vectors.json``: the geo test vectors shared by C++ and Python (04a §4).

Every vector names its source. Where an independent reference exists, the vector comes from it, not
from ``avis_world.geo``:
- geodetic ↔ ECEF: PROJ through pyproj (EPSG:4979 ↔ EPSG:4978);
- cells: the published Web Mercator ("slippy map") tile formulas, written out here, and a bit-by-bit
  Morton interleave, also written out here;
- tile corners: the inverse slippy-map formula for the corner's latitude and longitude, then PROJ.
The Avis-specific parts (anchor frames, ``anchor_to_run``, tile ownership, headings, epoch shifts)
come from ``avis_world.geo``; for them the vectors pin the behaviour C++ must reproduce.

Usage (from ``tools/world-builder``)::

    uv run python scripts/make_golden_vectors.py            # writes the file
    uv run python scripts/make_golden_vectors.py --check    # fails if the file is out of date
"""

from __future__ import annotations

from argparse import ArgumentParser
import math
from pathlib import Path
import sys

import numpy as np
from pyproj import Transformer

from avis_world import geo

FORMAT_VERSION = 1

REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
DEFAULT_OUTPUT = REPOSITORY_ROOT / "tests" / "data" / "geo" / "golden_vectors.json"

# Tolerances both test suites use (task 16.1).
TOLERANCES = {
    "ecef_m": 1e-4,
    "latitude_longitude_deg": 1e-9,  # about 0.1 mm
    "height_m": 1e-4,
    "tile_corner_m": 1e-5,
    "rotation_rad": 1e-9,
    "translation_m": 1e-4,
    "heading_deg": 1e-9,
    "yaw_rad": 1e-12,
    "epoch_shift_m": 1e-4,
}

POINTS = [
    {"name": "karlsruhe", "latitude_deg": 49.0069, "longitude_deg": 8.4037, "height_m": 115.0},
    {"name": "equator", "latitude_deg": 0.0, "longitude_deg": 10.123, "height_m": 0.0},
    {"name": "sixty_north", "latitude_deg": 60.1699, "longitude_deg": 24.9384, "height_m": 20.0},
    {"name": "near_antimeridian", "latitude_deg": -16.5, "longitude_deg": 179.9995, "height_m": 10.0},
    {"name": "west_of_antimeridian", "latitude_deg": -16.5, "longitude_deg": -179.9995, "height_m": 10.0},
    {"name": "pole_ward", "latitude_deg": 85.0, "longitude_deg": 45.0, "height_m": 0.0},
    {"name": "southern_high", "latitude_deg": -33.8688, "longitude_deg": 151.2093, "height_m": 8848.0},
]

# ECEF points converted back to geodetic: the poles, a satellite altitude and a point below the
# ellipsoid exercise the inverse where naive formulas fail.
ECEF_POINTS = [
    {"name": "north_pole_plus_1000", "ecef": [0.0, 0.0, geo.WGS84_SEMI_MINOR_AXIS_M + 1000.0]},
    {"name": "south_pole", "ecef": [0.0, 0.0, -geo.WGS84_SEMI_MINOR_AXIS_M]},
    {"name": "near_north_pole", "ecef": [12.5, -3.0, geo.WGS84_SEMI_MINOR_AXIS_M - 2.0]},
    # PROJ's inverse loses about a millimetre at satellite altitudes (358 km: 1.4 mm), so the highest
    # point is an aircraft's; proj_geodetic checks every reference by its round trip.
    {"name": "cruise_altitude", "ecef": [4_027_939.0, -4_259_426.0, -2_531_982.0]},
    {"name": "below_ellipsoid", "ecef": [4_146_000.0, 612_600.0, 4_791_000.0]},
]

CELL_LEVELS = [0, 1, geo.CATALOGUE_LEVEL, geo.ANCHOR_LEVEL, geo.LEAF_LEVEL]

# Beyond the Mercator square: clamped to the top row.
CLAMPED_POINTS = [
    {"name": "beyond_mercator_north", "latitude_deg": 89.0, "longitude_deg": -120.0, "height_m": 0.0},
    {"name": "beyond_mercator_south", "latitude_deg": -89.5, "longitude_deg": 0.25, "height_m": 0.0},
    {"name": "longitude_180", "latitude_deg": 10.0, "longitude_deg": 180.0, "height_m": 0.0},
]

YAWS_RAD = [0.0, math.pi / 2.0, math.pi, -math.pi / 2.0, 0.3, -2.5, 7.0]
HEADINGS_DEG = [0.0, 90.0, 180.0, 270.0, 359.5, -45.0, 450.0]

EPOCH_SHIFTS = [
    {"point": "karlsruhe", "from_epoch": 2013.4, "to_epoch": 2020.0, "plate": "eurasia"},
    {"point": "karlsruhe", "from_epoch": 2020.0, "to_epoch": 2026.9, "plate": "eurasia"},
    {"point": "sixty_north", "from_epoch": 2010.0, "to_epoch": 2020.0, "plate": "eurasia"},
]

BORDER_OFFSET_M = 1e-3


# --- Independent references -------------------------------------------------------------------------

_TO_ECEF = Transformer.from_crs("EPSG:4979", "EPSG:4978", always_xy=True)
_TO_GEODETIC = Transformer.from_crs("EPSG:4978", "EPSG:4979", always_xy=True)


def proj_ecef(latitude_deg: float, longitude_deg: float, height_m: float) -> list[float]:
    x, y, z = _TO_ECEF.transform(longitude_deg, latitude_deg, height_m)
    return [x, y, z]


def proj_geodetic(ecef) -> dict:
    longitude, latitude, height = _TO_GEODETIC.transform(*ecef)
    round_trip = proj_ecef(latitude, longitude, height)
    error = math.dist(round_trip, ecef)
    if error > 1e-6:
        raise RuntimeError(f"PROJ's ECEF -> geodetic round trip is off by {error} m at {ecef}: not a reference")
    return {"latitude_deg": latitude, "longitude_deg": longitude, "height_m": height}


def slippy_tile(latitude_deg: float, longitude_deg: float, level: int) -> tuple[int, int]:
    """The OpenStreetMap "slippy map" tile number formula, clamped to the Mercator square."""
    side = 2**level
    latitude_limit = math.degrees(math.atan(math.sinh(math.pi)))
    latitude = math.radians(max(-latitude_limit, min(latitude_limit, latitude_deg)))
    longitude = longitude_deg if longitude_deg < 180.0 else longitude_deg - 360.0
    x = int(math.floor((longitude + 180.0) / 360.0 * side))
    y = int(math.floor((1.0 - math.log(math.tan(latitude) + 1.0 / math.cos(latitude)) / math.pi) / 2.0 * side))
    return min(max(x, 0), side - 1), min(max(y, 0), side - 1)


def slippy_corner(level: int, x: int, y: int) -> tuple[float, float]:
    """The north-west corner of tile ``x, y``: (latitude, longitude) in degrees."""
    side = 2**level
    longitude = x / side * 360.0 - 180.0
    latitude = math.degrees(math.atan(math.sinh(math.pi * (1.0 - 2.0 * y / side))))
    return latitude, longitude


def morton_value(level: int, x: int, y: int) -> int:
    """Level in bits 59..63; bit i of x at bit 2i + 1 and bit i of y at bit 2i."""
    value = level << 59
    for bit in range(level):
        value |= ((x >> bit) & 1) << (2 * bit + 1)
        value |= ((y >> bit) & 1) << (2 * bit)
    return value


def cell_entry(level: int, x: int, y: int) -> dict:
    entry = {
        "level": level,
        "x": x,
        "y": y,
        "string": f"{level}/{x}/{y}",
        "value": morton_value(level, x, y),
        "value_hex": f"{morton_value(level, x, y):016x}",
    }
    entry["parent"] = f"{level - 1}/{x // 2}/{y // 2}" if level > 0 else None
    entry["children"] = (
        [f"{level + 1}/{2 * x + dx}/{2 * y + dy}" for dx in (0, 1) for dy in (0, 1)]
        if level < geo.MAX_LEVEL
        else None
    )
    return entry


# --- Sections ---------------------------------------------------------------------------------------


def geodetic_section() -> dict:
    vectors = []
    for point in POINTS:
        vectors.append(
            {
                "name": point["name"],
                "geodetic": _geodetic_dict(point),
                "ecef": proj_ecef(point["latitude_deg"], point["longitude_deg"], point["height_m"]),
            }
        )
    for point in ECEF_POINTS:
        vectors.append({"name": point["name"], "geodetic": proj_geodetic(point["ecef"]), "ecef": point["ecef"]})
    return {"source": "pyproj (PROJ), EPSG:4979 <-> EPSG:4978", "vectors": vectors}


def cell_section() -> dict:
    vectors = []
    for point in POINTS + CLAMPED_POINTS:
        for level in CELL_LEVELS:
            x, y = slippy_tile(point["latitude_deg"], point["longitude_deg"], level)
            vectors.append({"point": point["name"], "geodetic": _geodetic_dict(point), **cell_entry(level, x, y)})
    # The finest level, for the bit layout's upper end.
    x, y = slippy_tile(POINTS[0]["latitude_deg"], POINTS[0]["longitude_deg"], geo.MAX_LEVEL)
    vectors.append(
        {"point": POINTS[0]["name"], "geodetic": _geodetic_dict(POINTS[0]), **cell_entry(geo.MAX_LEVEL, x, y)}
    )
    return {
        "source": "Web Mercator slippy-map tile formulas and a bit-by-bit Morton interleave (the script)",
        "layout": "level in bits 59..63; bit i of x at bit 2i+1, bit i of y at bit 2i",
        "vectors": vectors,
    }


def tile_corner_section() -> dict:
    vectors = []
    for point in POINTS:
        for level in (geo.ANCHOR_LEVEL, geo.LEAF_LEVEL):
            x, y = slippy_tile(point["latitude_deg"], point["longitude_deg"], level)
            side = 2**level
            # South-west, south-east, north-east, north-west.
            grid_corners = [(x, y + 1), (x + 1, y + 1), (x + 1, y), (x, y)]
            corners = []
            for corner_x, corner_y in grid_corners:
                latitude, longitude = slippy_corner(level, corner_x % side, corner_y)
                corners.append(proj_ecef(latitude, longitude, 0.0))
            vectors.append({"tile": f"{level}/{x}/{y}", "corners_ecef": corners})
    return {
        "source": "inverse slippy-map formula for each corner, then pyproj (PROJ) at height 0",
        "order": "south-west, south-east, north-east, north-west",
        "vectors": vectors,
    }


def anchor_section() -> dict:
    vectors = []
    for point in POINTS:
        anchor = geo.CellId.containing(_geodetic(point), geo.ANCHOR_LEVEL)
        frame = geo.anchor_frame(anchor)
        centre = geo.cell_centre_geodetic(anchor)
        vectors.append(
            {
                "anchor": anchor.to_string(),
                "centre_geodetic": _geodetic_dict(centre),
                **_transform_dict(frame),
            }
        )
    return {
        "source": "avis_world.geo",
        "definition": "ENU at the centre of the anchor's Mercator square on the ellipsoid -> ECEF",
        "vectors": vectors,
    }


def anchor_to_run_section() -> dict:
    karlsruhe = geo.CellId.containing(_geodetic(POINTS[0]), geo.ANCHOR_LEVEL)
    east_of_antimeridian = geo.CellId.containing(_geodetic(POINTS[3]), geo.ANCHOR_LEVEL)
    west_of_antimeridian = geo.CellId.containing(_geodetic(POINTS[4]), geo.ANCHOR_LEVEL)
    pairs = [
        (karlsruhe, karlsruhe),
        (geo.CellId.from_xyz(16, karlsruhe.x + 1, karlsruhe.y), karlsruhe),
        (geo.CellId.from_xyz(16, karlsruhe.x, karlsruhe.y + 1), karlsruhe),
        (geo.CellId.from_xyz(16, karlsruhe.x + 3, karlsruhe.y - 2), karlsruhe),
        (karlsruhe, geo.CellId.from_xyz(16, karlsruhe.x - 5, karlsruhe.y + 4)),
        (west_of_antimeridian, east_of_antimeridian),
    ]
    vectors = []
    for anchor, run_anchor in pairs:
        transform = geo.anchor_to_run(anchor, run_anchor)
        probe = np.array([12.5, -7.25, 3.0])
        vectors.append(
            {
                "anchor": anchor.to_string(),
                "run_anchor": run_anchor.to_string(),
                **_transform_dict(transform),
                "probe_in_anchor": probe.tolist(),
                "probe_in_run": transform.apply(probe).tolist(),
            }
        )
    return {"source": "avis_world.geo", "definition": "anchor frame -> run frame", "vectors": vectors}


def owning_tile_section() -> dict:
    vectors = []
    karlsruhe_anchor = geo.CellId.containing(_geodetic(POINTS[0]), geo.ANCHOR_LEVEL)
    vectors += _owning_vectors_around_leaf(karlsruhe_anchor, _centre_leaf(karlsruhe_anchor))
    # A leaf on the anchor's own north-west corner: neighbours in other anchors.
    vectors += _owning_vectors_around_leaf(
        karlsruhe_anchor,
        geo.CellId.from_xyz(geo.LEAF_LEVEL, karlsruhe_anchor.x * 16, karlsruhe_anchor.y * 16),
    )
    # The antimeridian: column 0's west border is the east edge of column 2^20 - 1, so the points west
    # of it are owned by the last column. Given in the frame of the anchor just west of 180°.
    antimeridian_anchor = geo.CellId.containing(_geodetic(POINTS[3]), geo.ANCHOR_LEVEL)
    antimeridian_leaf = geo.CellId.from_xyz(geo.LEAF_LEVEL, 0, antimeridian_anchor.y * 16 + 7)
    vectors += _owning_vectors_around_leaf(antimeridian_anchor, antimeridian_leaf)
    # Points well inside, at height, and below ground.
    for point in (POINTS[0], POINTS[2]):
        anchor = geo.CellId.containing(_geodetic(point), geo.ANCHOR_LEVEL)
        for height in (0.0, 45.0, -12.0):
            position = geo.geodetic_to_anchor(
                geo.Geodetic(point["latitude_deg"], point["longitude_deg"], height), anchor
            )
            vectors.append(_owning_vector(anchor, position, "inside"))
    return {
        "source": "avis_world.geo",
        "rule": (
            "the vertical plane through an edge's corners containing the up direction at the chord "
            "midpoint; a tile owns its west and north borders; the column is decided by the meridian "
            "planes first, then the row by that column's parallel planes"
        ),
        "border_offset_m": BORDER_OFFSET_M,
        "vectors": vectors,
    }


def heading_section() -> dict:
    return {
        "source": "avis_world.geo",
        "yaw_to_heading": [{"yaw_rad": yaw, "heading_deg": geo.yaw_to_heading_deg(yaw)} for yaw in YAWS_RAD],
        "heading_to_yaw": [
            {"heading_deg": heading, "yaw_rad": geo.heading_deg_to_yaw(heading)} for heading in HEADINGS_DEG
        ],
    }


def epoch_shift_section() -> dict:
    points = {point["name"]: point for point in POINTS}
    vectors = []
    for shift in EPOCH_SHIFTS:
        point = points[shift["point"]]
        shifted = geo.shift_epoch(_geodetic(point), shift["from_epoch"], shift["to_epoch"], shift["plate"])
        vectors.append(
            {
                **shift,
                "geodetic": _geodetic_dict(point),
                "shifted_geodetic": _geodetic_dict(shifted),
                "shifted_ecef": geo.to_ecef(shifted).tolist(),
            }
        )
    return {
        "source": "avis_world.geo",
        "model": "ITRF2020-PMM Euler poles (mas/yr), X' = X + (omega x X)(to - from), no origin rate bias",
        "plates": {name: list(rates) for name, rates in geo.PLATE_ROTATION_RATES_MAS_PER_YEAR.items()},
        "vectors": vectors,
    }


def build_document() -> dict:
    return {
        "format_version": FORMAT_VERSION,
        "generator": "tools/world-builder/scripts/make_golden_vectors.py",
        "tolerances": TOLERANCES,
        "geodetic_ecef": geodetic_section(),
        "cells": cell_section(),
        "tile_corners": tile_corner_section(),
        "anchor_frames": anchor_section(),
        "anchor_to_run": anchor_to_run_section(),
        "owning_tiles": owning_tile_section(),
        "headings": heading_section(),
        "epoch_shifts": epoch_shift_section(),
    }


# --- Helpers ----------------------------------------------------------------------------------------


def _geodetic(point: dict) -> geo.Geodetic:
    return geo.Geodetic(point["latitude_deg"], point["longitude_deg"], point["height_m"])


def _geodetic_dict(point) -> dict:
    if isinstance(point, geo.Geodetic):
        return {"latitude_deg": point.latitude_deg, "longitude_deg": point.longitude_deg, "height_m": point.height_m}
    return {key: point[key] for key in ("latitude_deg", "longitude_deg", "height_m")}


def _transform_dict(transform: geo.RigidTransform) -> dict:
    return {
        "translation": transform.translation.tolist(),
        "rotation_wxyz": transform.quaternion().tolist(),
        "rotation_matrix": transform.rotation.tolist(),
    }


def _centre_leaf(anchor: geo.CellId) -> geo.CellId:
    return geo.CellId.from_xyz(geo.LEAF_LEVEL, anchor.x * 16 + 8, anchor.y * 16 + 8)


def _owning_vector(anchor: geo.CellId, position_in_anchor, kind: str) -> dict:
    position = np.asarray(position_in_anchor, dtype=np.float64)
    return {
        "kind": kind,
        "anchor": anchor.to_string(),
        "point_in_anchor": position.tolist(),
        "tile": geo.owning_tile(position, anchor).to_string(),
    }


def _owning_vectors_around_leaf(anchor: geo.CellId, leaf: geo.CellId) -> list[dict]:
    """Points 1 mm either side of the leaf's west and north borders, and around its north-west corner."""
    to_anchor = geo.anchor_frame(anchor).inverse()
    west, _, north, _ = geo.tile_border_planes(leaf)
    corners = geo.tile_corners_ecef(leaf)
    north_west = corners[3]
    south_west = corners[0]
    north_east = corners[2]
    west_midpoint = (north_west + south_west) * 0.5
    north_midpoint = (north_west + north_east) * 0.5

    vectors = []
    for side_sign, kind in ((-1.0, "east_of_west_border"), (1.0, "west_of_west_border")):
        ecef = west_midpoint + side_sign * BORDER_OFFSET_M * west.normal
        vectors.append(_owning_vector(anchor, to_anchor.apply(ecef), kind))
    for side_sign, kind in ((1.0, "south_of_north_border"), (-1.0, "north_of_north_border")):
        ecef = north_midpoint + side_sign * BORDER_OFFSET_M * north.normal
        vectors.append(_owning_vector(anchor, to_anchor.apply(ecef), kind))
    # Raised 30 m above the border: the plane is vertical, so the owner doesn't change.
    up = geo.up_direction(geo.to_geodetic(west_midpoint))
    for side_sign, kind in ((-1.0, "east_of_west_border_raised"), (1.0, "west_of_west_border_raised")):
        ecef = west_midpoint + 30.0 * up + side_sign * BORDER_OFFSET_M * west.normal
        vectors.append(_owning_vector(anchor, to_anchor.apply(ecef), kind))
    # Around the north-west corner, one point per quadrant.
    for east_sign in (-1.0, 1.0):
        for south_sign in (-1.0, 1.0):
            ecef = north_west - east_sign * BORDER_OFFSET_M * west.normal + south_sign * BORDER_OFFSET_M * north.normal
            kind = f"corner_{'south' if south_sign > 0 else 'north'}_{'east' if east_sign > 0 else 'west'}"
            vectors.append(_owning_vector(anchor, to_anchor.apply(ecef), kind))
    return vectors


# --- Output -----------------------------------------------------------------------------------------


def _format(value, indent: int = 0) -> str:
    """JSON with lists of numbers on one line, so the file reads and diffs well."""
    pad = "  " * indent
    inner = "  " * (indent + 1)
    if isinstance(value, dict):
        if not value:
            return "{}"
        items = [f'{inner}"{key}": {_format(item, indent + 1)}' for key, item in value.items()]
        return "{\n" + ",\n".join(items) + "\n" + pad + "}"
    if isinstance(value, list):
        if all(isinstance(item, (int, float)) and not isinstance(item, bool) for item in value):
            return "[" + ", ".join(_format(item) for item in value) + "]"
        if all(isinstance(item, str) for item in value):
            return "[" + ", ".join(_format(item) for item in value) + "]"
        items = [inner + _format(item, indent + 1) for item in value]
        return "[\n" + ",\n".join(items) + "\n" + pad + "]"
    if isinstance(value, bool):
        return "true" if value else "false"
    if value is None:
        return "null"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, float):
        if not math.isfinite(value):
            raise ValueError("golden vectors must be finite")
        text = repr(value)
        return text if any(character in text for character in ".en") else text + ".0"
    if isinstance(value, str):
        return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'
    raise TypeError(f"can't write {type(value).__name__}")


def render_document() -> str:
    return _format(build_document()) + "\n"


def main(argv: list[str] | None = None) -> int:
    parser = ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--check", action="store_true", help="compare with the file instead of writing it")
    arguments = parser.parse_args(argv)

    text = render_document()
    if arguments.check:
        current = arguments.output.read_text(encoding="utf-8") if arguments.output.exists() else None
        if current != text:
            print(f"{arguments.output} is out of date; run scripts/make_golden_vectors.py", file=sys.stderr)
            return 1
        print(f"{arguments.output} is up to date")
        return 0

    arguments.output.parent.mkdir(parents=True, exist_ok=True)
    with open(arguments.output, "w", encoding="utf-8", newline="\n") as file:
        file.write(text)
    print(f"wrote {arguments.output}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
