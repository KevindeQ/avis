from data_trace.pack.data_type import DataType
from data_trace.pack.field import Field
from data_trace.types.type_declaration import TypeDeclaration


def _index_fields() -> list[Field]:
    # Where the record's payload is in the stream's blob file: offset from the start of the file, size in bytes
    return [
        Field(name="offset", data_type=DataType.UNSIGNED_INT_64),
        Field(name="size", data_type=DataType.UNSIGNED_INT_32),
    ]


class CameraIndexTypeDeclaration(TypeDeclaration):
    """
    The index record of a camera image (04 §4.2): 20 bytes with the timestamp
    """

    def __init__(self):
        super().__init__(fields=_index_fields())

    @staticmethod
    def name() -> str:
        return "camera_index"


class CameraExposureIndexTypeDeclaration(TypeDeclaration):
    """
    The index record of a camera image with the optional exposure (microseconds) and gain: 28 bytes with the timestamp.
    A reader tells it from camera_index by the field count.
    """

    def __init__(self):
        super().__init__(fields=_index_fields() + [
            Field(name="exposure_us", data_type=DataType.FLOAT),
            Field(name="gain", data_type=DataType.FLOAT),
        ])

    @staticmethod
    def name() -> str:
        return "camera_index_exposure"


class LidarIndexTypeDeclaration(TypeDeclaration):
    """
    The index record of a lidar sweep (04 §4.2): 20 bytes with the timestamp
    """

    def __init__(self):
        super().__init__(fields=_index_fields())

    @staticmethod
    def name() -> str:
        return "lidar_index"
