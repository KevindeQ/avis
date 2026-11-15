from data_trace.pack.data_type import DataType
from data_trace.pack.field import Field
from data_trace.types.type_declaration import TypeDeclaration


class GpsTypeDeclaration(TypeDeclaration):
    def __init__(self):
        # Double precision: as float32, latitude/longitude around 49 degrees only resolve to ~4e-6 degrees
        # (~0.4 m). Double resolves to ~7e-15 degrees (well below a micrometre), beyond the source data's
        # own precision.
        super().__init__(fields=[
            Field(name="x", data_type=DataType.DOUBLE),
            Field(name="y", data_type=DataType.DOUBLE),
            Field(name="z", data_type=DataType.DOUBLE)
        ])

    @staticmethod
    def name() -> str:
        return "gps"
