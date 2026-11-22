"""
The sequence pack's manifest (manifest.yaml, docs/design/04-scenario-and-dataset.md §4.7): what the recording is, which
products it provides, and every file with its xxh3 hash. The content hash is the xxh3 of the sorted file hashes, so it
names the pack's content whatever its files are called.
"""

from collections.abc import Iterable
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

import xxhash
import yaml

from data_trace.exceptions import PackFormatError

MANIFEST_FILE_NAME = "manifest.yaml"
MANIFEST_VERSION = 2
PRODUCTS = ("poses", "fused_points", "labels", "boxes", "label_taxonomy")
SPLITS = ("train", "test", "none")
HASH_CHUNK_SIZE = 1 << 20


def file_hash(path: Path) -> str:
    """
    The xxh3 (64-bit) hash of a file as 16 lowercase hexadecimal digits
    """
    hasher = xxhash.xxh3_64()
    with open(path, "rb") as file:
        while chunk := file.read(HASH_CHUNK_SIZE):
            hasher.update(chunk)
    return hasher.hexdigest()


def content_hash(file_hashes: Iterable[str]) -> str:
    """
    The xxh3 of the file hashes, sorted and concatenated as 16-digit lowercase hexadecimal ASCII strings
    """
    return xxhash.xxh3_64_hexdigest("".join(sorted(file_hashes)).encode("ascii"))


@dataclass
class Product:
    """
    A provided product (04b §2.2): where it came from and what to be careful about
    """
    source: str
    caveats: list[str] = field(default_factory=list)

    def to_document(self) -> dict[str, Any]:
        return {"source": self.source, "caveats": list(self.caveats)}


@dataclass
class SequenceMetadata:
    """
    What the adapter knows about the recording; the writer adds the time base, frames, streams and hashes
    """
    dataset: str
    sequence: str
    source_version: str
    adapter_name: str
    adapter_version: str
    epoch: float
    geo_frame: dict[str, Any]
    split: str
    products: dict[str, Product] = field(default_factory=dict)

    def validate(self):
        if self.split not in SPLITS:
            raise PackFormatError(f"Split \"{self.split}\" isn't one of {list(SPLITS)}")
        unknown = [product for product in self.products if product not in PRODUCTS]
        if unknown:
            raise PackFormatError(f"Unknown products {unknown}; known products: {list(PRODUCTS)}")
        if "kind" not in self.geo_frame:
            raise PackFormatError("The geo frame needs a kind")


def manifest_file_hashes(manifest: dict[str, Any]) -> dict[str, str]:
    """
    Every file the manifest names, with the hash it records
    """
    hashes: dict[str, str] = {}
    for name, stream in manifest.get("streams", {}).items():
        hashes[stream["file"]] = stream["xxh3"]
        if "blob" in stream:
            hashes[stream["blob"]] = stream["blob_xxh3"]
    for key in ("boxes", "rig", "pointcloud"):
        if key in manifest:
            hashes[manifest[key]["file"]] = manifest[key]["xxh3"]
    return hashes


def dump_manifest(manifest: dict[str, Any]) -> str:
    # Mappings and lists of scalars in flow style, like the design's example; keys in the order they were added
    return yaml.safe_dump(manifest, sort_keys=False, default_flow_style=None, width=200, allow_unicode=True)


def load_manifest(directory: Path) -> dict[str, Any]:
    path = directory / MANIFEST_FILE_NAME
    with open(path, encoding="utf-8") as file:
        manifest = yaml.safe_load(file)
    if not isinstance(manifest, dict) or manifest.get("avis_pack") != MANIFEST_VERSION:
        raise PackFormatError(f"\"{path}\" isn't a sequence pack manifest of version {MANIFEST_VERSION}")
    return manifest


def verify_sequence_pack(directory: Path) -> list[str]:
    """
    Checks every file's hash and the content hash against the manifest; returns the problems found (none when the pack
    is intact)
    """
    manifest = load_manifest(directory)
    problems = []
    hashes = manifest_file_hashes(manifest)
    for file_name, expected in sorted(hashes.items()):
        path = directory / file_name
        if not path.is_file():
            problems.append(f"{file_name}: missing")
        elif (actual := file_hash(path)) != expected:
            problems.append(f"{file_name}: xxh3 {actual}, the manifest says {expected}")
    if "pointcloud" in manifest and not problems:
        # The tile index carries each tile's hash, so the index's own hash covers the tiles
        from data_trace.formats.format_point_tiles import verify_point_tiles
        problems += verify_point_tiles(directory / manifest["pointcloud"]["file"])
    if content_hash(hashes.values()) != manifest.get("content_hash"):
        problems.append(f"content_hash: {content_hash(hashes.values())}, the manifest says {manifest.get('content_hash')}")
    return problems
