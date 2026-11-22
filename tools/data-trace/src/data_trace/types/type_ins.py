from data_trace.pack.data_type import DataType
from data_trace.pack.field import Field
from data_trace.types.type_declaration import TypeDeclaration

# The 30 OXTS fields in their file order, with the names the oxts reader gives them: 25 f64, then 5 i32
INS_DOUBLE_FIELDS = [
    "lat", "lon", "alt",
    "roll", "pitch", "yaw",
    "velocity_north", "velocity_east", "velocity_forward", "velocity_left", "velocity_up",
    "acceleration_x", "acceleration_y", "acceleration_z",
    "acceleration_forward", "acceleration_left", "acceleration_up",
    "angular_rate_x", "angular_rate_y", "angular_rate_z",
    "angular_rate_forward", "angular_rate_left", "angular_rate_up",
    "accuracy_position", "accuracy_velocity",
]
INS_INTEGER_FIELDS = ["navigation_status", "number_of_satellites", "position_mode", "velocity_mode", "orientation_mode"]


class InsTypeDeclaration(TypeDeclaration):
    """
    An INS record (04 §4.2): the 30 OXTS fields, 25 as f64 and 5 as i32; 228 bytes with the timestamp
    """

    def __init__(self):
        super().__init__(fields=(
            [Field(name=name, data_type=DataType.DOUBLE) for name in INS_DOUBLE_FIELDS]
            + [Field(name=name, data_type=DataType.INT_32) for name in INS_INTEGER_FIELDS]))

    @staticmethod
    def name() -> str:
        return "ins"
