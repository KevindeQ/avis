from data_trace.pack.data_type import DataType
from data_trace.pack.field import Field
from data_trace.types.type_declaration import TypeDeclaration

# Row-major 3 × 4 transform, vehicle → source frame: transform_<row><column>
TRANSFORM_FIELDS = [f"transform_{row}{column}" for row in range(3) for column in range(4)]
# Standard deviations: position in metres, then attitude in radians
SIGMA_FIELDS = ["sigma_x", "sigma_y", "sigma_z", "sigma_roll", "sigma_pitch", "sigma_yaw"]


class PoseTypeDeclaration(TypeDeclaration):
    """
    A provided pose (04 §4.2): the vehicle → source frame transform as 12 f64 (row-major 3 × 4), a quality code and
    six standard deviations (f32), so later stages can down-weight bad segments. 129 bytes with the timestamp.
    """

    def __init__(self):
        super().__init__(fields=(
            [Field(name=name, data_type=DataType.DOUBLE) for name in TRANSFORM_FIELDS]
            + [Field(name="quality", data_type=DataType.UNSIGNED_INT_8)]
            + [Field(name=name, data_type=DataType.FLOAT) for name in SIGMA_FIELDS]))

    @staticmethod
    def name() -> str:
        return "pose"
