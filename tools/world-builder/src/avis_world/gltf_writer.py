"""One tile and LOD as a binary glTF 2.0 file (04a §6.2, appendix A).

Positions are relative to the tile origin in the anchor frame's axes as glTF's y up: glTF ``(x, y, z)`` is
anchor ``(x, −z, y)``, so the writer stores ``(x, z, −y)``. One mesh, one node, one triangle primitive with
``POSITION``, ``NORMAL`` (area-weighted vertex normals), indices (``u16`` when they fit, else ``u32``) and the
four ``AVIS_face_attributes`` accessors (``class``, ``material``, ``reflectivity``, ``flags``), listed in
``extensionsUsed`` only. The bytes depend only on the mesh, so the file's xxh3 names its content.
"""

from __future__ import annotations

import json
import struct

import numpy as np

GENERATOR = "avis_world"
FLOAT, UNSIGNED_BYTE, UNSIGNED_SHORT, UNSIGNED_INT = 5126, 5121, 5123, 5125


def to_gltf_axes(points: np.ndarray) -> np.ndarray:
    return np.stack([points[:, 0], points[:, 2], -points[:, 1]], axis=1)


def from_gltf_axes(points: np.ndarray) -> np.ndarray:
    return np.stack([points[:, 0], -points[:, 2], points[:, 1]], axis=1)


def vertex_normals(positions: np.ndarray, triangles: np.ndarray) -> np.ndarray:
    a, b, c = (positions[triangles[:, i]] for i in range(3))
    faces = np.cross(b - a, c - a)  # twice the area, along the winding's normal
    normals = np.zeros_like(positions)
    for corner in range(3):
        np.add.at(normals, triangles[:, corner], faces)
    length = np.linalg.norm(normals, axis=1, keepdims=True)
    return np.where(length > 0.0, normals / np.maximum(length, 1e-300), np.array([0.0, 0.0, 1.0]))


def write_glb(vertices: np.ndarray, normals: np.ndarray, triangles: np.ndarray, classes: np.ndarray,
              reflectivity: np.ndarray, flags: np.ndarray, generator: str = GENERATOR) -> bytes:
    """``vertices`` f32 relative to the tile origin (anchor axes, z up), ``normals`` unit, per-face u8 arrays."""
    binary = bytearray()
    views: list[dict] = []
    accessors: list[dict] = []

    def add(data: bytes, accessor: dict) -> int:
        while len(binary) % 4:
            binary.append(0)
        views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data)})
        binary.extend(data)
        accessors.append({"bufferView": len(views) - 1, **accessor})
        return len(accessors) - 1

    positions = to_gltf_axes(np.asarray(vertices, dtype=np.float32)).astype("<f4")
    gltf_normals = to_gltf_axes(np.asarray(normals, dtype=np.float64)).astype("<f4")
    position = add(positions.tobytes(), {
        "componentType": FLOAT, "count": len(positions), "type": "VEC3",
        "min": [float(v) for v in positions.min(axis=0)], "max": [float(v) for v in positions.max(axis=0)]})
    normal = add(gltf_normals.tobytes(), {"componentType": FLOAT, "count": len(gltf_normals), "type": "VEC3"})
    small = len(positions) <= 0xFFFF
    indices = add(np.asarray(triangles, dtype="<u2" if small else "<u4").tobytes(), {
        "componentType": UNSIGNED_SHORT if small else UNSIGNED_INT, "count": 3 * len(triangles), "type": "SCALAR"})
    face_accessors = {
        name: add(np.asarray(values, dtype=np.uint8).tobytes(),
                  {"componentType": UNSIGNED_BYTE, "count": len(triangles), "type": "SCALAR"})
        for name, values in (("class", classes), ("material", np.zeros(len(triangles), np.uint8)),
                             ("reflectivity", reflectivity), ("flags", flags))
    }
    while len(binary) % 4:
        binary.append(0)
    document = {
        "asset": {"version": "2.0", "generator": generator},
        "extensionsUsed": ["AVIS_face_attributes"],
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0}],
        "meshes": [{"primitives": [{
            "attributes": {"POSITION": position, "NORMAL": normal}, "indices": indices, "mode": 4,
            "extensions": {"AVIS_face_attributes": face_accessors}}]}],
        "buffers": [{"byteLength": len(binary)}],
        "bufferViews": views,
        "accessors": accessors,
    }
    text = json.dumps(document, separators=(",", ":")).encode()
    text += b" " * (-len(text) % 4)
    length = 12 + 8 + len(text) + 8 + len(binary)
    return (struct.pack("<4sII", b"glTF", 2, length) + struct.pack("<I4s", len(text), b"JSON") + text
            + struct.pack("<I4s", len(binary), b"BIN\0") + bytes(binary))


def read_glb(data: bytes) -> dict:
    """Reads back what ``write_glb`` writes: vertices and normals in anchor axes, triangles, face arrays."""
    magic, version, length = struct.unpack_from("<4sII", data, 0)
    if magic != b"glTF" or version != 2 or length != len(data):
        raise ValueError("not a glTF 2.0 binary")
    json_length, json_type = struct.unpack_from("<I4s", data, 12)
    document = json.loads(data[20:20 + json_length])
    binary_offset = 20 + json_length + 8
    binary = data[binary_offset:]
    dtypes = {FLOAT: "<f4", UNSIGNED_BYTE: "u1", UNSIGNED_SHORT: "<u2", UNSIGNED_INT: "<u4"}
    widths = {"SCALAR": 1, "VEC3": 3}

    def accessor(index: int) -> np.ndarray:
        description = document["accessors"][index]
        view = document["bufferViews"][description["bufferView"]]
        values = np.frombuffer(binary, dtype=dtypes[description["componentType"]],
                               count=description["count"] * widths[description["type"]], offset=view["byteOffset"])
        return values.reshape(description["count"], -1) if description["type"] != "SCALAR" else values

    primitive = document["meshes"][0]["primitives"][0]
    faces = primitive["extensions"]["AVIS_face_attributes"]
    return {
        "document": document,
        "vertices": from_gltf_axes(accessor(primitive["attributes"]["POSITION"]).astype(np.float64)).astype(np.float32),
        "normals": from_gltf_axes(accessor(primitive["attributes"]["NORMAL"]).astype(np.float64)),
        "triangles": accessor(primitive["indices"]).astype(np.int64).reshape(-1, 3),
        **{name: accessor(faces[name]).copy() for name in ("class", "material", "reflectivity", "flags")},
    }
