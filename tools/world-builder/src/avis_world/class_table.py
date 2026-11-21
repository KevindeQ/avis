"""Avis's class table (04a §5), read from ``data/world/class_table.yaml``.

The YAML is the single source: the C++ table is generated from it (task 16.3), and the world builder
reads it here, so the class ids a pack carries can't drift between the two sides.
"""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

import yaml

GROUPS = (
    "driving_surface",
    "other_ground",
    "structure",
    "street_furniture",
    "vegetation",
    "movable",
    "fallback",
)

_REQUIRED_KEYS = (
    "id",
    "name",
    "group",
    "ground",
    "drivable",
    "movable",
    "default_friction",
    "default_rolling_resistance",
    "default_reflectivity",
)


class ClassTableError(ValueError):
    pass


@dataclass(frozen=True)
class ClassInfo:
    id: int
    name: str
    group: str
    ground: bool
    drivable: bool
    movable: bool
    default_friction: float | None
    default_rolling_resistance: float | None
    default_reflectivity: float


class ClassTable:
    def __init__(self, version: int, slope_limit_deg: float, classes: list[ClassInfo]):
        self.version = version
        self.slope_limit_deg = slope_limit_deg
        self._by_id: dict[int, ClassInfo] = {}
        self._by_name: dict[str, ClassInfo] = {}
        for info in classes:
            if info.id in self._by_id:
                raise ClassTableError(f"class id {info.id} is used twice")
            if info.name in self._by_name:
                raise ClassTableError(f"class name {info.name!r} is used twice")
            self._by_id[info.id] = info
            self._by_name[info.name] = info

    @property
    def classes(self) -> list[ClassInfo]:
        """Every class, by id."""
        return [self._by_id[class_id] for class_id in sorted(self._by_id)]

    def find(self, class_id: int) -> ClassInfo | None:
        return self._by_id.get(class_id)

    def find_name(self, name: str) -> ClassInfo | None:
        return self._by_name.get(name)

    def get(self, key: int | str) -> ClassInfo:
        info = self.find_name(key) if isinstance(key, str) else self.find(key)
        if info is None:
            raise KeyError(f"no class {key!r} in class table version {self.version}")
        return info

    def id_of(self, name: str) -> int:
        return self.get(name).id

    def is_ground(self, class_id: int) -> bool:
        return self.get(class_id).ground

    def is_drivable(self, class_id: int) -> bool:
        return self.get(class_id).drivable

    def is_obstacle(self, class_id: int, face_slope_deg: float) -> bool:
        """Everything that isn't ground is an obstacle; ground steeper than the slope limit too (04a §5).

        ``unknown`` faces are decided from geometry before this is asked (04b §8.2).
        """
        return not (self.is_ground(class_id) and face_slope_deg <= self.slope_limit_deg)


def default_class_table_path() -> Path:
    """``data/world/class_table.yaml`` in the repository this package is checked out in."""
    for directory in Path(__file__).resolve().parents:
        candidate = directory / "data" / "world" / "class_table.yaml"
        if candidate.is_file():
            return candidate
    raise FileNotFoundError("could not find data/world/class_table.yaml above the avis_world package")


def load_class_table(path: Path | None = None) -> ClassTable:
    path = path or default_class_table_path()
    with open(path, encoding="utf-8") as file:
        document = yaml.safe_load(file)
    return parse_class_table(document, source=str(path))


def parse_class_table(document, source: str = "<class table>") -> ClassTable:
    if not isinstance(document, dict):
        raise ClassTableError(f"{source}: expected a mapping at the top level")
    try:
        version = document["version"]
        slope_limit_deg = float(document["slope_limit_deg"])
        entries = document["classes"]
    except KeyError as missing:
        raise ClassTableError(f"{source}: missing key {missing}") from None
    if not isinstance(version, int) or version < 1:
        raise ClassTableError(f"{source}: version must be a positive integer")
    if not 0.0 < slope_limit_deg < 90.0:
        raise ClassTableError(f"{source}: slope_limit_deg must be in (0, 90)")

    classes = []
    for index, entry in enumerate(entries):
        where = f"{source}: classes[{index}]"
        missing = [key for key in _REQUIRED_KEYS if key not in entry]
        if missing:
            raise ClassTableError(f"{where}: missing {', '.join(missing)}")
        unknown = sorted(set(entry) - set(_REQUIRED_KEYS))
        if unknown:
            raise ClassTableError(f"{where}: unknown keys {', '.join(unknown)}")
        info = ClassInfo(
            id=entry["id"],
            name=entry["name"],
            group=entry["group"],
            ground=entry["ground"],
            drivable=entry["drivable"],
            movable=entry["movable"],
            default_friction=_optional_float(entry["default_friction"]),
            default_rolling_resistance=_optional_float(entry["default_rolling_resistance"]),
            default_reflectivity=float(entry["default_reflectivity"]),
        )
        _check_class(info, where)
        classes.append(info)
    return ClassTable(version, slope_limit_deg, classes)


def _optional_float(value) -> float | None:
    return None if value is None else float(value)


def _check_class(info: ClassInfo, where: str) -> None:
    if not isinstance(info.id, int) or not 0 <= info.id <= 255:
        raise ClassTableError(f"{where}: id must be a u8")
    if not isinstance(info.name, str) or not info.name.replace("_", "").isalnum() or info.name.lower() != info.name:
        raise ClassTableError(f"{where}: name must be snake_case")
    if info.group not in GROUPS:
        raise ClassTableError(f"{where}: unknown group {info.group!r}")
    for flag in ("ground", "drivable", "movable"):
        if not isinstance(getattr(info, flag), bool):
            raise ClassTableError(f"{where}: {flag} must be true or false")
    if info.drivable and not info.ground:
        raise ClassTableError(f"{where}: a drivable class must be ground")
    if info.movable and (info.ground or info.group != "movable"):
        raise ClassTableError(f"{where}: a movable class is in the movable group and isn't ground")
    if info.ground and (info.default_friction is None or info.default_rolling_resistance is None):
        raise ClassTableError(f"{where}: a ground class needs a default friction and rolling resistance")
    if not 0.0 <= info.default_reflectivity <= 1.0:
        raise ClassTableError(f"{where}: default_reflectivity must be in [0, 1]")
