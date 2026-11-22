"""
Writes a sequence pack (docs/design/04-scenario-and-dataset.md §4): one directory per recording with its streams, blob
files, boxes and manifest. Writing is idempotent: each file is written next to its destination first and only replaces
it when its hash differs, so packing the same recording twice rewrites nothing and leaves file times alone.
"""

from collections.abc import Iterable, Mapping, Sequence
from dataclasses import dataclass
import logging
import os
from pathlib import Path
from typing import Any

from data_trace.canonical.rig import RIG_FILE_NAME, Rig, dump_rig
from data_trace.formats.format_point_tiles import (
    POINT_TILE_INDEX_NAME, PointTile, PointTileEntry, write_point_tile, write_point_tile_index)
from data_trace.canonical.manifest import (
    MANIFEST_FILE_NAME, MANIFEST_VERSION, SequenceMetadata, content_hash, dump_manifest, file_hash,
    manifest_file_hashes)
from data_trace.exceptions import ConfigurationError, PackFormatError
from data_trace.formats.format_boxes import BoxFile, write_box_file
from data_trace.formats.format_pack import (
    DEFAULT_PAGE_SIZE, BlobWriter, LidarChannel, LidarSweep, StreamContent, channel_names, validate_timestamps,
    write_pack_file)
from data_trace.pack.timestamps import TIMESTAMP_PROPERTY
from data_trace.types.type_blob_index import (
    CameraExposureIndexTypeDeclaration, CameraIndexTypeDeclaration, LidarIndexTypeDeclaration)
from data_trace.types.type_declaration import TypeDeclaration
from data_trace.types.type_frame import FrameTypeDeclaration

logger = logging.getLogger()

PACKER_VERSION = "0.2.0"
PARTIAL_SUFFIX = ".partial"
FRAMES_STREAM = "frames"


@dataclass(frozen=True)
class CameraImage:
    timestamp_ns: int
    data: bytes  # the source's encoded bytes, unchanged
    exposure_us: float | None = None
    gain: float | None = None


class SequencePackWriter:
    """
    Writes the files of one sequence pack into `directory`, then the manifest with `finish`. `results` says for each
    file whether it was "written" or "unchanged".
    """

    def __init__(self, directory: Path, page_size: int = DEFAULT_PAGE_SIZE):
        self._directory = directory
        self._page_size = page_size
        self._streams: dict[str, dict[str, Any]] = {}
        self._boxes: dict[str, Any] | None = None
        self._frames: dict[str, Any] | None = None
        self._rig: dict[str, Any] | None = None
        self._pointcloud: dict[str, Any] | None = None
        self._first_timestamps: dict[str, int] = {}
        self.results: dict[str, str] = {}

    @property
    def directory(self) -> Path:
        return self._directory

    def write_frames(self, timestamps: Sequence[int], has_pose: Sequence[bool], first_frame: int = 0,
                     rate_hz: float | None = None, source: str | None = None):
        """
        The reference timeline (04 §4.2a): one record per frame index from first_frame on; `source` names the stream
        whose timestamps it took when that isn't the reference camera
        """
        if len(timestamps) != len(has_pose):
            raise ConfigurationError("Every frame needs a timestamp and a has_pose flag")
        if not timestamps:
            raise ConfigurationError("The reference timeline needs at least one frame")
        records = [{TIMESTAMP_PROPERTY: timestamp, "has_pose": int(bool(pose))} for timestamp, pose in zip(timestamps, has_pose)]
        self.write_stream(name=FRAMES_STREAM, type_declaration=FrameTypeDeclaration(), records=records, rate_hz=rate_hz)
        self._frames = {"first": first_frame, "last": first_frame + len(timestamps) - 1}
        if source is not None:
            self._frames["source"] = source

    def write_stream(self, name: str, type_declaration: TypeDeclaration, records: Sequence[Mapping[str, Any]],
                     rate_hz: float | None = None):
        """
        A stream of fixed-size records in its own pack file, <name>.avs
        """
        self._check_new_stream(name)
        file_name = f"{name}.avs"
        partial = self._partial(file_name)
        write_pack_file(path=partial, streams=[StreamContent(name=name, type_declaration=type_declaration, records=records)],
                        page_size=self._page_size)
        entry: dict[str, Any] = {"file": file_name, "records": len(records)}
        self._add_rate(entry, rate_hz)
        entry["xxh3"] = self._commit(partial, file_name)
        self._streams[name] = entry
        if records:
            self._first_timestamps[name] = records[0][TIMESTAMP_PROPERTY]

    def write_camera_stream(self, name: str, images: Iterable[CameraImage], rate_hz: float | None = None):
        """
        Camera images in <name>.avd with their index stream in <name>.avs. Either every image has exposure and gain or
        none has.
        """
        index_records: list[dict[str, Any]] = []
        with_exposure: bool | None = None

        def payloads():
            nonlocal with_exposure
            for image in images:
                has_exposure = image.exposure_us is not None and image.gain is not None
                if (image.exposure_us is None) != (image.gain is None):
                    raise ConfigurationError(f"Camera \"{name}\": an image has only one of exposure and gain")
                if with_exposure is None:
                    with_exposure = has_exposure
                elif with_exposure != has_exposure:
                    raise ConfigurationError(f"Camera \"{name}\": either every image has exposure and gain or none has")
                record: dict[str, Any] = {TIMESTAMP_PROPERTY: image.timestamp_ns}
                if has_exposure:
                    record["exposure_us"] = image.exposure_us
                    record["gain"] = image.gain
                index_records.append(record)
                yield image.data

        self._write_blob_stream(
            name=name, payloads=payloads(), index_records=index_records, rate_hz=rate_hz,
            type_declaration=lambda: CameraExposureIndexTypeDeclaration() if with_exposure else CameraIndexTypeDeclaration())

    def write_lidar_stream(self, name: str, sweeps: Iterable[tuple[int, LidarSweep]], rate_hz: float | None = None):
        """
        Lidar sweeps in <name>.avd with their index stream in <name>.avs. Every sweep of a stream has the same channels;
        the manifest lists them.
        """
        index_records: list[dict[str, Any]] = []
        channels: LidarChannel | None = None

        def payloads():
            nonlocal channels
            for timestamp_ns, sweep in sweeps:
                if channels is None:
                    channels = sweep.channels
                elif sweep.channels != channels:
                    raise ConfigurationError(
                        f"Lidar \"{name}\": a sweep has channels {channel_names(sweep.channels)}, the stream {channel_names(channels)}")
                index_records.append({TIMESTAMP_PROPERTY: timestamp_ns})
                yield sweep.encode()

        self._write_blob_stream(
            name=name, payloads=payloads(), index_records=index_records, rate_hz=rate_hz,
            type_declaration=LidarIndexTypeDeclaration,
            extra=lambda: {"channels": channel_names(channels or LidarChannel(0))})

    def write_rig(self, rig: Rig):
        if self._rig is not None:
            raise ConfigurationError("The pack already has a rig")
        partial = self._partial(RIG_FILE_NAME)
        with open(partial, "w", encoding="utf-8", newline="\n") as file:
            file.write(dump_rig(rig))
        self._rig = {"file": RIG_FILE_NAME, "sensors": len(rig.sensors), "xxh3": self._commit(partial, RIG_FILE_NAME)}

    def write_point_tiles(self, tiles: Iterable[PointTile], directory_name: str = "pointcloud"):
        """
        Provided fused points as tiles (04 §4.6) in <directory_name>/, with their index tiles.avt
        """
        if self._pointcloud is not None:
            raise ConfigurationError("The pack already has a point cloud")
        directory = self._directory / directory_name
        directory.mkdir(parents=True, exist_ok=True)
        entries = []
        for tile in tiles:
            file_name = f"{directory_name}/{tile.file_name}"
            partial = self._partial(file_name)
            write_point_tile(partial, tile)
            entries.append(PointTileEntry.of(tile, file_hash=self._commit(partial, file_name)))
        index_name = f"{directory_name}/{POINT_TILE_INDEX_NAME}"
        partial = self._partial(index_name)
        write_point_tile_index(partial, entries)
        self._pointcloud = {
            "file": index_name, "tiles": len(entries), "points": sum(entry.point_count for entry in entries),
            "xxh3": self._commit(partial, index_name)}

    def write_boxes(self, boxes: BoxFile, file_name: str = "boxes.avb"):
        if self._boxes is not None:
            raise ConfigurationError("The pack already has boxes")
        partial = self._partial(file_name)
        write_box_file(partial, boxes)
        self._boxes = {
            "file": file_name, "objects": len(boxes.objects), "frames": len(boxes.frames),
            "xxh3": self._commit(partial, file_name)}

    def finish(self, metadata: SequenceMetadata) -> dict[str, Any]:
        """
        Writes manifest.yaml and returns it. The time base is the reference timestamp of the first frame, or the earliest
        first timestamp of any stream for sources without frames.
        """
        metadata.validate()
        if not self._streams:
            raise PackFormatError("A sequence pack needs at least one stream")
        if "boxes" in metadata.products and self._boxes is None:
            raise PackFormatError("The products list boxes, but the pack has none")
        if "poses" in metadata.products and "poses" not in self._streams:
            raise PackFormatError("The products list poses, but the pack has no poses stream")
        if "fused_points" in metadata.products and self._pointcloud is None:
            raise PackFormatError("The products list fused points, but the pack has no point cloud")

        if FRAMES_STREAM in self._first_timestamps:
            time_base_ns = self._first_timestamps[FRAMES_STREAM]
        elif self._first_timestamps:
            time_base_ns = min(self._first_timestamps.values())
        else:
            raise PackFormatError("Every stream of the pack is empty")

        manifest: dict[str, Any] = {
            "avis_pack": MANIFEST_VERSION,
            "dataset": metadata.dataset,
            "sequence": metadata.sequence,
            "source_version": metadata.source_version,
            "packer_version": PACKER_VERSION,
            "adapter": {"name": metadata.adapter_name, "version": metadata.adapter_version},
            "time_base_ns": time_base_ns,
            "epoch": metadata.epoch,
            "geo_frame": metadata.geo_frame,
        }
        if self._frames is not None:
            manifest["frames"] = dict(self._frames)
        manifest["split"] = metadata.split
        manifest["products"] = {name: product.to_document() for name, product in metadata.products.items()}
        if self._rig is not None:
            manifest["rig"] = dict(self._rig)
        manifest["streams"] = {name: dict(entry) for name, entry in self._streams.items()}
        if self._boxes is not None:
            manifest["boxes"] = dict(self._boxes)
        if self._pointcloud is not None:
            manifest["pointcloud"] = dict(self._pointcloud)
        manifest["content_hash"] = content_hash(manifest_file_hashes(manifest).values())

        partial = self._partial(MANIFEST_FILE_NAME)
        with open(partial, "w", encoding="utf-8", newline="\n") as file:
            file.write(dump_manifest(manifest))
        self._commit(partial, MANIFEST_FILE_NAME)

        written = sorted(name for name, result in self.results.items() if result == "written")
        logger.info(f"Sequence pack \"{self._directory.name}\": {len(written)} of {len(self.results)} files written")
        return manifest

    def _write_blob_stream(self, name: str, payloads: Iterable[bytes], index_records: list[dict[str, Any]],
                           rate_hz: float | None, type_declaration, extra=None):
        self._check_new_stream(name)
        index_name, blob_name = f"{name}.avs", f"{name}.avd"
        blob_partial = self._partial(blob_name)
        try:
            with BlobWriter(blob_partial) as blob:
                for payload in payloads:
                    offset, size = blob.append(payload)
                    index_records[-1]["offset"] = offset
                    index_records[-1]["size"] = size
            validate_timestamps(stream_name=name, timestamps=[record[TIMESTAMP_PROPERTY] for record in index_records])

            index_partial = self._partial(index_name)
            write_pack_file(
                path=index_partial,
                streams=[StreamContent(name=name, type_declaration=type_declaration(), records=index_records)],
                page_size=self._page_size)
        except BaseException:
            blob_partial.unlink(missing_ok=True)
            self._partial(index_name).unlink(missing_ok=True)
            raise

        entry: dict[str, Any] = {"file": index_name, "blob": blob_name, "records": len(index_records)}
        self._add_rate(entry, rate_hz)
        if extra is not None:
            entry.update(extra())
        entry["xxh3"] = self._commit(index_partial, index_name)
        entry["blob_xxh3"] = self._commit(blob_partial, blob_name)
        self._streams[name] = entry
        if index_records:
            self._first_timestamps[name] = index_records[0][TIMESTAMP_PROPERTY]

    def _check_new_stream(self, name: str):
        if not name or any(character in name for character in "/\\.:"):
            raise ConfigurationError(f"\"{name}\" isn't a valid stream name")
        if name in self._streams:
            raise ConfigurationError(f"The pack already has a stream \"{name}\"")

    @staticmethod
    def _add_rate(entry: dict[str, Any], rate_hz: float | None):
        if rate_hz is not None:
            entry["rate_hz"] = float(rate_hz)

    def _partial(self, file_name: str) -> Path:
        self._directory.mkdir(parents=True, exist_ok=True)
        return self._directory / (file_name + PARTIAL_SUFFIX)

    def _commit(self, partial: Path, file_name: str) -> str:
        """
        Moves the partial file into place unless the existing file has the same hash; returns the hash
        """
        destination = self._directory / file_name
        new_hash = file_hash(partial)
        if destination.is_file() and file_hash(destination) == new_hash:
            partial.unlink()
            self.results[file_name] = "unchanged"
        else:
            os.replace(partial, destination)
            self.results[file_name] = "written"
        return new_hash
