from data_trace.pack.data_type import DataType
from data_trace.pack.field import Field
from data_trace.types.type_declaration import TypeDeclaration


class FrameTypeDeclaration(TypeDeclaration):
    """
    One record per frame of the reference timeline (frames.avs, 04 §4.2a): the frame's reference timestamp and whether
    the provided poses cover it. The record's index in the stream is the frame index counted from the manifest's
    frames.first.
    """

    def __init__(self):
        super().__init__(fields=[
            Field(name="has_pose", data_type=DataType.UNSIGNED_INT_8),
        ])

    @staticmethod
    def name() -> str:
        return "frame"
