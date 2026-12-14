import io
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

from PIL import Image, ImageDraw, ImageFont

TOOLS_DIR = Path(__file__).resolve().parents[1] / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import swf2f3d
import swf_fonts


class _BitWriter:
    def __init__(self) -> None:
        self.bits: list[int] = []

    def write(self, value: int, count: int) -> None:
        for shift in range(count - 1, -1, -1):
            self.bits.append((value >> shift) & 1)

    def write_signed(self, value: int, count: int) -> None:
        if value < 0:
            value += 1 << count
        self.write(value, count)

    def to_bytes(self) -> bytes:
        while len(self.bits) % 8:
            self.bits.append(0)
        out = bytearray()
        for i in range(0, len(self.bits), 8):
            byte = 0
            for b in self.bits[i : i + 8]:
                byte = (byte << 1) | b
            out.append(byte)
        return bytes(out)


def _min_signed_bits(values: list[int]) -> int:
    bits = 2
    for v in values:
        while not (-(1 << (bits - 1)) <= v < (1 << (bits - 1))):
            bits += 1
    return bits


def _make_rect_glyph_shape(x0: int, y0: int, x1: int, y1: int) -> bytes:
    """Build a SWF glyph SHAPE for a simple closed rectangle."""
    w = _BitWriter()
    w.write(1, 4)  # NumFillBits
    w.write(0, 4)  # NumLineBits

    # StyleChangeRecord: MoveTo + FillStyle1=1
    w.write(0, 1)  # TypeFlag = 0
    w.write(0x05, 5)  # StateFillStyle1 (0x04) | StateMoveTo (0x01)
    mbits = _min_signed_bits([x0, y0])
    w.write(mbits, 5)
    w.write_signed(x0, mbits)
    w.write_signed(y0, mbits)
    w.write(1, 1)  # FillStyle1 = 1

    edges = [(x1 - x0, 0), (0, y1 - y0), (x0 - x1, 0), (0, y0 - y1)]
    for dx, dy in edges:
        w.write(1, 1)  # TypeFlag = 1 (edge)
        w.write(1, 1)  # StraightFlag = 1
        nbits = max(2, _min_signed_bits([dx, dy]))
        w.write(nbits - 2, 4)
        w.write(1, 1)  # GeneralLineFlag = 1
        w.write_signed(dx, nbits)
        w.write_signed(dy, nbits)

    w.write(0, 1)  # EndShapeRecord
    w.write(0, 5)
    return w.to_bytes()


def _make_define_font3_tag(
    font_id: int,
    name: str,
    glyphs: list[tuple[int, bytes, int]],
    ascent: int = 16000,
    descent: int = 4000,
    leading: int = 0,
) -> bytes:
    name_bytes = name.encode("utf-8") + b"\0"
    flags = 0x80 | 0x08 | 0x04  # HasLayout | WideOffsets | WideCodes
    header = struct.pack("<HBBB", font_id, flags, 0, len(name_bytes)) + name_bytes
    num_glyphs = len(glyphs)
    header += struct.pack("<H", num_glyphs)

    table_header_size = (num_glyphs + 1) * 4
    cur_off = table_header_size
    offsets = []
    shapes_blob = bytearray()
    for _, shape_bytes, _ in glyphs:
        offsets.append(cur_off)
        shapes_blob.extend(shape_bytes)
        cur_off += len(shape_bytes)

    offset_table = b"".join(struct.pack("<I", off) for off in offsets) + struct.pack("<I", cur_off)
    code_table = b"".join(struct.pack("<H", cp) for cp, _, _ in glyphs)
    layout = struct.pack("<hhh", ascent, descent, leading) + b"".join(
        struct.pack("<h", adv) for _, _, adv in glyphs
    )
    return header + offset_table + bytes(shapes_blob) + code_table + layout


def _swf_tag(code: int, payload: bytes) -> bytes:
    if len(payload) >= 63:
        return struct.pack("<HI", (code << 6) | 0x3F, len(payload)) + payload
    return struct.pack("<H", (code << 6) | len(payload)) + payload


def _build_minimal_swf(tags: list[tuple[int, bytes]], version: int = 9) -> bytes:
    w = _BitWriter()
    # Stage rect 0..4000 x 0..4000 twips
    mb = _min_signed_bits([0, 4000])
    w.write(mb, 5)
    w.write_signed(0, mb)
    w.write_signed(4000, mb)
    w.write_signed(0, mb)
    w.write_signed(4000, mb)
    body = bytearray(w.to_bytes())
    body.extend(struct.pack("<HH", 30 << 8, 1))
    for code, payload in tags:
        body.extend(_swf_tag(code, payload))
    body.extend(_swf_tag(1, b""))  # ShowFrame
    body.extend(_swf_tag(0, b""))  # End
    compressed = zlib.compress(bytes(body))
    return b"CWS" + bytes([version]) + struct.pack("<I", 8 + len(body)) + compressed


class TestSwfFonts(unittest.TestCase):
    def test_extract_define_font3_to_valid_ttf(self) -> None:
        shape_a = _make_rect_glyph_shape(1000, -14000, 9000, 0)
        tag = _make_define_font3_tag(1, "TestPixelFont", [(ord("A"), shape_a, 12000)])
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "fonts"
            written = swf_fonts.extract_embedded_fonts([(75, tag)], 9, out_dir)
            self.assertIn("TestPixelFont", written)
            ttf_path = written["TestPixelFont"]
            self.assertTrue(ttf_path.is_file())

            pil_font = ImageFont.truetype(str(ttf_path), 32)
            self.assertEqual(pil_font.getname()[0], "TestPixelFont")
            img = Image.new("L", (64, 64), 0)
            ImageDraw.Draw(img).text((4, 4), "A", font=pil_font, fill=255)
            self.assertGreater(sum(img.tobytes()), 0)

    def test_merge_multiple_define_fonts_and_preserve_existing(self) -> None:
        shape_a = _make_rect_glyph_shape(1000, -14000, 9000, 0)
        shape_b = _make_rect_glyph_shape(1000, -14000, 10000, 0)
        tag1 = _make_define_font3_tag(1, "MergedFont", [(ord("A"), shape_a, 12000)])
        tag2 = _make_define_font3_tag(2, "MergedFont", [(ord("B"), shape_b, 13000)])
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "fonts"
            written = swf_fonts.extract_embedded_fonts([(75, tag1), (75, tag2)], 9, out_dir)
            ttf_path = written["MergedFont"]
            pil_font = ImageFont.truetype(str(ttf_path), 24)
            img = Image.new("L", (80, 48), 0)
            ImageDraw.Draw(img).text((4, 4), "AB", font=pil_font, fill=255)
            self.assertGreater(sum(img.tobytes()), 0)
            del pil_font

            # Existing file should not be overwritten when overwrite=False.
            sentinel = b"CUSTOM"
            ttf_path.write_bytes(sentinel)
            swf_fonts.extract_embedded_fonts([(75, tag1)], 9, out_dir, overwrite=False)
            self.assertEqual(ttf_path.read_bytes(), sentinel)

    def test_parse_swf_auto_extracts_embedded_font(self) -> None:
        shape_x = _make_rect_glyph_shape(1000, -14000, 9000, 0)
        font_tag = _make_define_font3_tag(5, "CustomGameFont", [(ord("X"), shape_x, 12000)])
        swf_bytes = _build_minimal_swf([(75, font_tag)])
        with tempfile.TemporaryDirectory() as tmp:
            font_dir = Path(tmp) / "fonts"
            swf2f3d.parse_swf(swf_bytes, font_dir=font_dir)
            expected_ttf = font_dir / "CustomGameFont.ttf"
            self.assertTrue(expected_ttf.is_file())
            self.assertEqual(swf2f3d._find_edit_text_font("CustomGameFont", font_dir), expected_ttf)

    def test_scales_oversized_define_font3_glyph_coordinates_to_int16(self) -> None:
        shape_big = _make_rect_glyph_shape(1000, -40000, 38000, 0)
        tag = _make_define_font3_tag(9, "HugeGlyphFont", [(ord("H"), shape_big, 12000)])
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "fonts"
            written = swf_fonts.extract_embedded_fonts([(75, tag)], 9, out_dir)
            self.assertIn("HugeGlyphFont", written)
            pil_font = ImageFont.truetype(str(written["HugeGlyphFont"]), 24)
            img = Image.new("L", (64, 64), 0)
            ImageDraw.Draw(img).text((4, 4), "H", font=pil_font, fill=255)
            self.assertGreater(sum(img.tobytes()), 0)

    def test_parse_define_font_info_and_info2_codes(self) -> None:
        # DefineFontInfo (13) with 8-bit ANSI codes
        info1 = struct.pack("<HB", 7, 4) + b"Test" + bytes([0x00, ord("A"), ord("B")])
        font_id1, codes1 = swf2f3d.parse_define_font_info_codes(info1, 13)
        self.assertEqual(font_id1, 7)
        self.assertEqual(codes1, ["A", "B"])

        # DefineFontInfo2 (62) with LanguageCode + 16-bit wide codes
        info2 = struct.pack("<HB", 8, 4) + b"Test" + bytes([0x01, 1]) + struct.pack("<HH", 0x00C9, 0x20AC)
        font_id2, codes2 = swf2f3d.parse_define_font_info_codes(info2, 62)
        self.assertEqual(font_id2, 8)
        self.assertEqual(codes2, ["\u00c9", "\u20ac"])


if __name__ == "__main__":
    unittest.main()
