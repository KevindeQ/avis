"""Canonical recordings for the plan step's tests: a manifest and a rig, no stream data (the plan reads none).

``write_recording`` describes a KITTI-360-like recording by default (04 §4.7, §4.8): a Velodyne with
intensity, OXTS, the four products; each argument takes something away or adds it.
"""

from __future__ import annotations

from pathlib import Path

import yaml

ALL_PRODUCTS = ("poses", "boxes", "fused_points", "labels")


def write_recording(directory: Path, *, products=ALL_PRODUCTS, lidar_channels=("intensity",), lidar=True,
                    spinning=True, intensity_model=True, ins=True, cameras=(), adapter="kitti360") -> Path:
    directory.mkdir(parents=True, exist_ok=True)
    streams, sensors = {}, {}
    if "poses" in products:
        streams["poses"] = {"file": "poses.avs", "records": 10, "rate_hz": 10.0, "xxh3": "0" * 16}
    if lidar:
        streams["velodyne"] = {"file": "velodyne.avs", "blob": "velodyne.avd", "records": 10, "rate_hz": 10.0,
                               "channels": list(lidar_channels), "xxh3": "0" * 16, "blob_xxh3": "0" * 16}
        properties = {"beams": 64 if spinning else 1}
        if spinning:
            properties["rate_hz"] = 10.0
        if intensity_model:
            properties["intensity_model"] = "reflectance in [0, 1]"
        sensors["velodyne"] = _sensor("lidar", "velodyne", model="hdl64e", properties=properties)
    sensors["sick"] = _sensor("lidar", None, model="lms200", properties={"beams": 1})
    if ins:
        streams["ins"] = {"file": "ins.avs", "records": 100, "rate_hz": 100.0, "xxh3": "0" * 16}
        sensors["oxts"] = _sensor("ins", "ins")
    for camera in cameras:
        streams[camera] = {"file": f"{camera}.avs", "blob": f"{camera}.avd", "records": 10, "rate_hz": 10.0,
                           "xxh3": "0" * 16, "blob_xxh3": "0" * 16}
        sensors[camera] = _sensor("camera", camera, model="pinhole")

    manifest = {
        "avis_pack": 2, "dataset": "kitti360", "sequence": "2013_05_28_drive_0000_sync", "source_version": "1",
        "packer_version": "0.2.0", "adapter": {"name": adapter, "version": "0.1.0"}, "time_base_ns": 0, "epoch": 2013.4,
        "geo_frame": {"kind": "local_enu", "origin": {"latitude_deg": 48.9843445, "longitude_deg": 8.4295857, "height_m": 0.0}},
        "frames": {"first": 0, "last": 9}, "split": "train",
        "products": {name: {"source": f"source/{name}", "caveats": [f"a caveat of {name}"]} for name in products},
        "rig": {"file": "rig.yaml", "sensors": len(sensors), "xxh3": "0" * 16},
        "streams": streams,
    }
    if "boxes" in products:
        manifest["boxes"] = {"file": "boxes.avb", "objects": 2, "frames": 10, "xxh3": "0" * 16}
    if "fused_points" in products:
        manifest["pointcloud"] = {"file": "pointcloud/tiles.avt", "tiles": 1, "points": 100, "xxh3": "0" * 16}
    rig = {"avis_rig": 1, "vehicle": {"origin": "rear-axle centre on the ground"}, "sensors": sensors}
    (directory / "manifest.yaml").write_text(yaml.safe_dump(manifest, sort_keys=False), encoding="utf-8")
    (directory / "rig.yaml").write_text(yaml.safe_dump(rig, sort_keys=False), encoding="utf-8")
    return directory


def _sensor(kind: str, stream: str | None, model: str | None = None, properties: dict | None = None) -> dict:
    entry = {"kind": kind}
    if stream is not None:
        entry["stream"] = stream
    if model is not None:
        entry["model"] = model
    entry["extrinsics"] = {"translation": [0.0, 0.0, 1.0], "rotation": [1.0, 0.0, 0.0, 0.0]}
    entry["time_source"] = "host"
    entry["latency_s"] = 0.0
    if properties:
        entry["properties"] = properties
    return entry
