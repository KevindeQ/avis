"""Mesh operations of the surface stage (04b §6, §7; 04a §3.5).

- ``seen_counts`` / ``faces_seen``: in how many sweeps a face was seen (a return within about one
  truncation distance of it), for the rule that keeps only faces seen in at least two sweeps.
- ``fill_road_holes`` (D-253): closed boundary loops in near-horizontal ground are filled with a
  constrained Delaunay triangulation of the loop (ear clipping, then Lawson flips that never flip the
  loop's own edges) on the plane fitted to the ground around it. The fill uses the loop's vertices only,
  so it meets the surrounding mesh without T-junctions; its faces are flagged ``FILLED``.
- ``cut_to_tile`` (04a §3.5): keeps the part of the mesh inside the tile's four border planes. A new
  vertex on a mesh edge is computed from the edge's end points in a fixed order (by position) and
  snapped onto the plane, so two tiles cutting the same edge get the same vertex, bit for bit.
- ``zip_border``: inserts each side's border vertices into the other side's border edges (splitting the
  triangle on that edge), so tiles of different voxel sizes or anchor frames meet without T-junctions.

Every order here (loops, ears, flips, insertions) follows vertex indices or positions, never hashing,
so the result repeats.
"""

from __future__ import annotations

from dataclasses import dataclass, field

import numpy as np

from avis_world.tiling import INWARD, Plane, TileFrame, move_points
from avis_world.tsdf import pack, packed_offset, unpack

FILLED = 1  # AVIS_face_attributes flags bit 0 (04a appendix A)
CHANGED = 2
BORDER_EPSILON_M = 1e-7  # a vertex this close to a border plane is on it


@dataclass
class TileMesh:
    """One leaf tile's full-detail mesh in its anchor frame (``positions`` in ``f64``)."""

    frame: TileFrame
    voxel: float
    band: str
    positions: np.ndarray  # n × 3 f64, anchor frame
    triangles: np.ndarray  # m × 3 i64, counter-clockwise seen from outside
    flags: np.ndarray  # m u8: FILLED, CHANGED
    statistics: dict = field(default_factory=dict)
    classes: np.ndarray | None = None  # m u8, class table ids (the semantics stage, 18.7)
    reflectivity: np.ndarray | None = None  # m u8, round(rho * 255) (the reflectivity stage, 18.7)

    @property
    def tile(self):
        return self.frame.tile

    @property
    def anchor(self):
        return self.frame.anchor

    @property
    def origin(self) -> np.ndarray:
        return self.frame.origin

    def vertices(self) -> np.ndarray:
        """``f32`` vertices relative to the tile origin, as the pack stores them (04a §3.5)."""
        return (self.positions - self.frame.origin).astype(np.float32)

    def border(self, side: int) -> np.ndarray:
        """Indices of the vertices on one border plane (0 west, 1 east, 2 north, 3 south)."""
        return np.flatnonzero(np.abs(self.frame.planes[side].distance(self.positions)) <= BORDER_EPSILON_M)


# =====================================================================================================
# Basics
# =====================================================================================================


def face_normals(positions: np.ndarray, triangles: np.ndarray) -> np.ndarray:
    """Unnormalised face normals (twice the area)."""
    a, b, c = (positions[triangles[:, i]] for i in range(3))
    return np.cross(b - a, c - a)


def slopes_deg(positions: np.ndarray, triangles: np.ndarray) -> np.ndarray:
    normals = face_normals(positions, triangles)
    length = np.maximum(np.linalg.norm(normals, axis=1), 1e-300)
    return np.degrees(np.arccos(np.clip(normals[:, 2] / length, -1.0, 1.0)))


def compact(positions: np.ndarray, triangles: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    """Drops unused vertices, keeping the order of the others."""
    used, inverse = np.unique(triangles, return_inverse=True)
    return positions[used], inverse.reshape(-1, 3)


def small_components(positions: np.ndarray, triangles: np.ndarray, min_area_m2: float) -> np.ndarray:
    """Which faces belong to a piece of the mesh, its faces joined through shared vertices, under ``min_area_m2``."""
    from scipy.sparse import coo_matrix
    from scipy.sparse.csgraph import connected_components

    if len(triangles) == 0:
        return np.zeros(0, dtype=bool)
    edges = _edges(triangles)
    graph = coo_matrix((np.ones(len(edges)), (edges[:, 0], edges[:, 1])), shape=(len(positions), len(positions)))
    count, labels = connected_components(graph, directed=False)
    piece = labels[triangles[:, 0]]
    p = positions[triangles]
    area = 0.5 * np.linalg.norm(np.cross(p[:, 1] - p[:, 0], p[:, 2] - p[:, 0]), axis=1)
    return np.bincount(piece, weights=area, minlength=count)[piece] < min_area_m2


def _edges(triangles: np.ndarray) -> np.ndarray:
    """Every directed edge (m·3 × 2): triangle i's edges are rows 3i, 3i+1, 3i+2 ((a,b), (b,c), (c,a))."""
    return triangles[:, [0, 1, 1, 2, 2, 0]].reshape(-1, 2)


def boundary_edges(triangles: np.ndarray, vertex_count: int) -> np.ndarray:
    """Row indices into ``_edges``: the directed edges whose undirected edge belongs to one triangle only."""
    edges = _edges(triangles)
    undirected = np.sort(edges, axis=1)
    keys = undirected[:, 0] * np.int64(vertex_count) + undirected[:, 1]
    _, inverse, counts = np.unique(keys, return_inverse=True, return_counts=True)
    return np.flatnonzero(counts[inverse] == 1)


# =====================================================================================================
# Sweeps that saw a face
# =====================================================================================================


_NEIGHBOURHOOD = packed_offset(np.array([(dx, dy, dz) for dx in (-1, 0, 1) for dy in (-1, 0, 1) for dz in (-1, 0, 1)]))


@dataclass
class SeenCells:
    cell: float
    keys: np.ndarray  # sorted packed cells
    sweeps: np.ndarray  # how many sweeps had a return in the cell or one of its 26 neighbours
    low: np.ndarray | None = None  # the region (whole cells) these cells were cropped to, or None for all
    high: np.ndarray | None = None

    def within(self, low: np.ndarray, high: np.ndarray) -> SeenCells:
        """Only the cells that meet the box ``[low, high]``: the same counts for any point inside it."""
        first = np.floor(np.asarray(low, dtype=np.float64) / self.cell).astype(np.int64)
        last = np.floor(np.asarray(high, dtype=np.float64) / self.cell).astype(np.int64)
        cells = unpack(self.keys)
        keep = np.all((cells >= first) & (cells <= last), axis=1)
        return SeenCells(self.cell, self.keys[keep], self.sweeps[keep], first * self.cell, (last + 1) * self.cell)

    def count(self, points: np.ndarray) -> np.ndarray:
        if self.low is not None and len(points) and (np.any(points < self.low) or np.any(points >= self.high)):
            raise ValueError("points outside the region the seen cells were cropped to")
        if len(self.keys) == 0:
            return np.zeros(len(points), dtype=np.int64)
        keys = pack(np.floor(points / self.cell).astype(np.int64))
        index = np.minimum(np.searchsorted(self.keys, keys), len(self.keys) - 1)
        return np.where(self.keys[index] == keys, self.sweeps[index], 0)


def seen_counts(sweeps: list[np.ndarray], cell: float) -> SeenCells:
    """Per cell of size ``cell``, the number of sweeps with a return in it or next to it."""
    pairs_cell, pairs_sweep = [], []
    for index, points in enumerate(sweeps):
        if len(points) == 0:
            continue
        cells = np.unique(pack(np.floor(points / cell).astype(np.int64)))
        dilated = np.unique((cells[:, None] + _NEIGHBOURHOOD[None, :]).ravel())
        pairs_cell.append(dilated)
        pairs_sweep.append(np.full(len(dilated), index, dtype=np.int64))
    if not pairs_cell:
        return SeenCells(cell, np.zeros(0, np.int64), np.zeros(0, np.int64))
    keys, counts = np.unique(np.concatenate(pairs_cell), return_counts=True)  # each sweep adds a cell once
    return SeenCells(cell, keys, counts)


def faces_seen(positions: np.ndarray, triangles: np.ndarray, seen: SeenCells) -> np.ndarray:
    centroids = positions[triangles].mean(axis=1)
    return seen.count(centroids)


# =====================================================================================================
# Holes in the road (D-253)
# =====================================================================================================


@dataclass(frozen=True)
class HoleSettings:
    max_area_m2: float = 50.0  # larger gaps stay open and are counted
    max_slope_deg: float = 30.0  # the ground fitted around the hole, and the faces around it (04a §5)
    min_ground_share: float = 0.75  # of the area of the faces around the hole, within the slope limit
    max_residual_m: float = 0.1  # RMS of the ground around the hole from its fitted plane

    def as_dict(self) -> dict:
        return {"max_area_m2": self.max_area_m2, "max_slope_deg": self.max_slope_deg,
                "min_ground_share": self.min_ground_share, "max_residual_m": self.max_residual_m}


def boundary_loops(triangles: np.ndarray, vertex_count: int) -> list[list[int]]:
    """Closed loops of boundary edges, each as vertex indices in the direction of its triangles' winding.

    Loops start at their smallest edge; where a vertex has several boundary edges leaving it, the one to
    the smallest vertex is taken first. Chains that don't close are left out.
    """
    edges = _edges(triangles)[boundary_edges(triangles, vertex_count)]
    if len(edges) == 0:
        return []
    order = np.lexsort((edges[:, 1], edges[:, 0]))
    edges = edges[order]
    leaving: dict[int, list[int]] = {}
    for row, (start, _) in enumerate(edges):
        leaving.setdefault(int(start), []).append(row)
    used = np.zeros(len(edges), dtype=bool)
    loops = []
    for first in range(len(edges)):
        if used[first]:
            continue
        loop, row = [int(edges[first, 0])], first
        closed = False
        while True:
            used[row] = True
            target = int(edges[row, 1])
            if target == loop[0]:
                closed = True
                break
            loop.append(target)
            candidates = [r for r in leaving.get(target, []) if not used[r]]
            if not candidates:
                break
            row = candidates[0]
        if closed and len(loop) >= 3:
            loops.append(loop)
    return loops


def signed_area_xy(points: np.ndarray) -> float:
    x, y = points[:, 0], points[:, 1]
    return 0.5 * float(np.sum(x * np.roll(y, -1) - np.roll(x, -1) * y))


def fit_plane(points: np.ndarray) -> tuple[np.ndarray, float]:
    """Least-squares plane ``z = a·x + b·y + c`` (about the centroid): (unit normal pointing up, RMS residual)."""
    centred = points - points.mean(axis=0)
    design = np.column_stack([centred[:, 0], centred[:, 1], np.ones(len(points))])
    solution, *_ = np.linalg.lstsq(design, centred[:, 2], rcond=None)
    residual = centred[:, 2] - design @ solution
    normal = np.array([-solution[0], -solution[1], 1.0])
    return normal / np.linalg.norm(normal), float(np.sqrt(np.mean(residual ** 2)))


def _cross(o: np.ndarray, a: np.ndarray, b: np.ndarray):
    return (a[..., 0] - o[..., 0]) * (b[..., 1] - o[..., 1]) - (a[..., 1] - o[..., 1]) * (b[..., 0] - o[..., 0])


def ear_clip(points: np.ndarray) -> list[tuple[int, int, int]] | None:
    """Triangulates a simple counter-clockwise polygon (2D) by ear clipping; None if it finds no ear."""
    remaining = list(range(len(points)))
    triangles = []
    scale = max(float(np.ptp(points, axis=0).max()), 1e-9)
    epsilon = 1e-12 * scale * scale
    while len(remaining) > 3:
        polygon = points[remaining]
        previous, following = np.roll(polygon, 1, axis=0), np.roll(polygon, -1, axis=0)
        convex = _cross(previous, polygon, following) > epsilon
        clipped = False
        for i in np.flatnonzero(convex):
            a, b, c = previous[i], polygon[i], following[i]
            others = np.ones(len(remaining), dtype=bool)
            others[[(i - 1) % len(remaining), i, (i + 1) % len(remaining)]] = False
            test = polygon[others]
            # Points equal to a corner don't block the ear (pinched loops touch themselves there).
            test = test[~(np.all(test == a, axis=1) | np.all(test == b, axis=1) | np.all(test == c, axis=1))]
            if len(test):
                inside = ((_cross(a, b, test) >= -epsilon) & (_cross(b, c, test) >= -epsilon)
                          & (_cross(c, a, test) >= -epsilon))
                if inside.any():
                    continue
            triangles.append((remaining[(i - 1) % len(remaining)], remaining[i], remaining[(i + 1) % len(remaining)]))
            del remaining[i]
            clipped = True
            break
        if not clipped:
            return None
    if _cross(points[remaining[0]], points[remaining[1]], points[remaining[2]]) <= epsilon:
        return None
    triangles.append(tuple(remaining))
    return triangles


def _in_circumcircle(a, b, c, d) -> bool:
    """Whether d lies strictly inside the circumcircle of the counter-clockwise triangle a, b, c."""
    rows = np.array([[a[0] - d[0], a[1] - d[1], (a[0] - d[0]) ** 2 + (a[1] - d[1]) ** 2],
                     [b[0] - d[0], b[1] - d[1], (b[0] - d[0]) ** 2 + (b[1] - d[1]) ** 2],
                     [c[0] - d[0], c[1] - d[1], (c[0] - d[0]) ** 2 + (c[1] - d[1]) ** 2]])
    scale = max(float(np.abs(rows).max()), 1e-300)
    return float(np.linalg.det(rows)) > 1e-12 * scale ** 2


def delaunay_flips(points: np.ndarray, triangles: list[tuple[int, int, int]], max_passes: int = 100) -> list[tuple[int, int, int]]:
    """Lawson flips towards the constrained Delaunay triangulation; the polygon's own edges never flip."""
    count = len(points)
    polygon_edges = {frozenset((i, (i + 1) % count)) for i in range(count)}
    triangles = [tuple(t) for t in triangles]
    for _ in range(max_passes):
        owner: dict[tuple[int, int], int] = {}
        for index, (a, b, c) in enumerate(triangles):
            owner[(a, b)], owner[(b, c)], owner[(c, a)] = index, index, index
        flipped = False
        done: set[int] = set()
        for (a, b) in sorted(owner):
            first = owner[(a, b)]
            second = owner.get((b, a))
            if second is None or frozenset((a, b)) in polygon_edges or first in done or second in done:
                continue
            c = next(v for v in triangles[first] if v not in (a, b))
            d = next(v for v in triangles[second] if v not in (a, b))
            pa, pb, pc, pd = points[a], points[b], points[c], points[d]
            if not _in_circumcircle(pa, pb, pc, pd):
                continue
            if _cross(pc, pd, pa) * _cross(pc, pd, pb) >= 0.0:  # not a convex quadrilateral
                continue
            triangles[first], triangles[second] = (c, a, d), (d, b, c)
            done.update((first, second))
            flipped = True
        if not flipped:
            break
    return triangles


@dataclass
class HoleReport:
    filled: int = 0
    filled_area_m2: float = 0.0
    too_large: int = 0
    not_ground: int = 0
    failed: int = 0

    def as_dict(self) -> dict:
        return {"filled": self.filled, "filled_area_m2": round(self.filled_area_m2, 3), "too_large": self.too_large,
                "not_ground": self.not_ground, "failed": self.failed}


def fill_road_holes(positions: np.ndarray, triangles: np.ndarray, flags: np.ndarray,
                    settings: HoleSettings = HoleSettings()) -> tuple[np.ndarray, np.ndarray, HoleReport]:
    """Fills the holes in the ground (D-253); returns the triangles and flags with the fills appended.

    A hole is a closed boundary loop that winds clockwise seen from above (the faces around it face up,
    so the hole is on its right); it's filled when its area is at most ``max_area_m2``, the faces
    touching it are mostly within the slope limit, and the plane fitted to them is within the slope limit
    with a small residual. Holes in walls and facades stay open: their loops hardly wind seen from above,
    and the faces around them are steep.
    """
    report = HoleReport()
    if len(triangles) == 0:
        return triangles, flags, report
    loops = boundary_loops(triangles, len(positions))
    if not loops:
        return triangles, flags, report
    normals = face_normals(positions, triangles)
    areas = 0.5 * np.linalg.norm(normals, axis=1)
    cos_limit = np.cos(np.radians(settings.max_slope_deg))
    flat = normals[:, 2] >= cos_limit * 2.0 * areas
    corner_order = np.argsort(triangles.ravel(), kind="stable")
    corner_starts = np.searchsorted(triangles.ravel()[corner_order], np.arange(len(positions) + 1))
    added_triangles, added_flags = [], []
    for loop in loops:
        loop_points = positions[loop]
        area = -signed_area_xy(loop_points)
        if area <= 0.0:
            continue  # an outer boundary
        if area > settings.max_area_m2:
            report.too_large += 1
            continue
        touching = np.unique(np.concatenate([corner_order[corner_starts[v]:corner_starts[v + 1]] for v in loop]) // 3)
        ground_share = areas[touching][flat[touching]].sum() / max(areas[touching].sum(), 1e-300)
        ring = positions[np.unique(triangles[touching])]
        normal, residual = fit_plane(ring)
        if ground_share < settings.min_ground_share or normal[2] < cos_limit or residual > settings.max_residual_m:
            report.not_ground += 1
            continue
        polygon = loop_points[::-1, :2]  # counter-clockwise seen from above
        local = ear_clip(polygon)
        if local is None:
            report.failed += 1
            continue
        local = delaunay_flips(polygon, local)
        reversed_loop = loop[::-1]
        added_triangles.extend((reversed_loop[a], reversed_loop[b], reversed_loop[c]) for a, b, c in local)
        added_flags.extend([FILLED] * len(local))
        report.filled += 1
        report.filled_area_m2 += area
    if not added_triangles:
        return triangles, flags, report
    return (np.vstack([triangles, np.array(added_triangles, dtype=np.int64)]),
            np.concatenate([flags, np.array(added_flags, dtype=np.uint8)]), report)


# =====================================================================================================
# Cutting along the border planes (04a §3.5)
# =====================================================================================================


def _cut_point(first: np.ndarray, second: np.ndarray, plane: Plane) -> np.ndarray:
    """Where the segment crosses the plane, from its end points in position order, snapped onto the plane."""
    if tuple(second) < tuple(first):
        first, second = second, first
    d_first, d_second = float(plane.distance(first)), float(plane.distance(second))
    point = first + (second - first) * (d_first / (d_first - d_second))
    return point - plane.normal * float(plane.distance(point))


def _clip_polygon(polygon: list[np.ndarray], plane: Plane, sign: float) -> list[np.ndarray]:
    result = []
    count = len(polygon)
    for i in range(count):
        current, following = polygon[i], polygon[(i + 1) % count]
        inside_current = sign * float(plane.distance(current)) >= 0.0
        inside_following = sign * float(plane.distance(following)) >= 0.0
        if inside_current:
            result.append(current)
        if inside_current != inside_following:
            result.append(_cut_point(current, following, plane))
    return result


def cut_to_tile(positions: np.ndarray, triangles: np.ndarray, flags: np.ndarray, frame: TileFrame):
    """The part of the mesh inside the tile: ``(positions, triangles, flags)``, vertices ordered by position.

    Triangles inside every plane stay as they are, those outside one plane go, the others are clipped
    plane by plane (west, east, north, south) and fanned from their first vertex. Vertices within
    ``BORDER_EPSILON_M`` of a plane are snapped onto it; exact duplicates are merged.
    """
    if len(triangles) == 0:
        return np.zeros((0, 3)), np.zeros((0, 3), dtype=np.int64), np.zeros(0, dtype=np.uint8)
    inward = frame.inward(positions)  # n × 4
    corner_inward = inward[triangles]  # m × 3 × 4
    inside = np.all(corner_inward >= 0.0, axis=(1, 2))
    outside = np.any(np.all(corner_inward < 0.0, axis=1), axis=1)
    straddling = np.flatnonzero(~inside & ~outside)

    new_points, new_triangles, new_flags = [], [], []
    for index in straddling:
        polygon = [positions[v] for v in triangles[index]]
        for plane, sign in zip(frame.planes, INWARD):
            polygon = _clip_polygon(polygon, plane, sign)
            if len(polygon) < 3:
                break
        if len(polygon) < 3:
            continue
        base = len(new_points)
        new_points.extend(polygon)
        for k in range(1, len(polygon) - 1):
            new_triangles.append((base, base + k, base + k + 1))
            new_flags.append(flags[index])

    kept = triangles[inside]
    all_positions = positions
    all_triangles = kept
    all_flags = flags[inside]
    if new_triangles:
        offset = len(positions)
        all_positions = np.vstack([positions, np.array(new_points)])
        all_triangles = np.vstack([kept, np.array(new_triangles, dtype=np.int64) + offset])
        all_flags = np.concatenate([all_flags, np.array(new_flags, dtype=np.uint8)])

    all_positions = all_positions.copy()
    for plane in frame.planes:
        distance = plane.distance(all_positions)
        near = np.abs(distance) <= BORDER_EPSILON_M
        all_positions[near] -= distance[near, None] * plane.normal
    unique, inverse = np.unique(all_positions, axis=0, return_inverse=True)
    all_triangles = inverse[all_triangles].reshape(-1, 3)
    area = np.linalg.norm(face_normals(unique, all_triangles), axis=1)
    keep = ((all_triangles[:, 0] != all_triangles[:, 1]) & (all_triangles[:, 1] != all_triangles[:, 2])
            & (all_triangles[:, 0] != all_triangles[:, 2]) & (area > 0.0))
    positions_out, triangles_out = compact(unique, all_triangles[keep])
    return positions_out, triangles_out, all_flags[keep]


# =====================================================================================================
# Zipping neighbouring tiles
# =====================================================================================================


@dataclass
class ZipReport:
    inserted: int = 0
    unmatched: int = 0


def _border_edge_rows(mesh: TileMesh, side: int) -> list[list[int]]:
    """[triangle, corner] of each boundary edge with both ends on the side's plane (corner = the edge's start)."""
    on_plane = np.zeros(len(mesh.positions), dtype=bool)
    on_plane[mesh.border(side)] = True
    rows = boundary_edges(mesh.triangles, len(mesh.positions))
    edges = _edges(mesh.triangles)[rows]
    keep = on_plane[edges[:, 0]] & on_plane[edges[:, 1]]
    return [[int(row // 3), int(row % 3)] for row in rows[keep]]


def insert_border_points(mesh: TileMesh, side: int, points: np.ndarray, tolerance: float, report: ZipReport) -> None:
    """Inserts points (the neighbour's border vertices, in this mesh's frame) into this side's border edges."""
    positions = [p for p in mesh.positions]
    triangles = [list(t) for t in mesh.triangles]
    flags = list(mesh.flags)
    edges = _border_edge_rows(mesh, side)
    existing = mesh.positions[mesh.border(side)]
    for point in points:
        if len(existing) and np.min(np.linalg.norm(existing - point, axis=1)) <= 1e-6:
            continue
        if not edges:
            report.unmatched += 1
            continue
        starts = np.array([positions[triangles[t][c]] for t, c in edges])
        ends = np.array([positions[triangles[t][(c + 1) % 3]] for t, c in edges])
        direction = ends - starts
        length2 = np.maximum(np.sum(direction * direction, axis=1), 1e-300)
        fraction = np.clip(np.sum((point - starts) * direction, axis=1) / length2, 0.0, 1.0)
        distance = np.linalg.norm(starts + fraction[:, None] * direction - point, axis=1)
        best = int(np.argmin(distance))
        if distance[best] > tolerance or not 1e-9 < fraction[best] < 1.0 - 1e-9:
            report.unmatched += 1
            continue
        triangle, corner = edges[best]
        a, b, c = triangles[triangle][corner], triangles[triangle][(corner + 1) % 3], triangles[triangle][(corner + 2) % 3]
        new = len(positions)
        positions.append(np.array(point, dtype=np.float64))
        triangles[triangle] = [a, new, c]
        triangles.append([new, b, c])
        flags.append(flags[triangle])
        edges[best] = [triangle, 0]  # (a, new) starts at corner 0 of [a, new, c]
        edges.append([len(triangles) - 1, 0])  # (new, b)
        existing = np.vstack([existing, point]) if len(existing) else np.array([point])
        report.inserted += 1
    mesh.positions = np.array(positions).reshape(-1, 3)
    mesh.triangles = np.array(triangles, dtype=np.int64).reshape(-1, 3)
    mesh.flags = np.array(flags, dtype=np.uint8)


def zip_border(first: TileMesh, first_side: int, second: TileMesh, second_side: int, tolerance: float) -> ZipReport:
    """Makes two neighbours' vertices on their shared edge the same set: each side's border vertices (as
    they were before) go into the other side's border edges, in order of position."""
    report = ZipReport()
    first_points = first.positions[first.border(first_side)]
    second_points = second.positions[second.border(second_side)]
    first_points = first_points[np.lexsort(first_points.T[::-1])] if len(first_points) else first_points
    second_points = second_points[np.lexsort(second_points.T[::-1])] if len(second_points) else second_points
    if len(second_points):
        insert_border_points(first, first_side, move_points(second_points, second.anchor, first.anchor), tolerance, report)
    if len(first_points):
        insert_border_points(second, second_side, move_points(first_points, first.anchor, second.anchor), tolerance, report)
    return report
