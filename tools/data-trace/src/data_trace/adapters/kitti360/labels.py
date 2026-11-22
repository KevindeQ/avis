"""
KITTI-360's semantic labels (kitti360scripts/helpers/labels.py): the name, the id the point clouds use (`semantic`) and
the kittiId the 3D box files use (`semanticId`). The mapping onto Avis's class table lives in the adapter's
configuration (kitti360.yaml, 04 §3.2).
"""

from dataclasses import dataclass


@dataclass(frozen=True)
class Kitti360Label:
    name: str
    id: int
    kitti_id: int


LABELS = [
    Kitti360Label("unlabeled", 0, -1),
    Kitti360Label("ego vehicle", 1, -1),
    Kitti360Label("rectification border", 2, -1),
    Kitti360Label("out of roi", 3, -1),
    Kitti360Label("static", 4, -1),
    Kitti360Label("dynamic", 5, -1),
    Kitti360Label("ground", 6, -1),
    Kitti360Label("road", 7, 1),
    Kitti360Label("sidewalk", 8, 3),
    Kitti360Label("parking", 9, 2),
    Kitti360Label("rail track", 10, 10),
    Kitti360Label("building", 11, 11),
    Kitti360Label("wall", 12, 7),
    Kitti360Label("fence", 13, 8),
    Kitti360Label("guard rail", 14, 30),
    Kitti360Label("bridge", 15, 31),
    Kitti360Label("tunnel", 16, 32),
    Kitti360Label("pole", 17, 21),
    Kitti360Label("polegroup", 18, -1),
    Kitti360Label("traffic light", 19, 23),
    Kitti360Label("traffic sign", 20, 24),
    Kitti360Label("vegetation", 21, 5),
    Kitti360Label("terrain", 22, 4),
    Kitti360Label("sky", 23, 9),
    Kitti360Label("person", 24, 19),
    Kitti360Label("rider", 25, 20),
    Kitti360Label("car", 26, 13),
    Kitti360Label("truck", 27, 14),
    Kitti360Label("bus", 28, 34),
    Kitti360Label("caravan", 29, 16),
    Kitti360Label("trailer", 30, 15),
    Kitti360Label("train", 31, 33),
    Kitti360Label("motorcycle", 32, 17),
    Kitti360Label("bicycle", 33, 18),
    Kitti360Label("garage", 34, 12),
    Kitti360Label("gate", 35, 6),
    Kitti360Label("stop", 36, 29),
    Kitti360Label("smallpole", 37, 22),
    Kitti360Label("lamp", 38, 25),
    Kitti360Label("trash bin", 39, 26),
    Kitti360Label("vending machine", 40, 27),
    Kitti360Label("box", 41, 28),
    Kitti360Label("unknown construction", 42, 35),
    Kitti360Label("unknown vehicle", 43, 36),
    Kitti360Label("unknown object", 44, 37),
    Kitti360Label("license plate", -1, -1),
]

BY_NAME = {label.name: label for label in LABELS}
BY_ID = {label.id: label for label in LABELS if label.id >= 0}
BY_KITTI_ID = {label.kitti_id: label for label in LABELS if label.kitti_id >= 0}
