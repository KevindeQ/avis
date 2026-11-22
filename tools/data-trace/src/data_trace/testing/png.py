import struct
import zlib

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def _chunk(kind: bytes, data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def encode_png_rgb(width: int, height: int, pixels: bytes) -> bytes:
    """
    A minimal 8-bit RGB PNG. The image data is stored without compression (deflate level 0), so the bytes don't depend
    on the zlib version.
    """
    if len(pixels) != width * height * 3:
        raise ValueError(f"An RGB image of {width} × {height} has {width * height * 3} bytes, not {len(pixels)}")
    rows = b"".join(b"\x00" + pixels[row * width * 3:(row + 1) * width * 3] for row in range(height))
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return PNG_SIGNATURE + _chunk(b"IHDR", header) + _chunk(b"IDAT", zlib.compress(rows, level=0)) + _chunk(b"IEND", b"")
