#!/usr/bin/env python3
"""Generate simple, replaceable PNG placeholders for the game template."""

import binascii
import struct
import zlib
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
BACKGROUND = (12, 22, 48, 255)
CYAN = (28, 190, 220, 255)
ORANGE = (255, 143, 45, 255)


def png_chunk(kind: bytes, data: bytes) -> bytes:
    checksum = binascii.crc32(kind + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", checksum)


def write_png(path: Path, width: int, height: int, pixels: list[list[tuple[int, ...]]]) -> None:
    rows = b"".join(b"\0" + bytes(channel for pixel in row for channel in pixel) for row in pixels)
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    content = (
        b"\x89PNG\r\n\x1a\n"
        + png_chunk(b"IHDR", header)
        + png_chunk(b"IDAT", zlib.compress(rows, 9))
        + png_chunk(b"IEND", b"")
    )
    path.write_bytes(content)


def make_image(width: int, height: int, icon: bool) -> list[list[tuple[int, ...]]]:
    pixels = []
    for y in range(height):
        row = []
        for x in range(width):
            color = BACKGROUND
            if icon:
                if 9 <= x < 39 and 9 <= y < 39:
                    color = CYAN
                if 16 <= x < 32 and 16 <= y < 32:
                    color = BACKGROUND
                if 21 <= x < 27 and 12 <= y < 36:
                    color = ORANGE
                if 21 <= x < 34 and 12 <= y < 18:
                    color = ORANGE
                if 21 <= x < 31 and 22 <= y < 28:
                    color = ORANGE
            else:
                if 0 <= y < 12:
                    color = CYAN
                elif 12 <= y < 16:
                    color = ORANGE
                if width // 8 <= x < width // 8 + 4 and 40 <= y < height - 20:
                    color = CYAN
                if width // 8 + 4 <= x < width // 8 + 44 and 40 <= y < 48:
                    color = CYAN
                if width // 8 + 4 <= x < width // 8 + 34 and 60 <= y < 68:
                    color = CYAN
            row.append(color)
        pixels.append(row)
    return pixels


def main() -> None:
    write_png(ROOT / "template" / "icon.png", 48, 48, make_image(48, 48, True))
    write_png(ROOT / "template" / "banner.png", 256, 128, make_image(256, 128, False))
    print("Placeholders icon.png et banner.png générés dans template/.")


if __name__ == "__main__":
    main()
