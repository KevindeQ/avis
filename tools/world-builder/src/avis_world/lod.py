"""LODs: levels 19, 18 and 17 by quadric-error simplification of merged children (04b §6.2, 04a §3.5).

A level-L mesh merges its four children of level L+1 (welding their shared border vertices) and is
simplified to a budget of the full-detail triangles under it: about 25 %, 6 % and 2 % for levels 19, 18
and 17. The simplification collapses edges by quadric error (Garland–Heckbert, with boundary quadrics),
in passes: each pass ranks every allowed collapse by cost and takes the cheapest ones whose
neighbourhoods don't touch, until the budget is met or nothing is allowed.

What stays:
- **The cell's border vertices** are never moved or removed: they are the full-detail border vertices on
  the cell's outer edges (``sides``: one bit per edge, carried from the leaves up), so every LOD of two
  neighbours shares them and meets without cracks.
- **Features**: boundary edges, sharp edges (dihedral above 30°, which keeps kerbs), class boundaries and
  the edges of filled patches. A vertex on exactly two feature edges may only collapse along one of them
  onto its other end; one on more (a feature's corner) stays; a vertex off the features collapses freely
  (to either end or the midpoint, whichever costs least).
- **Faces** keep their class, reflectivity and flags; a collapse is refused if it would turn a face over
  or break the mesh's manifold neighbourhood (the link condition).

Every order (candidates by cost, then by vertex) is fixed, so the result repeats.
"""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from avis_world.geo import CellId
from avis_world.mesh import BORDER_EPSILON_M, TileMesh
from avis_world.parallel import SERIAL, TilePool
from avis_world.tiling import TileFrame, tile_frame

LOD_LEVELS = (19, 18, 17)
LOD_BUDGETS = {19: 0.25, 18: 0.06, 17: 0.02}  # of the full-detail triangles under the cell
WEST, EAST, NORTH, SOUTH = 1, 2, 4, 8
SIDE_BITS = (WEST, EAST, NORTH, SOUTH)


@dataclass(frozen=True)
class LodSettings:
    sharp_deg: float = 30.0
    boundary_weight: float = 1.0  # boundary quadrics, relative to the faces'
    min_normal_dot: float = 0.2  # a collapse may turn a face by less than about 78°
    max_passes: int = 200

    def as_dict(self) -> dict:
        return {"levels": list(LOD_LEVELS), "budgets": {str(level): LOD_BUDGETS[level] for level in LOD_LEVELS},
                "method": "quadric error edge collapse", "sharp_deg": self.sharp_deg,
                "kept": ["cell border vertices", "boundary edges", "sharp edges", "class boundaries", "filled outlines"]}


@dataclass
class LodMesh:
    frame: TileFrame
    positions: np.ndarray  # n × 3 f64, anchor frame
    triangles: np.ndarray  # m × 3
    classes: np.ndarray  # m u8
    reflectivity: np.ndarray  # m u8
    flags: np.ndarray  # m u8
    sides: np.ndarray  # n u8: the cell edges each vertex lies on (WEST, EAST, NORTH, SOUTH)
    full_triangles: int  # the full-detail triangles under the cell

    @property
    def tile(self) -> CellId:
        return self.frame.tile

    @property
    def level(self) -> int:
        return self.frame.tile.level

    def vertices(self) -> np.ndarray:
        return (self.positions - self.frame.origin).astype(np.float32)


def from_leaf(mesh: TileMesh) -> LodMesh:
    sides = np.zeros(len(mesh.positions), dtype=np.uint8)
    for bit, plane in zip(SIDE_BITS, mesh.frame.planes):
        sides[np.abs(plane.distance(mesh.positions)) <= BORDER_EPSILON_M] |= bit
    return LodMesh(mesh.frame, mesh.positions.copy(), mesh.triangles.copy(), mesh.classes.copy(),
                   mesh.reflectivity.copy(), mesh.flags.copy(), sides, len(mesh.triangles))


def merge(children: list[LodMesh], parent: CellId) -> LodMesh:
    """The children (in id order) as one mesh of ``parent``, their shared border vertices welded (within 1 µm)."""
    from scipy.sparse import coo_matrix
    from scipy.sparse.csgraph import connected_components
    from scipy.spatial import cKDTree

    positions, triangles, sides = [], [], []
    classes, reflectivity, flags = [], [], []
    offset = 0
    for child in sorted(children, key=lambda c: c.tile):
        cx, cy = child.tile.x & 1, child.tile.y & 1
        outer = (WEST if cx == 0 else EAST) | (NORTH if cy == 0 else SOUTH)
        positions.append(child.positions)
        triangles.append(child.triangles + offset)
        sides.append(child.sides & outer)
        classes.append(child.classes)
        reflectivity.append(child.reflectivity)
        flags.append(child.flags)
        offset += len(child.positions)
    positions = np.vstack(positions)
    triangles = np.vstack(triangles)
    sides = np.concatenate(sides)
    classes, reflectivity, flags = np.concatenate(classes), np.concatenate(reflectivity), np.concatenate(flags)

    pairs = cKDTree(positions).query_pairs(1e-6, output_type="ndarray")
    count = len(positions)
    graph = coo_matrix((np.ones(len(pairs)), (pairs[:, 0], pairs[:, 1])) if len(pairs) else ([], ([], [])),
                       shape=(count, count))
    _, labels = connected_components(graph, directed=False)
    _, first = np.unique(labels, return_index=True)  # the lowest index of each group represents it
    representative = first[labels]
    merged_sides = np.zeros(count, dtype=np.uint8)
    np.bitwise_or.at(merged_sides, representative, sides)
    triangles = representative[triangles]
    keep = (triangles[:, 0] != triangles[:, 1]) & (triangles[:, 1] != triangles[:, 2]) & (triangles[:, 0] != triangles[:, 2])
    triangles, classes, reflectivity, flags = triangles[keep], classes[keep], reflectivity[keep], flags[keep]
    _, unique_faces = np.unique(np.sort(triangles, axis=1), axis=0, return_index=True)
    unique_faces = np.sort(unique_faces)
    triangles, classes = triangles[unique_faces], classes[unique_faces]
    reflectivity, flags = reflectivity[unique_faces], flags[unique_faces]
    used, inverse = np.unique(triangles, return_inverse=True)
    return LodMesh(tile_frame(parent), positions[used], inverse.reshape(-1, 3), classes, reflectivity, flags,
                   merged_sides[used], sum(child.full_triangles for child in children))


# =====================================================================================================
# Quadric-error simplification
# =====================================================================================================


def _unit_normals(positions: np.ndarray, triangles: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    a, b, c = (positions[triangles[:, i]] for i in range(3))
    normals = np.cross(b - a, c - a)
    doubled_area = np.linalg.norm(normals, axis=1)
    return normals / np.maximum(doubled_area, 1e-300)[:, None], doubled_area


def _plane_quadric(normal: np.ndarray, point: np.ndarray, weight: np.ndarray) -> np.ndarray:
    plane = np.column_stack([normal, -np.sum(normal * point, axis=1)])
    return weight[:, None, None] * plane[:, :, None] * plane[:, None, :]


@dataclass
class _Edges:
    vertices: np.ndarray  # e × 2, sorted
    faces: np.ndarray  # e × 2, the second −1 for a boundary edge
    count: np.ndarray  # e: faces on the edge


def _edges(triangles: np.ndarray, vertex_count: int) -> _Edges:
    directed = triangles[:, [0, 1, 1, 2, 2, 0]].reshape(-1, 2)
    undirected = np.sort(directed, axis=1)
    keys = undirected[:, 0] * np.int64(vertex_count) + undirected[:, 1]
    order = np.argsort(keys, kind="stable")
    keys = keys[order]
    starts = np.flatnonzero(np.r_[True, keys[1:] != keys[:-1]])
    counts = np.diff(np.r_[starts, len(keys)])
    faces = np.full((len(starts), 2), -1, dtype=np.int64)
    faces[:, 0] = order[starts] // 3
    second = counts >= 2
    faces[second, 1] = order[starts[second] + 1] // 3
    return _Edges(undirected[order[starts]], faces, counts)


def initial_quadrics(positions: np.ndarray, triangles: np.ndarray, settings: LodSettings) -> np.ndarray:
    normals, doubled_area = _unit_normals(positions, triangles)
    quadrics = np.zeros((len(positions), 4, 4))
    face_quadrics = _plane_quadric(normals, positions[triangles[:, 0]], doubled_area / 2.0)
    for corner in range(3):
        np.add.at(quadrics, triangles[:, corner], face_quadrics)
    edges = _edges(triangles, len(positions))
    boundary = np.flatnonzero(edges.count == 1)
    if len(boundary):
        a, b = positions[edges.vertices[boundary, 0]], positions[edges.vertices[boundary, 1]]
        along = b - a
        side = np.cross(along, normals[edges.faces[boundary, 0]])
        length = np.linalg.norm(side, axis=1)
        valid = length > 1e-12
        side = side[valid] / length[valid, None]
        weight = settings.boundary_weight * np.sum(along[valid] ** 2, axis=1)
        boundary_quadrics = _plane_quadric(side, a[valid], weight)
        np.add.at(quadrics, edges.vertices[boundary[valid], 0], boundary_quadrics)
        np.add.at(quadrics, edges.vertices[boundary[valid], 1], boundary_quadrics)
    return quadrics


def _cost(quadric: np.ndarray, point: np.ndarray) -> np.ndarray:
    homogeneous = np.column_stack([point, np.ones(len(point))])
    return np.einsum("ni,nij,nj->n", homogeneous, quadric, homogeneous)


def simplify(mesh: LodMesh, target: int, settings: LodSettings = LodSettings()) -> dict:
    """Simplifies ``mesh`` in place towards ``target`` triangles; returns statistics."""
    positions = mesh.positions.copy()
    triangles = mesh.triangles.copy()
    classes, reflectivity, flags = mesh.classes.copy(), mesh.reflectivity.copy(), mesh.flags.copy()
    quadrics = initial_quadrics(positions, triangles, settings)
    cos_sharp = np.cos(np.radians(settings.sharp_deg))
    passes = 0
    while len(triangles) > target and passes < settings.max_passes:
        passes += 1
        collapses = _one_pass(positions, triangles, classes, flags, mesh.sides, quadrics, cos_sharp,
                              len(triangles) - target, settings)
        if not collapses:
            break
        keep = np.array([c[0] for c in collapses], dtype=np.int64)
        remove = np.array([c[1] for c in collapses], dtype=np.int64)
        positions[keep] = np.array([c[2] for c in collapses])
        quadrics[keep] += quadrics[remove]
        remap = np.arange(len(positions))
        remap[remove] = keep
        triangles = remap[triangles]
        alive = (triangles[:, 0] != triangles[:, 1]) & (triangles[:, 1] != triangles[:, 2]) & (triangles[:, 0] != triangles[:, 2])
        triangles, classes, reflectivity, flags = triangles[alive], classes[alive], reflectivity[alive], flags[alive]
    used, inverse = np.unique(triangles, return_inverse=True)
    mesh.positions, mesh.triangles = positions[used], inverse.reshape(-1, 3)
    mesh.sides = mesh.sides[used]
    mesh.classes, mesh.reflectivity, mesh.flags = classes, reflectivity, flags
    return {"passes": passes, "triangles": int(len(mesh.triangles)), "target": int(target)}


def _one_pass(positions, triangles, classes, flags, sides, quadrics, cos_sharp, budget, settings) -> list:
    vertex_count = len(positions)
    normals, doubled_area = _unit_normals(positions, triangles)
    edges = _edges(triangles, vertex_count)
    interior = edges.count == 2
    first, second = edges.faces[:, 0], np.where(interior, edges.faces[:, 1], edges.faces[:, 0])
    sharp = interior & (np.sum(normals[first] * normals[second], axis=1) < cos_sharp)
    differs = interior & ((classes[first] != classes[second]) | (flags[first] != flags[second]))
    feature = (edges.count == 1) | sharp | differs
    nonmanifold = edges.count > 2
    degree = np.bincount(edges.vertices[feature].ravel(), minlength=vertex_count)
    locked = (sides != 0) | ((degree > 0) & (degree != 2))
    locked[edges.vertices[nonmanifold].ravel()] = True
    on_feature = (degree == 2) & ~locked

    u, v = edges.vertices[:, 0], edges.vertices[:, 1]
    plain_u, plain_v = ~locked[u] & ~on_feature[u], ~locked[v] & ~on_feature[v]
    options = []  # (edge index, keep, remove, position)

    def add(mask, keep, remove, position):
        index = np.flatnonzero(mask)
        if len(index):
            options.append((index, keep[index], remove[index], position[index]))

    both_plain = plain_u & plain_v & ~nonmanifold
    middle = (positions[u] + positions[v]) / 2.0
    add(both_plain, u, v, positions[u])
    add(both_plain, v, u, positions[v])
    add(both_plain, np.minimum(u, v), np.maximum(u, v), middle)
    add(plain_u & ~plain_v & ~nonmanifold, v, u, positions[v])
    add(plain_v & ~plain_u & ~nonmanifold, u, v, positions[u])
    along = feature & ~nonmanifold
    add(along & on_feature[u] & on_feature[v], u, v, positions[u])
    add(along & on_feature[u] & on_feature[v], v, u, positions[v])
    add(along & on_feature[u] & locked[v], v, u, positions[v])
    add(along & on_feature[v] & locked[u], u, v, positions[u])
    if not options:
        return []
    edge = np.concatenate([o[0] for o in options])
    keep = np.concatenate([o[1] for o in options])
    remove = np.concatenate([o[2] for o in options])
    position = np.concatenate([o[3] for o in options])
    cost = _cost(quadrics[keep] + quadrics[remove], position)
    # Each edge's cheapest option only (the first of equal ones), then by cost and vertices
    by_edge = np.lexsort((np.arange(len(edge)), cost, edge))
    best = by_edge[np.r_[True, edge[by_edge][1:] != edge[by_edge][:-1]]]
    order = best[np.lexsort((remove[best], keep[best], cost[best]))]

    corner_order = np.argsort(triangles.ravel(), kind="stable")
    corner_starts = np.searchsorted(triangles.ravel()[corner_order], np.arange(vertex_count + 1)).tolist()
    corner_faces = (corner_order // 3).tolist()
    face_list = triangles.tolist()
    marked = bytearray(vertex_count)
    done_edges = bytearray(len(edges.count))
    keep_list, remove_list, edge_list = keep.tolist(), remove.tolist(), edge.tolist()
    collapses, removed_faces = [], 0
    for index in order.tolist():
        if removed_faces >= budget:
            break
        k, r, e = keep_list[index], remove_list[index], edge_list[index]
        if marked[k] or marked[r] or done_edges[e]:
            continue
        done_edges[e] = True
        faces_k = corner_faces[corner_starts[k]:corner_starts[k + 1]]
        faces_r = corner_faces[corner_starts[r]:corner_starts[r + 1]]
        around_k = {vertex for face in faces_k for vertex in face_list[face]}
        around_r = {vertex for face in faces_r for vertex in face_list[face]}
        ring = around_k | around_r
        if any(marked[vertex] for vertex in ring):
            continue
        shared = set(faces_k) & set(faces_r)
        if len((around_k & around_r) - {k, r}) != len(shared):
            continue  # the link condition
        moved = sorted((set(faces_k) | set(faces_r)) - shared)
        corners = triangles[moved]
        points = positions[corners]
        points[(corners == k) | (corners == r)] = position[index]
        first_side, second_side = points[:, 1] - points[:, 0], points[:, 2] - points[:, 0]
        new = np.column_stack([first_side[:, 1] * second_side[:, 2] - first_side[:, 2] * second_side[:, 1],
                               first_side[:, 2] * second_side[:, 0] - first_side[:, 0] * second_side[:, 2],
                               first_side[:, 0] * second_side[:, 1] - first_side[:, 1] * second_side[:, 0]])
        length = np.sqrt(np.sum(new * new, axis=1))
        if np.any(length <= 1e-12 * np.maximum(doubled_area[moved], 1e-300)) or np.any(
                np.sum(new * normals[moved], axis=1) < settings.min_normal_dot * length):
            continue
        for vertex in ring:
            marked[vertex] = 1
        collapses.append((k, r, position[index].copy()))
        removed_faces += len(shared)
    return collapses


def _lod_job(children: list[LodMesh], parent: CellId, budget: float, settings: LodSettings) -> LodMesh:
    """One LOD cell (a job of the build's ``TilePool``): its children merged and simplified."""
    merged = merge(children, parent)
    simplify(merged, max(1, round(budget * merged.full_triangles)), settings)
    return merged


def build_lods(tiles: dict[CellId, TileMesh], settings: LodSettings = LodSettings(),
               pool: TilePool = SERIAL) -> tuple[dict[CellId, LodMesh], dict]:
    """Every LOD cell over the leaf tiles (needs their classes and reflectivity), by level then id; the cells of
    one level are independent jobs on ``pool``."""
    current = {tile: from_leaf(mesh) for tile, mesh in sorted(tiles.items())}
    lods: dict[CellId, LodMesh] = {}
    statistics = {}
    for level in LOD_LEVELS:
        groups: dict[CellId, list[LodMesh]] = {}
        for tile, mesh in current.items():
            groups.setdefault(tile.ancestor(level), []).append(mesh)
        parents = sorted(groups)
        following = dict(zip(parents, pool.map(_lod_job, [(groups[parent], parent, LOD_BUDGETS[level], settings)
                                                          for parent in parents])))
        lods.update(following)
        triangles = sum(len(merged.triangles) for merged in following.values())
        statistics[str(level)] = {"tiles": len(following), "triangles": triangles}
        current = following
    return lods, statistics
