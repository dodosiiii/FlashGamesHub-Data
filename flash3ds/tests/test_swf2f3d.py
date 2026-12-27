import io
import os
import subprocess
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import wave
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.font_whitelist import font_codepoints_from_bytes, write_font_whitelist
from tools.swf2f3d import (
    AVM1_ACTION_NAMES,
    AVM1_SIMPLE_ACTIONS,
    AVM1_SUPPORTED_ACTIONS,
    FORMAT_VERSION,
    SWFError,
    collect_bitmap_assets_used,
    convert_sound_to_wav,
    encode_timeline,
    export_audio_assets,
    parse_clip_actions,
    parse_define_font2_name,
    parse_swf,
    _resolve_import_assets,
    rasterize_define_text,
    rasterize_edit_text,
    rasterize_full_shape,
    strip_swf_html_text,
    _parse_line_styles_table,
    _draw_shape_stroke,
    _font_pack_aliases,
    _font_pack_families,
    _font_family_index,
    _find_edit_text_font,
    _render_fill_image,
)

AVM1_MINIMAL_LONG_OPERANDS = {
    0x81: b"\x00\x00",
    0x83: b"\x00\x00",
    0x87: b"\x00",
    0x88: b"\x00\x00",
    0x89: b"\x00",
    0x8A: b"\x00\x00\x00",
    0x8B: b"\x00",
    0x8C: b"\x00",
    0x8D: b"\x00",
    0x8E: b"\x00\x00\x00\x00\x00\x00\x00\x00",
    0x8F: b"\x04\x00\x00\x00\x00\x00\x00\x00",
    0x94: b"\x00\x00",
    0x96: b"",
    0x99: b"\x00\x00",
    0x9A: b"\x00",
    0x9B: b"\x00\x00\x00\x00\x00",
    0x9D: b"\x00\x00",
    0x9F: b"\x00",
}


def pack_bits(values):
    bits = "".join(f"{value & ((1 << width) - 1):0{width}b}" for value, width in values)
    bits += "0" * ((8 - len(bits) % 8) % 8)
    return int(bits, 2).to_bytes(len(bits) // 8, "big")


def signed_width(values):
    for width in range(1, 32):
        if all(-(1 << (width - 1)) <= value < (1 << (width - 1)) for value in values):
            return width
    raise ValueError("fixture value too large")


def rect(x_min, x_max, y_min, y_max):
    values = (x_min, x_max, y_min, y_max)
    width = signed_width(values)
    return pack_bits([(width, 5), *[(value, width) for value in values]])


def matrix(tx, ty):
    width = signed_width((tx, ty))
    return pack_bits([(0, 1), (0, 1), (width, 5), (tx, width), (ty, width)])


def matrix_scale_translate(scale_x, scale_y, tx, ty):
    scale_width = signed_width((scale_x, scale_y))
    translate_width = signed_width((tx, ty))
    return pack_bits([
        (1, 1), (scale_width, 5), (scale_x, scale_width), (scale_y, scale_width),
        (0, 1), (translate_width, 5), (tx, translate_width), (ty, translate_width),
    ])


def tag(code, payload=b""):
    length = len(payload)
    if length < 63:
        return struct.pack("<H", (code << 6) | length) + payload
    return struct.pack("<HI", (code << 6) | 63, length) + payload


def color_transform_bytes():
    return pack_bits([
        (1, 1), (1, 1), (9, 4),
        (128, 9), (256, 9), (256, 9), (128, 9),
        (10, 9), (20, 9), (0, 9), (0, 9),
    ])


def make_swf(
    compressed=False, include_as3=False, background_color=None, action_script=None,
    swf_version=9,
):
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    shape = (
        struct.pack("<H", 1)
        + rect(0, 2000, 0, 1000)
        + b"\x01\x00"
        + bytes((255, 0, 0, 255))
        + b"\x00\x00"
    )
    place = b"\x06" + struct.pack("<HH", 1, 1) + matrix(200, 400)
    tags = tag(32, shape) + tag(26, place)
    if background_color is not None:
        tags += tag(9, bytes(background_color))
    if action_script is not None:
        tags += tag(12, action_script)
    if include_as3:
        tags += tag(82, b"")
    tags += tag(1) + tag(0)
    body = header + tags
    signature = b"CWS" if compressed else b"FWS"
    payload = zlib.compress(body) if compressed else body
    return signature + bytes((swf_version,)) + struct.pack("<I", len(body) + 8) + payload


def make_swf_with_clipdepth_mask():
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    shape = (
        struct.pack("<H", 1) + rect(0, 2000, 0, 1000)
        + b"\x01\x00" + bytes((255, 0, 0, 255)) + b"\x00\x00"
    )
    mask = b"\x46" + struct.pack("<HH", 1, 1) + matrix(0, 0) + struct.pack("<H", 2)
    target = b"\x06" + struct.pack("<HH", 2, 1) + matrix(1000, 0)
    body = header + tag(32, shape) + tag(26, mask) + tag(26, target) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_rasterized_triangle_mask():
    stage = rect(0, 8000, 0, 4000)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    triangle = (
        struct.pack("<H", 1) + rect(0, 2000, 0, 1000)
        + b"\x01\x00" + bytes((255, 0, 0, 255)) + b"\x00\x10"
        + pack_bits([
            (0, 1), (0x05, 5), (12, 5), (0, 12), (0, 12), (1, 1),
            (1, 1), (1, 1), (10, 4), (1, 1), (2000, 12), (0, 12),
            (1, 1), (1, 1), (10, 4), (1, 1), (-1000, 12), (1000, 12),
            (0, 1), (0, 5),
        ])
    )
    rectangle = struct.pack("<H", 2) + make_open_fill_shape()[2:]
    mask = b"\x46" + struct.pack("<HH", 1, 1) + matrix(0, 0) + struct.pack("<H", 2)
    target = b"\x06" + struct.pack("<HH", 2, 2) + matrix(0, 0)
    body = (header + tag(32, triangle) + tag(32, rectangle) + tag(26, mask)
            + tag(26, target) + tag(1) + tag(0))
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_bitmap_clipdepth_mask():
    stage = rect(0, 8000, 0, 4000)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    pixels = b"".join(
        bytes((255, 255, 255, 255)) if x < 50
        else bytes((0, 255, 255, 255))
        for _y in range(50)
        for x in range(100)
    )
    bitmap = struct.pack("<HBHH", 1, 5, 100, 50) + zlib.compress(pixels)
    rectangle = struct.pack("<H", 2) + make_open_fill_shape()[2:]
    mask = b"\x46" + struct.pack("<HH", 1, 1) + matrix(0, 0) + struct.pack("<H", 2)
    target = b"\x06" + struct.pack("<HH", 2, 2) + matrix(0, 0)
    body = (header + tag(36, bitmap) + tag(32, rectangle) + tag(26, mask)
            + tag(26, target) + tag(1) + tag(0))
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_sprite_clipdepth_mask():
    stage = rect(0, 8000, 0, 4000)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    triangle = (
        struct.pack("<H", 1) + rect(0, 2000, 0, 1000)
        + b"\x01\x00" + bytes((255, 0, 0, 255)) + b"\x00\x10"
        + pack_bits([
            (0, 1), (0x05, 5), (12, 5), (0, 12), (0, 12), (1, 1),
            (1, 1), (1, 1), (10, 4), (1, 1), (2000, 12), (0, 12),
            (1, 1), (1, 1), (10, 4), (1, 1), (-1000, 12), (1000, 12),
            (0, 1), (0, 5),
        ])
    )
    rectangle = struct.pack("<H", 2) + make_open_fill_shape()[2:]
    sprite = (
        struct.pack("<HH", 3, 1)
        + tag(26, b"\x06" + struct.pack("<HH", 1, 1) + matrix(0, 0))
        + tag(1) + tag(0)
    )
    mask = b"\x46" + struct.pack("<HH", 1, 3) + matrix(0, 0) + struct.pack("<H", 2)
    target = b"\x06" + struct.pack("<HH", 2, 2) + matrix(0, 0)
    body = (header + tag(32, triangle) + tag(32, rectangle) + tag(39, sprite)
            + tag(26, mask) + tag(26, target) + tag(1) + tag(0))
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_scale9_bitmap():
    stage = rect(0, 8000, 0, 4000)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    color_at = lambda x, y: (
        (255, 0, 0) if x < 2 and y < 2 else
        (0, 0, 255) if x >= 6 and y < 2 else
        (0, 255, 0) if x < 2 and y >= 6 else
        (255, 255, 0) if x >= 6 and y >= 6 else
        (255, 0, 255) if y < 2 else
        (0, 255, 255) if y >= 6 else
        (255, 255, 255)
    )
    bitmap_pixels = b"".join(bytes((255, *color_at(x, y))) for y in range(8) for x in range(8))
    bitmap = struct.pack("<HBHH", 2, 5, 8, 8) + zlib.compress(bitmap_pixels)
    sprite = (struct.pack("<HH", 3, 1)
              + tag(26, b"\x06" + struct.pack("<HH", 1, 2) + matrix(0, 0))
              + tag(1) + tag(0))
    scaling_grid = struct.pack("<H", 3) + rect(40, 120, 40, 120)
    placement = b"\x06" + struct.pack("<HH", 1, 3) + matrix_scale_translate(655360, 655360, 0, 0)
    body = (header + tag(36, bitmap) + tag(39, sprite) + tag(78, scaling_grid)
            + tag(26, placement) + tag(1) + tag(0))
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_convolution_filter(matrix_x=1, matrix_y=1, kernel=(1.0,), bias=20.0,
                                    default_color=(0, 0, 0, 0), flags=0x01):
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    shape = (
        struct.pack("<H", 1) + rect(0, 2000, 0, 1000)
        + b"\x01\x00" + bytes((255, 0, 0, 255)) + b"\x00\x00"
    )
    convolution = (
        bytes((matrix_x, matrix_y)) + struct.pack("<ff", 1.0, bias)
        + struct.pack(f"<{len(kernel)}f", *kernel)
        + bytes((*default_color, flags))
    )
    placement = (
        struct.pack("<BBHH", 0x06, 0x01, 1, 1) + matrix(200, 400)
        + b"\x01\x05" + convolution
    )
    body = header + tag(32, shape) + tag(70, placement) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_bevel_filter():
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    shape = (
        struct.pack("<H", 1) + rect(0, 2000, 0, 1000)
        + b"\x01\x00" + bytes((255, 0, 0, 255)) + b"\x00\x00"
    )
    bevel = (
        bytes((0, 0, 0, 255, 255, 255, 255, 255))
        + struct.pack("<IIiiHB", 4 << 16, 2 << 16, 0, 2 << 16, 256, 0x21)
    )
    placement = (
        struct.pack("<BBHH", 0x06, 0x01, 1, 1) + matrix(200, 400)
        + b"\x01\x03" + bevel
    )
    body = header + tag(32, shape) + tag(70, placement) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_gradient_filter(filter_id):
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    shape = (
        struct.pack("<H", 1) + rect(0, 2000, 0, 1000)
        + b"\x01\x00" + bytes((255, 0, 0, 255)) + b"\x00\x00"
    )
    gradient = (
        b"\x02" + bytes((0, 0, 255, 255, 255, 255, 0, 255))
        + bytes((0, 255))
        + struct.pack("<IIiiHB", 4 << 16, 2 << 16, 0, 2 << 16, 256, 0x21)
    )
    placement = (
        struct.pack("<BBHH", 0x06, 0x01, 1, 1) + matrix(200, 400)
        + b"\x01" + bytes((filter_id,)) + gradient
    )
    body = header + tag(32, shape) + tag(70, placement) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_multiply_blend_mode(blend_mode=3, nested=False):
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    def solid_shape(character_id, color):
        return (struct.pack("<H", character_id) + rect(0, 2000, 0, 1000)
                + b"\x01\x00" + bytes((*color, 255)) + b"\x00\x00")
    blue = b"\x06" + struct.pack("<HH", 1, 1) + matrix(0, 0)
    red_multiply = (
        struct.pack("<BBHH", 0x06, 0x02, 2, 2) + matrix(0, 0) + bytes((blend_mode,))
    )
    body = (header + tag(32, solid_shape(1, (0, 0, 255)))
            + tag(32, solid_shape(2, (255, 0, 0))))
    if nested:
        sprite = struct.pack("<HH", 3, 1) + tag(26, blue) + tag(70, red_multiply) + tag(1) + tag(0)
        body += tag(39, sprite) + tag(4, struct.pack("<HH", 3, 1) + matrix(0, 0))
    else:
        body += tag(26, blue) + tag(70, red_multiply)
    body += tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_group_blur_filter():
    stage = rect(0, 8000, 0, 4000)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    def solid_shape(character_id, color):
        return (struct.pack("<H", character_id) + rect(0, 2000, 0, 1000)
                + b"\x01\x00" + bytes((*color, 255)) + b"\x00\x00")
    sprite = (
        struct.pack("<HH", 3, 1)
        + tag(26, b"\x06" + struct.pack("<HH", 1, 1) + matrix(0, 0))
        + tag(26, b"\x06" + struct.pack("<HH", 2, 2) + matrix(2000, 0))
        + tag(1) + tag(0)
    )
    root_placement = (
        struct.pack("<BBHH", 0x06, 0x01, 1, 3) + matrix(200, 400)
        + b"\x01\x01" + struct.pack("<IIB", 4 << 16, 2 << 16, 0)
    )
    body = (header + tag(32, solid_shape(1, (255, 0, 0)))
            + tag(32, solid_shape(2, (0, 0, 255))) + tag(39, sprite)
            + tag(70, root_placement) + tag(1) + tag(0))
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_morph_shape():
    stage = rect(0, 8000, 0, 4000)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    morph = (
        struct.pack("<H", 4) + rect(0, 2000, 0, 1000) + rect(0, 4000, 0, 2000)
        + struct.pack("<I", 0) + b"\x01\x00"
        + bytes((255, 0, 0, 255, 0, 0, 255, 255))
    )
    placement = b"\x16" + struct.pack("<HH", 1, 4) + matrix(0, 0) + struct.pack("<H", 32768)
    body = header + tag(46, morph) + tag(26, placement) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_bitmap_morph_shape():
    stage = rect(0, 8000, 0, 4000)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    pixels = bytes((255, 255, 0, 0)) * 4
    bitmap = struct.pack("<HBHH", 1, 5, 2, 2) + zlib.compress(pixels)

    def edges():
        fields = [(1, 4), (0, 4), (0, 1), (0x04, 5), (1, 1)]
        for dx, dy in ((40, 0), (0, 40), (-40, 0), (0, -40)):
            fields.extend(((1, 1), (1, 1), (5, 4), (1, 1), (dx, 7), (dy, 7)))
        fields.extend(((0, 1), (0, 5)))
        return pack_bits(fields)

    start_edges = edges()
    styles = (
        b"\x01\x40" + struct.pack("<H", 1)
        + matrix(0, 0) + matrix(0, 0) + b"\x00"
    )
    morph = (
        struct.pack("<H", 4) + rect(0, 40, 0, 40) + rect(0, 40, 0, 40)
        + struct.pack("<I", len(styles) + len(start_edges))
        + styles + start_edges + edges()
    )
    placement = b"\x16" + struct.pack("<HH", 1, 4) + matrix(0, 0) + struct.pack("<H", 32768)
    body = header + tag(36, bitmap) + tag(46, morph) + tag(26, placement) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_open_fill_shape():
    records = pack_bits([
        (0, 1), (0x05, 5), (12, 5), (0, 12), (0, 12), (1, 1),
        (1, 1), (1, 1), (10, 4), (1, 1), (2000, 12), (0, 12),
        (1, 1), (1, 1), (10, 4), (1, 1), (0, 12), (1000, 12),
        (1, 1), (1, 1), (10, 4), (1, 1), (-2000, 12), (0, 12),
        (0, 1), (0, 5),
    ])
    return (
        struct.pack("<H", 11) + rect(0, 2000, 0, 1000)
        + b"\x01\x00\xFF\x00\x00\xFF\x00\x10" + records
    )


def make_shape4_gradient_stroke():
    gradient_matrix = pack_bits([
        (1, 1), (14, 5), (8000, 14), (8000, 14), (0, 1), (0, 1),
    ])
    line_style = (
        struct.pack("<HH", 80, 0x0008) + b"\x10" + gradient_matrix + b"\x02"
        + bytes((0, 255, 0, 0, 255, 255, 0, 0, 255, 255))
    )
    records = pack_bits([
        (0, 1), (0x09, 5), (12, 5), (200, 12), (200, 12), (1, 1),
        (1, 1), (1, 1), (10, 4), (1, 1), (1600, 12), (0, 12),
        (1, 1), (1, 1), (10, 4), (1, 1), (0, 12), (600, 12),
        (0, 1), (0, 5),
    ])
    return (
        struct.pack("<H", 12) + rect(0, 2000, 0, 1000)
        + rect(0, 2000, 0, 1000) + b"\x00\x00"
        + b"\x01" + line_style + b"\x01" + records
    )


def make_shape4_bitmap_stroke():
    line_style = (
        struct.pack("<HH", 80, 0x0008) + b"\x40" + struct.pack("<H", 5)
        + matrix_scale_translate(20 * 65536, 20 * 65536, 0, 0)
    )
    records = pack_bits([
        (0, 1), (0x09, 5), (12, 5), (200, 12), (200, 12), (1, 1),
        (1, 1), (1, 1), (10, 4), (1, 1), (1600, 12), (0, 12),
        (1, 1), (1, 1), (10, 4), (1, 1), (0, 12), (600, 12),
        (0, 1), (0, 5),
    ])
    return (
        struct.pack("<H", 13) + rect(0, 2000, 0, 1000)
        + rect(0, 2000, 0, 1000) + b"\x00\x00\x01" + line_style
        + b"\x01" + records
    )


def make_swf_with_color_matrix_filter():
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    shape = (
        struct.pack("<H", 1) + rect(0, 2000, 0, 1000)
        + b"\x01\x00" + bytes((255, 0, 0, 255)) + b"\x00\x00"
    )
    matrix_values = (
        0, 0, 1, 0, 0, 0, 1, 0, 0, 0,
        1, 0, 0, 0, 0, 0, 0, 0, 1, 0,
    )
    placement = (
        struct.pack("<BBHH", 0x06, 0x03, 1, 1) + matrix(200, 400)
        + b"\x01\x06" + struct.pack("<20f", *matrix_values) + b"\x02"
    )
    body = header + tag(32, shape) + tag(70, placement) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_blur_filter(scale=1):
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    shape = (
        struct.pack("<H", 1) + rect(0, 2000, 0, 1000)
        + b"\x01\x00" + bytes((255, 0, 0, 255)) + b"\x00\x00"
    )
    placement = (
        struct.pack("<BBHH", 0x06, 0x01, 1, 1)
        + (matrix(200, 400) if scale == 1 else matrix_scale_translate(scale << 16, scale << 16, 200, 400))
        + b"\x01\x01" + struct.pack("<IIB", 4 << 16, 2 << 16, 0)
    )
    body = header + tag(32, shape) + tag(70, placement) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_glow_filter():
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    shape = (
        struct.pack("<H", 1) + rect(0, 2000, 0, 1000)
        + b"\x01\x00" + bytes((255, 0, 0, 255)) + b"\x00\x00"
    )
    placement = (
        struct.pack("<BBHH", 0x06, 0x01, 1, 1) + matrix(200, 400)
        + b"\x01\x02" + bytes((0, 255, 0, 255))
        + struct.pack("<IIHB", 4 << 16, 2 << 16, 256, 0)
    )
    body = header + tag(32, shape) + tag(70, placement) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_drop_shadow_filter():
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    shape = (
        struct.pack("<H", 1) + rect(0, 2000, 0, 1000)
        + b"\x01\x00" + bytes((255, 0, 0, 255)) + b"\x00\x00"
    )
    placement = (
        struct.pack("<BBHH", 0x06, 0x01, 1, 1) + matrix(200, 400)
        + b"\x01\x00" + bytes((0, 0, 0, 200))
        + struct.pack("<IIiiHB", 4 << 16, 2 << 16, 0, 4 << 16, 256, 0)
    )
    body = header + tag(32, shape) + tag(70, placement) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_nested_sprite(color_transform=None):
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 2)
    shape = (
        struct.pack("<H", 1)
        + rect(0, 2000, 0, 1000)
        + b"\x01\x00"
        + bytes((255, 0, 0, 255))
        + b"\x00\x00"
    )
    sprite_frames = (
        tag(4, struct.pack("<HH", 1, 1) + matrix(200, 400))
        + tag(1)
        + tag(26, b"\x05" + struct.pack("<H", 1) + matrix(400, 400))
        + tag(1)
        + tag(0)
    )
    sprite = struct.pack("<HH", 2, 2) + sprite_frames
    root_placement = (
        tag(
            26,
            b"\x0f"
            + struct.pack("<HH", 1, 2)
            + matrix(1000, 0)
            + color_transform,
        )
        if color_transform is not None
        else tag(4, struct.pack("<HH", 2, 1) + matrix(1000, 0))
    )
    root = (
        tag(32, shape)
        + tag(39, sprite)
        + root_placement
        + tag(1)
        + tag(1)
        + tag(0)
    )
    body = header + root
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_place_object3():
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    shape = (
        struct.pack("<H", 1)
        + rect(0, 2000, 0, 1000)
        + b"\x01\x00"
        + bytes((255, 0, 0, 255))
        + b"\x00\x00"
    )
    place = (
        struct.pack("<BBH", 0x06, 0x08, 1)
        + b"ShapeClass\0"
        + struct.pack("<H", 1)
        + matrix(200, 400)
    )
    body = header + tag(32, shape) + tag(70, place) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_jpeg4():
    from PIL import Image

    image = io.BytesIO()
    Image.new("RGB", (2, 2), (240, 40, 20)).save(image, format="JPEG", quality=95)
    jpeg = image.getvalue()
    alpha = bytes((0, 64, 128, 255))
    jpeg4 = struct.pack("<HIH", 7, len(jpeg), 0x0080) + jpeg + zlib.compress(alpha)
    place = b"\x06" + struct.pack("<HH", 1, 7) + matrix(200, 400)
    stage = rect(0, 4000, 0, 2400)
    body = stage + struct.pack("<HH", 30 * 256, 1) + tag(90, jpeg4) + tag(26, place) + tag(1) + tag(0)
    return b"FWS\x0A" + struct.pack("<I", len(body) + 8) + body


def make_swf_with_color_transform(tag_code):
    stage = rect(0, 4000, 0, 2400)
    header = stage + struct.pack("<HH", 30 * 256, 1)
    shape = (
        struct.pack("<H", 1)
        + rect(0, 2000, 0, 1000)
        + b"\x01\x00"
        + bytes((255, 0, 0, 255))
        + b"\x00\x00"
    )
    color_transform = color_transform_bytes()
    matrix_data = matrix(200, 400)
    if tag_code == 26:
        placement = b"\x0f" + struct.pack("<HH", 1, 1) + matrix_data + color_transform
    elif tag_code == 70:
        placement = (
            struct.pack("<BBH", 0x0f, 0, 1)
            + struct.pack("<H", 1)
            + matrix_data
            + color_transform
        )
    else:
        raise ValueError(f"unsupported placement tag: {tag_code}")
    body = header + tag(32, shape) + tag(tag_code, placement) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


class SWFConverterTests(unittest.TestCase):
    def test_rasterizes_flash_implicitly_closed_open_fill_boundary(self):
        from PIL import Image

        asset = rasterize_full_shape(32, make_open_fill_shape(), (0, 2000, 0, 1000))
        self.assertIsNotNone(asset)
        with Image.open(io.BytesIO(asset["data"])) as image:
            pixel = image.getpixel((image.width // 2, image.height // 2))
            self.assertEqual(pixel, (255, 0, 0, 255))

    def test_rasterizes_large_shape_bounds_to_texture_limit(self):
        from PIL import Image

        asset = rasterize_full_shape(
            32, make_open_fill_shape(), (0, 20_000_000, 0, 1_000)
        )
        self.assertIsNotNone(asset)
        self.assertEqual(asset["width"], 1_000_000)
        self.assertEqual(asset["image_width"], 1024)
        self.assertLessEqual(asset["image_width"] * asset["image_height"], 1024 * 1024)
        with Image.open(io.BytesIO(asset["data"])) as image:
            self.assertEqual(image.size, (asset["image_width"], asset["image_height"]))

    def test_rasterizes_shape4_gradient_stroke_fill(self):
        from PIL import Image

        asset = rasterize_full_shape(83, make_shape4_gradient_stroke(),
                                     (0, 2000, 0, 1000))
        self.assertIsNotNone(asset)
        with Image.open(io.BytesIO(asset["data"])) as image:
            left = image.getpixel((25, 10))
            right = image.getpixel((75, 10))
            self.assertGreater(left[0], right[0])
            self.assertGreater(right[2], left[2])

    def test_rasterizes_shape4_bitmap_stroke_fill(self):
        from PIL import Image

        bitmap = Image.new("RGBA", (2, 1))
        bitmap.putdata([(255, 0, 0, 255), (0, 0, 255, 255)])
        asset = rasterize_full_shape(
            83, make_shape4_bitmap_stroke(), (0, 2000, 0, 1000),
            {5: (bitmap, 2, 1)},
        )
        self.assertIsNotNone(asset)
        with Image.open(io.BytesIO(asset["data"])) as image:
            self.assertNotEqual(image.getpixel((25, 10)), image.getpixel((26, 10)))

    def test_strips_initial_html_text_with_entities_and_line_breaks(self):
        self.assertEqual(
            strip_swf_html_text("<b>A&amp;B</b><br/>C<p>D</p><li>E</li>"),
            "A&B\nC\nD\nE\n",
        )

    def test_shape_stroke_caps_have_distinct_endpoints(self):
        from PIL import Image, ImageDraw

        butt = Image.new("RGBA", (12, 12))
        square = Image.new("RGBA", (12, 12))
        round_cap = Image.new("RGBA", (12, 12))
        points = [(4.0, 6.0), (8.0, 6.0)]
        color = (255, 0, 0, 255)
        _draw_shape_stroke(
            ImageDraw.Draw(butt), points, color, 4,
            {"start_cap": 1, "end_cap": 1, "join": 0},
        )
        _draw_shape_stroke(
            ImageDraw.Draw(square), points, color, 4,
            {"start_cap": 2, "end_cap": 2, "join": 0},
        )
        _draw_shape_stroke(
            ImageDraw.Draw(round_cap), points, color, 4,
            {"start_cap": 0, "end_cap": 0, "join": 0},
        )
        self.assertEqual(butt.getpixel((2, 6))[3], 0)
        self.assertEqual(square.getpixel((2, 6))[3], 255)
        self.assertEqual(round_cap.getpixel((2, 6))[3], 255)

    def test_shape4_line_style_decodes_cap_join_and_miter_limit(self):
        payload = (
            b"\x01" + struct.pack("<H", 100) + b"\xA0\x01" +
            struct.pack("<H", 768) + bytes((20, 40, 60, 255))
        )
        styles, offset = _parse_line_styles_table(83, payload, 0)
        self.assertEqual(offset, len(payload))
        self.assertEqual(styles[0]["start_cap"], 2)
        self.assertEqual(styles[0]["join"], 2)
        self.assertEqual(styles[0]["end_cap"], 1)
        self.assertEqual(styles[0]["miter_limit"], 3.0)

    def test_linear_gradient_honors_repeat_and_reflect_spread(self):
        from PIL import Image

        bounds = (0, 32768, 0, 1)
        stops = [(0, 0, 0, 0, 255), (255, 255, 255, 255, 255)]
        base = {
            "type": "gradient",
            "fill_type": 0x10,
            "matrix": (1, 0, 0, 1, -16384, 0),
            "stops": stops,
        }
        repeated = _render_fill_image(
            {**base, "spread": 2}, bounds, 4, 1, {}
        )
        reflected = _render_fill_image(
            {**base, "spread": 1}, bounds, 4, 1, {}
        )
        self.assertIsInstance(repeated, Image.Image)
        self.assertIsInstance(reflected, Image.Image)
        repeat_red = [repeated.getpixel((x, 0))[0] for x in range(4)]
        reflect_red = [reflected.getpixel((x, 0))[0] for x in range(4)]
        self.assertGreater(repeat_red[0], repeat_red[1])
        self.assertLess(repeat_red[1], repeat_red[2])
        self.assertGreater(reflect_red[1], reflect_red[2])
        self.assertGreater(reflect_red[2], reflect_red[3])

    def test_bitmap_fill_repeat_and_clip_modes(self):
        from PIL import Image

        bitmap = Image.new("RGBA", (2, 1))
        bitmap.putdata([(255, 0, 0, 255), (0, 0, 255, 255)])
        base = {
            "type": "bitmap",
            "bitmap_id": 7,
            "matrix": (20, 0, 0, 20, 0, 0),
        }
        assets = {7: (bitmap, 2, 1)}
        repeated = _render_fill_image(
            {**base, "fill_type": 0x40}, (0, 80, 0, 20), 4, 1, assets
        )
        clipped = _render_fill_image(
            {**base, "fill_type": 0x41}, (0, 80, 0, 20), 4, 1, assets
        )
        self.assertEqual(
            [repeated.getpixel((x, 0)) for x in range(4)],
            [(255, 0, 0, 255), (0, 0, 255, 255),
             (255, 0, 0, 255), (0, 0, 255, 255)],
        )
        self.assertEqual(clipped.getpixel((0, 0)), (255, 0, 0, 255))
        self.assertEqual(clipped.getpixel((1, 0)), (0, 0, 255, 255))
        self.assertEqual(clipped.getpixel((2, 0))[3], 0)
        self.assertEqual(clipped.getpixel((3, 0))[3], 0)

    def test_bitmap_fill_large_repeat_area_stays_within_pixel_limit(self):
        from PIL import Image

        bitmap = Image.new("RGBA", (2, 1))
        bitmap.putdata([(255, 0, 0, 255), (0, 0, 255, 255)])
        rendered = _render_fill_image(
            {
                "type": "bitmap",
                "bitmap_id": 7,
                "fill_type": 0x40,
                "matrix": (1, 0, 0, 1, 0, 0),
            },
            (0, 2000, 0, 1000),
            200,
            100,
            {7: (bitmap, 2, 1)},
        )
        self.assertIsNotNone(rendered)
        self.assertEqual(rendered.size, (200, 100))

    def test_converts_shape_placement_and_frame(self):
        movie = parse_swf(make_swf())

        self.assertEqual((movie["width"], movie["height"]), (200, 120))
        self.assertEqual(movie["fps"], 30)
        self.assertEqual(
            movie["frames"],
            [[(1, 10, 20, 100, 50, 0xFF0000FF, 0, 0)]],
        )
        encoded = encode_timeline(movie)
        self.assertEqual(encoded[:4], b"F3DT")
        self.assertEqual(struct.unpack_from("<H", encoded, 4)[0], FORMAT_VERSION)
        self.assertEqual(encoded[18], 9)
        self.assertGreater(len(encoded), 18)

    def test_v18_omits_flattened_root_rectangles_when_v14_tree_exists(self):
        movie = parse_swf(make_swf())
        self.assertEqual(len(movie["frames"][0]), 1)
        encoded = encode_timeline(movie)

        # Header/context/linkage/symbol metadata and the first frame's
        # background, sounds, actions, labels, and active clips precede this.
        self.assertEqual(struct.unpack_from("<H", encoded, 53)[0], 0)

    def test_test_rectangle_fixture_is_one_visible_red_shape(self):
        fixture = Path(__file__).parent / "fixtures" / "test-rectangle.swf"
        movie = parse_swf(fixture.read_bytes())
        self.assertEqual(
            movie["frames"][0], [(1, 10, 20, 100, 50, 0xFF0000FF, 0, 0)]
        )

    def test_clips_placed_shape_to_clipdepth_mask_bounds(self):
        movie = parse_swf(make_swf_with_clipdepth_mask())

        self.assertEqual(
            movie["frames"][0], [(2, 50, 0, 50, 50, 0xFF0000FF, 0, 0)]
        )
        self.assertEqual(movie["approximations"]["ClipDepthRectangularApproximation"], 1)
        root_placements = movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"]
        depths = {placement[0]: placement[7] for placement in root_placements}
        self.assertEqual(depths, {1: 2, 2: 0})
        encoded = encode_timeline(movie)
        self.assertEqual(struct.unpack_from("<H", encoded, 4)[0], FORMAT_VERSION)
        mask = next(placement for placement in root_placements if placement[0] == 1)
        depth, character_id, kind, matrix, (cx_mul, cx_add), name, _actions, clip_depth, blend_mode = mask
        name_bytes = name.encode("utf-8")[:4096]
        placement_bytes = struct.pack(
            "<HHB6f8hH", depth, character_id, kind, *matrix,
            *cx_mul, *cx_add, len(name_bytes),
        ) + name_bytes + struct.pack("<HB", clip_depth, blend_mode)
        self.assertIn(placement_bytes, encoded)

    def test_applies_rasterized_clipdepth_silhouette_to_flattened_item(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_rasterized_triangle_mask())
        self.assertEqual(len(movie["frames"][0]), 1)
        _depth, _x, _y, _width, _height, _color, bitmap_id, bitmap_format = movie["frames"][0][0]
        self.assertNotEqual(bitmap_id, 0)
        self.assertEqual(bitmap_format, 1)
        self.assertGreater(movie["approximations"]["ClipDepthSilhouetteApplied"], 0)
        with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
            self.assertGreater(image.getpixel((50, 10))[3], 0)
            self.assertEqual(image.getpixel((10, 40))[3], 0)

    def test_applies_bitmap_clipdepth_alpha_to_flattened_item(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_bitmap_clipdepth_mask())
        self.assertEqual(len(movie["frames"][0]), 1)
        _depth, _x, _y, _width, _height, _color, bitmap_id, bitmap_format = movie["frames"][0][0]
        self.assertNotEqual(bitmap_id, 0)
        self.assertEqual(bitmap_format, 1)
        self.assertEqual(movie["approximations"]["ClipDepthSilhouetteApplied"], 1)
        self.assertNotIn("ClipDepthUnsupportedMaskCharacter", movie["approximations"])
        with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
            self.assertGreater(image.getpixel((25, 25))[3], 0)
            self.assertEqual(image.getpixel((75, 25))[3], 0)

    def test_applies_single_child_sprite_clipdepth_mask(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_sprite_clipdepth_mask())
        self.assertEqual(len(movie["frames"][0]), 1)
        _depth, _x, _y, _width, _height, _color, bitmap_id, bitmap_format = movie["frames"][0][0]
        self.assertNotEqual(bitmap_id, 0)
        self.assertEqual(bitmap_format, 1)
        self.assertGreater(movie["approximations"]["ClipDepthSilhouetteApplied"], 0)
        self.assertNotIn("ClipDepthUnsupportedMaskCharacter", movie["approximations"])
        with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
            self.assertGreater(image.getpixel((50, 10))[3], 0)
            self.assertEqual(image.getpixel((10, 40))[3], 0)

    def test_applies_scaling_grid_to_bitmap_backed_flattened_placement(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_scale9_bitmap())
        _depth, _x, _y, width, height, _color, bitmap_id, bitmap_format = movie["frames"][0][0]
        self.assertEqual((width, height), (80, 80))
        self.assertNotEqual(bitmap_id, 1)
        self.assertEqual(bitmap_format, 1)
        self.assertEqual(movie["approximations"]["Scale9BitmapPlacements"], 1)
        with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
            self.assertEqual(image.size, (80, 80))
            self.assertEqual(image.getpixel((1, 1)), (255, 0, 0, 255))
            self.assertEqual(image.getpixel((40, 40)), (255, 255, 255, 255))
            self.assertEqual(image.getpixel((78, 78)), (255, 255, 0, 255))

    def test_interpolates_morph_shape_bounds_and_color(self):
        movie = parse_swf(make_swf_with_morph_shape())

        self.assertEqual(
            movie["frames"][0], [(1, 0, 0, 150, 75, 0x7F0080FF, 0, 0)]
        )
        placement = movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"][0]
        self.assertNotEqual(placement[1], 1)
        graphic = movie["v14_data"]["graphics"][placement[1]]
        self.assertEqual(graphic[:5], (0, 3000, 0, 1500, 0x7F0080FF))
        self.assertIn(struct.pack("<H", placement[1]), encode_timeline(movie))

    def test_morph_rasterizer_receives_decoded_bitmap_images(self):
        movie = parse_swf(make_swf_with_bitmap_morph_shape())

        self.assertEqual(movie["approximations"]["InteractiveMorphVectorVariants"], 1)
        placement = movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"][0]
        self.assertNotEqual(placement[1], 4)
        self.assertIn(placement[1], movie["bitmap_assets"])

    def test_rasterizes_morph_gradient_stops(self):
        from PIL import Image
        from tools.swf2f3d import rasterize_morph_shape

        matrix_identity = (1.0, 0.0, 0.0, 1.0, 0.0, 0.0)
        edge_ops = [
            ("line", 0, 0, 40, 0),
            ("line", 40, 0, 40, 40),
            ("line", 40, 40, 0, 40),
            ("line", 0, 40, 0, 0),
        ]
        morph_def = {
            "character_id": 4,
            "start_bounds": (0, 40, 0, 40),
            "end_bounds": (0, 40, 0, 40),
            "morph_fills": [{
                "type": "linear",
                "fill_type": 0x10,
                "spread": 0,
                "interp": 0,
                "start_matrix": matrix_identity,
                "end_matrix": matrix_identity,
                "stops": [
                    (0, (255, 0, 0, 255), 0, (255, 0, 0, 255)),
                    (255, (0, 0, 255, 255), 255, (0, 0, 255, 255)),
                ],
                "start_focal": 0.0,
                "end_focal": 0.0,
            }],
            "morph_lines": [],
            "start_ops": [("style", 0, 1, 0), *edge_ops],
            "end_ops": edge_ops,
        }

        asset = rasterize_morph_shape(morph_def, 32768)

        self.assertIsNotNone(asset)
        with Image.open(io.BytesIO(asset["data"])) as image:
            self.assertEqual(image.size, (2, 2))
            self.assertNotEqual(image.getpixel((0, 0)), (0, 0, 0, 0))

    def test_applies_placeobject3_color_matrix_and_reports_blend_mode(self):
        movie = parse_swf(make_swf_with_color_matrix_filter())

        self.assertEqual(
            movie["frames"][0], [(1, 10, 20, 100, 50, 0x0000FFFF, 0, 0)]
        )
        self.assertEqual(movie["unsupported"].get("BlendMode2", 0), 0)
        self.assertEqual(movie["approximations"]["BlendMode2LayerAsNormal"], 1)
        placement = movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"][0]
        self.assertNotEqual(placement[1], 1)
        graphic = movie["v14_data"]["graphics"][placement[1]]
        self.assertEqual((graphic[5], graphic[6]), (0, 0))
        self.assertEqual(graphic[4], 0x0000FFFF)

    def test_renders_placeobject3_blur_as_padded_bitmap(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_blur_filter())
        depth, x, y, width, height, color, bitmap_id, bitmap_format = movie["frames"][0][0]
        self.assertEqual((depth, x, y, width, height, color, bitmap_format),
                         (1, 6, 18, 108, 54, 0xFFFFFFFF, 1))
        asset = movie["bitmap_assets"][bitmap_id]
        with Image.open(io.BytesIO(asset["data"])) as image:
            self.assertEqual(image.size, (108, 54))
            self.assertEqual(image.getpixel((image.width // 2, image.height // 2)),
                             (255, 0, 0, 255))
        placement = movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"][0]
        graphic = movie["v14_data"]["graphics"][placement[1]]
        self.assertEqual((graphic[5], graphic[6]), (1, 1))
        self.assertNotEqual(placement[1], 1)
        self.assertIn(graphic[7], collect_bitmap_assets_used(movie))

    def test_scales_flattened_blur_radii_with_placement_transform(self):
        movie = parse_swf(make_swf_with_blur_filter(scale=2))
        _depth, x, y, width, height, _color, _bitmap_id, bitmap_format = movie["frames"][0][0]
        self.assertEqual((x, y, width, height, bitmap_format), (2, 16, 216, 108, 1))

    def test_renders_placeobject3_convolution_filter(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_convolution_filter())
        _depth, _x, _y, _width, _height, _color, bitmap_id, bitmap_format = movie["frames"][0][0]
        self.assertNotEqual(bitmap_id, 0)
        self.assertEqual(bitmap_format, 1)
        self.assertEqual(movie["approximations"]["ConvolutionFilterApplied"], 1)
        with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
            self.assertEqual(image.getpixel((image.width // 2, image.height // 2)),
                             (255, 20, 20, 255))
        placement = movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"][0]
        self.assertNotEqual(placement[1], 1)
        self.assertEqual(movie["v14_data"]["graphics"][placement[1]][5], 1)

    def test_convolution_filter_uses_default_color_outside_bitmap(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_convolution_filter(
            matrix_x=2, kernel=(1.0, 0.0), bias=0.0,
            default_color=(0, 255, 0, 255),
        ))
        bitmap_id = movie["frames"][0][0][6]
        with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
            self.assertEqual(image.getpixel((0, image.height // 2)), (0, 255, 0, 255))
            self.assertEqual(image.getpixel((1, image.height // 2)), (255, 0, 0, 255))

    def test_renders_placeobject3_bevel_filter(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_bevel_filter())
        _depth, x, y, width, height, _color, bitmap_id, bitmap_format = movie["frames"][0][0]
        self.assertEqual((x, y, width, height, bitmap_format), (4, 18, 112, 54, 1))
        self.assertEqual(movie["approximations"]["BevelFilterApplied"], 1)
        with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
            self.assertEqual(image.getpixel((image.width // 2, image.height // 2)),
                             (255, 0, 0, 255))
            self.assertGreater(image.getpixel((1, image.height // 2))[3], 0)
        placement = movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"][0]
        self.assertNotEqual(placement[1], 1)

    def test_renders_placeobject3_gradient_glow_and_bevel_filters(self):
        from PIL import Image

        for filter_id in (4, 7):
            with self.subTest(filter_id=filter_id):
                movie = parse_swf(make_swf_with_gradient_filter(filter_id))
                _depth, x, y, width, height, _color, bitmap_id, bitmap_format = movie["frames"][0][0]
                self.assertEqual((x, y, width, height, bitmap_format), (4, 18, 112, 54, 1))
                with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
                    self.assertEqual(image.getpixel((image.width // 2, image.height // 2)),
                                     (255, 0, 0, 255))
                    self.assertGreater(image.getchannel("A").crop((0, 0, 6, image.height)).getbbox()[2], 0)
                counter = "GradientBevelFilterApplied" if filter_id == 7 else "GradientGlowFilterApplied"
                self.assertEqual(movie["approximations"][counter], 1)
                placement = movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"][0]
                self.assertNotEqual(placement[1], 1)

    def test_bakes_multiply_blend_mode_for_root_frame_shapes(self):
        from PIL import Image

        expected = {
            3: (0, 0, 0, 255), 4: (255, 0, 255, 255),
            5: (255, 0, 255, 255), 6: (0, 0, 0, 255),
            7: (255, 0, 255, 255), 8: (255, 0, 255, 255),
            9: (0, 0, 255, 255), 10: (255, 255, 0, 255),
            11: (0, 0, 255, 255), 12: (0, 0, 255, 0),
            13: (0, 0, 255, 255), 14: (255, 0, 0, 255),
        }
        for blend_mode, expected_pixel in expected.items():
            with self.subTest(blend_mode=blend_mode):
                movie = parse_swf(make_swf_with_multiply_blend_mode(blend_mode))
                self.assertEqual(len(movie["frames"][0]), 1)
                bitmap_id = movie["frames"][0][0][6]
                self.assertNotEqual(bitmap_id, 0)
                self.assertEqual(movie["approximations"][f"BlendMode{blend_mode}Baked"], 1)
                self.assertNotIn(f"BlendMode{blend_mode}", movie["unsupported"])
                self.assertNotIn("BlendModes", movie["unsupported"])
                with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
                    self.assertEqual(image.getpixel((image.width // 2, image.height // 2)),
                                     expected_pixel)

    def test_bakes_blend_mode_within_one_nested_clip_context(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_multiply_blend_mode(nested=True))
        self.assertEqual(len(movie["frames"][0]), 1)
        self.assertEqual(movie["rectangle_contexts"][0], [1])
        bitmap_id = movie["frames"][0][0][6]
        self.assertEqual(movie["approximations"]["BlendMode3Baked"], 1)
        with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
            self.assertEqual(image.getpixel((image.width // 2, image.height // 2)),
                             (0, 0, 0, 255))

    def test_bakes_blur_filter_over_a_single_context_clip_group(self):
        movie = parse_swf(make_swf_with_group_blur_filter())
        self.assertEqual(len(movie["frames"][0]), 1)
        _depth, x, y, width, height, _color, bitmap_id, bitmap_format = movie["frames"][0][0]
        self.assertEqual((x, y, width, height, bitmap_format), (6, 18, 208, 54, 1))
        self.assertEqual(movie["approximations"]["GroupFiltersBaked"], 1)
        self.assertEqual(movie["rectangle_contexts"][0], [1])

    def test_renders_placeobject3_glow_filter(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_glow_filter())
        _depth, x, y, width, height, _color, bitmap_id, _bitmap_format = movie["frames"][0][0]
        self.assertEqual((x, y, width, height), (6, 18, 108, 54))
        with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
            self.assertEqual(image.getpixel((image.width // 2, image.height // 2)),
                             (255, 0, 0, 255))
            self.assertGreater(image.getpixel((1, image.height // 2))[3], 0)
        placement = movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"][0]
        self.assertNotEqual(placement[1], 1)

    def test_renders_placeobject3_drop_shadow_filter(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_drop_shadow_filter())
        _depth, x, y, width, height, _color, bitmap_id, _bitmap_format = movie["frames"][0][0]
        self.assertEqual((x, y, width, height), (2, 18, 116, 54))
        with Image.open(io.BytesIO(movie["bitmap_assets"][bitmap_id]["data"])) as image:
            self.assertEqual(image.getpixel((image.width // 2, image.height // 2)),
                             (255, 0, 0, 255))
            self.assertGreater(image.getpixel((image.width - 1, image.height // 2))[3], 0)
        placement = movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"][0]
        self.assertNotEqual(placement[1], 1)

    def test_preserves_swf_versions_one_through_ten_in_timeline(self):
        for swf_version in range(1, 11):
            with self.subTest(swf_version=swf_version):
                movie = parse_swf(make_swf(swf_version=swf_version))
                encoded = encode_timeline(movie)
                self.assertEqual(movie["version"], swf_version)
                self.assertEqual(encoded[18], swf_version)

    def test_edit_text_focus_flags_are_preserved(self):
        read_only_payload = (
            struct.pack("<H", 3) + b"\x00" + bytes((0x08, 0x10)) + b"\x00"
        )
        read_only_edit_text = rasterize_edit_text(read_only_payload, 10)
        self.assertIsNotNone(read_only_edit_text)
        self.assertTrue(read_only_edit_text["no_select"])
        self.assertTrue(read_only_edit_text["read_only"])
        self.assertFalse(read_only_edit_text["password"])

        password_payload = (
            struct.pack("<H", 4) + b"\x00" + bytes((0x10, 0x10)) + b"\x00"
        )
        password_edit_text = rasterize_edit_text(password_payload, 10)
        self.assertIsNotNone(password_edit_text)
        self.assertTrue(password_edit_text["no_select"])
        self.assertFalse(password_edit_text["read_only"])
        self.assertTrue(password_edit_text["password"])

        movie = parse_swf(make_swf())
        movie["v14_data"]["edit_texts"][3] = read_only_edit_text
        movie["v14_data"]["edit_texts"][4] = password_edit_text
        encoded = encode_timeline(movie)
        read_only_record = struct.pack(
            "<HiiiifIBBH", 3, 0, 0, 0, 0, read_only_edit_text["font_height"],
            read_only_edit_text["color_rgba"], read_only_edit_text["align"], 8 | 16, 0,
        )
        password_record = struct.pack(
            "<HiiiifIBBH", 4, 0, 0, 0, 0, password_edit_text["font_height"],
            password_edit_text["color_rgba"], password_edit_text["align"], 8 | 32, 0,
        )
        self.assertIn(read_only_record, encoded)
        self.assertIn(password_record, encoded)

    def test_edit_text_font_family_and_leading_are_encoded_in_v18(self):
        font_name = b"Custom Family"
        font_name_tag = struct.pack("<H", 7) + font_name + b"\0Copyright\0"
        edit_text = (
            struct.pack("<H", 21) + rect(0, 2000, 0, 600) +
            bytes((0x85, 0x20)) + struct.pack("<HH", 7, 320) +
            bytes((0, 0, 0, 255)) + b"\0" +
            struct.pack("<HHHh", 0, 0, 0, 25) +
            b"username\0Player\0"
        )
        body = (
            rect(0, 4000, 0, 2400) + struct.pack("<HH", 30 * 256, 1) +
            tag(88, font_name_tag) + tag(37, edit_text) + tag(1) + tag(0)
        )
        swf = b"FWS\x09" + struct.pack("<I", len(body) + 8) + body

        movie = parse_swf(swf)
        field = movie["v14_data"]["edit_texts"][21]
        self.assertEqual(field["variable"], "username")
        self.assertEqual(field["font_face"], "Custom Family")
        self.assertEqual(field["leading"], 1.25)
        self.assertIn("P", movie["font_characters"])
        self.assertNotIn("EditTextVariableBinding", movie["unsupported"])
        encoded = encode_timeline(movie)
        self.assertEqual(struct.unpack_from("<H", encoded, 4)[0], FORMAT_VERSION)
        self.assertIn(b"username", encoded)
        self.assertIn(struct.pack("<fH", 1.25, len(font_name)) + font_name, encoded)

    def test_empty_variable_bound_edit_text_is_kept_for_runtime(self):
        edit_text = struct.pack("<H", 22) + rect(0, 2000, 0, 600) + b"\0\0playerName\0"
        placement = struct.pack("<BH", 0x06, 1) + struct.pack("<H", 22) + matrix(200, 400)
        body = (
            rect(0, 4000, 0, 2400) + struct.pack("<HH", 30 * 256, 1) +
            tag(37, edit_text) + tag(26, placement) + tag(1) + tag(0)
        )
        swf = b"FWS\x09" + struct.pack("<I", len(body) + 8) + body

        movie = parse_swf(swf)
        field = movie["v14_data"]["edit_texts"][22]
        self.assertFalse(field["image"])
        self.assertEqual(field["variable"], "playerName")
        self.assertNotIn("EditTextWithoutInitialValue", movie["unsupported"])
        self.assertNotIn("EditTextVariableBinding", movie["unsupported"])
        self.assertNotIn("EditTextWithEmptyInitialValueNotRendered", movie["unsupported"])
        root = next(
            sprite for sprite in movie["v14_data"]["sprite_defs"]
            if sprite["character_id"] == 0
        )
        self.assertTrue(any(placement[2] == 4 for placement in root["frames"][0]["placements"]))
        self.assertIn(b"playerName", encode_timeline(movie))

    def test_define_font2_name_strips_swf_terminator(self):
        font_name = b"LilyUPC\0"
        payload = struct.pack("<HBBB", 42, 0, 0, len(font_name)) + font_name
        self.assertEqual(parse_define_font2_name(payload, 8), (42, "LilyUPC"))

    def test_edit_text_font_lookup_uses_family_not_filename(self):
        with tempfile.TemporaryDirectory() as temp_dir:
            custom_font = Path(temp_dir) / "renamed-custom-font.ttf"
            custom_font.touch()
            with patch("PIL.ImageFont.truetype") as load_font:
                load_font.return_value.getname.return_value = ("Custom Family", "Regular")
                _font_family_index.cache_clear()
                try:
                    self.assertEqual(
                        _find_edit_text_font("Custom Family", Path(temp_dir)),
                        custom_font,
                    )
                finally:
                    _font_family_index.cache_clear()

    def test_edit_text_font_lookup_uses_installed_windows_family(self):
        windows_fonts = Path(os.environ.get("WINDIR", r"C:\Windows")) / "Fonts"
        system_font = windows_fonts / "arial.ttf"
        if not system_font.is_file():
            self.skipTest("Arial TTF is unavailable for the system-font fixture")
        self.assertEqual(_find_edit_text_font("Arial", None), system_font)

    def test_font_pack_manifest_and_aliases_resolve_to_bundled_files(self):
        families = _font_pack_families()
        aliases = _font_pack_aliases()
        self.assertGreaterEqual(len(families), 30)
        self.assertTrue(all(path.is_file() for path in families.values()))
        self.assertTrue(all(source.casefold() in families for source in aliases.values()))
        expected = families["luckiest guy"]
        self.assertEqual(_find_edit_text_font("Akbar", None), expected)

    def test_font_whitelist_keeps_unicode_bmp_glyphs_and_common_latin(self):
        codepoints = font_codepoints_from_bytes("café 中文 🙂".encode("utf-8") + b"\xff")
        self.assertIn(ord("é"), codepoints)
        self.assertIn(ord("中"), codepoints)
        self.assertIn(ord("A"), codepoints)
        self.assertIn(ord("’"), codepoints)
        self.assertIn(ord("€"), codepoints)
        self.assertNotIn(ord("🙂"), codepoints)
        import zlib
        cws_payload = b"CWS\x0a\x00\x00\x00\x00" + zlib.compress("日本語".encode("utf-8"))
        cws_codepoints = font_codepoints_from_bytes(cws_payload)
        self.assertIn(ord("日"), cws_codepoints)
        with tempfile.TemporaryDirectory() as temp_dir:
            output = Path(temp_dir) / "font-whitelist.txt"
            write_font_whitelist("中", output)
            self.assertIn(str(ord("中")), output.read_text(encoding="ascii").split())

    def test_static_single_line_edit_text_fits_its_field(self):
        from PIL import ImageFont

        font_path = Path(os.environ.get("WINDIR", r"C:\Windows")) / "Fonts" / "arial.ttf"
        labels = (("View Controls", 213, 47, 45), ("Click here to Start!", 175, 33, 30))
        for character_id, (text, width, height, font_height) in enumerate(labels, start=30):
            with self.subTest(text=text):
                payload = (
                    struct.pack("<H", character_id) +
                    rect(0, width * 20, 0, height * 20) +
                    bytes((0xE9, 0)) +
                    struct.pack("<HH", 1, font_height * 20) +
                    b"\0" + text.encode("utf-8") + b"\0"
                )
                field = rasterize_edit_text(payload, 10)
                self.assertIsNotNone(field)
                self.assertEqual(field["initial_text"], text)
                self.assertLess(field["font_height"], font_height)
                fitted_font = ImageFont.truetype(str(font_path), int(field["font_height"]))
                bounds = fitted_font.getbbox(text)
                self.assertLessEqual(bounds[2] - bounds[0], int(width * 0.85))
                self.assertLessEqual(field["font_height"] * 1.2, height - 1)

        editable_payload = (
            struct.pack("<H", 32) + rect(0, 213 * 20, 0, 47 * 20) +
            bytes((0xE1, 0)) + struct.pack("<HH", 1, 45 * 20) +
            b"\0View Controls\0"
        )
        editable_field = rasterize_edit_text(editable_payload, 10)
        self.assertIsNotNone(editable_field)
        self.assertEqual(editable_field["font_height"], 45.0)

    def test_static_text_respects_swf_glyph_advances(self):
        from PIL import Image

        payload = (
            struct.pack("<H", 1)
            + rect(0, 600, 0, 800)
            + matrix(0, 0)
            + bytes((2, 8, 0x8F))
            + struct.pack("<H", 1)
            + b"\x00\x00\x00"
            + struct.pack("<hhH", 0, 400, 400)
            + bytes((4,))
            + pack_bits([
                pair for glyph in range(4)
                for pair in ((glyph, 2), (100, 8))
            ])
            + b"\x00"
        )
        text_asset = rasterize_define_text(payload, {1: ["W"] * 4})

        self.assertIsNotNone(text_asset)
        self.assertEqual(text_asset["initial_text"], "WWWW")
        with Image.open(io.BytesIO(text_asset["data"])) as image:
            alpha_bounds = image.getchannel("A").getbbox()
            self.assertIsNotNone(alpha_bounds)
            self.assertLessEqual(alpha_bounds[2], 22)

    def test_static_text_uses_swf_font_family(self):
        payload = (
            struct.pack("<H", 1)
            + rect(0, 600, 0, 800)
            + matrix(0, 0)
            + bytes((2, 8, 0x8F))
            + struct.pack("<H", 7)
            + b"\x00\x00\x00"
            + struct.pack("<hhH", 0, 400, 400)
            + bytes((1,))
            + pack_bits([(0, 2), (100, 8)])
            + b"\x00"
        )
        with patch("tools.swf2f3d._find_edit_text_font") as find_font:
            find_font.return_value = None
            rasterize_define_text(
                payload, {7: ["A"]}, font_names={7: "Custom Family"},
                font_dir=Path("custom-fonts"),
            )

        self.assertEqual(
            find_font.call_args_list[0].args, ("Custom Family", Path("custom-fonts"))
        )

    def test_static_text_applies_text_matrix_translation_and_baseline(self):
        from PIL import Image

        text = "Main Menu"
        advances = (305, 199, 80, 198, 142, 305, 191, 198, 200)

        def make_payload(translate_x):
            return (
                struct.pack("<H", 1)
                + rect(420, 2593, 4, 445)
                + matrix(translate_x, 0)
                + bytes((4, 10, 0x8F))
                + struct.pack("<H", 1)
                + b"\x00\x00\x00"
                + struct.pack("<hhH", 0, 420, 600)
                + bytes((len(text),))
                + pack_bits([
                    pair for glyph_index, advance in enumerate(advances)
                    for pair in ((glyph_index, 4), (advance, 10))
                ])
                + b"\x00"
            )

        glyphs = rasterize_define_text(make_payload(0), {1: list(text)})
        translated = rasterize_define_text(make_payload(400), {1: list(text)})
        with Image.open(io.BytesIO(glyphs["data"])) as image:
            unshifted_bounds = image.getchannel("A").getbbox()
        with Image.open(io.BytesIO(translated["data"])) as image:
            translated_bounds = image.getchannel("A").getbbox()

        self.assertEqual(translated["initial_text"], text)
        self.assertGreater(translated_bounds[2], unshifted_bounds[2] + 15)
        self.assertLess(translated_bounds[1], 5)

    def test_static_text_defaults_omitted_y_offset_to_baseline_zero(self):
        from PIL import Image

        # y_min = -400..40, omitted y_offset (flags = 0x8D: font+color+x_offset, no y_offset)
        payload = (
            struct.pack("<H", 1)
            + rect(0, 600, -400, 100)
            + matrix(0, 0)
            + bytes((2, 8, 0x8D))
            + struct.pack("<H", 1)
            + b"\x00\x00\x00"
            + struct.pack("<hH", 0, 320)
            + bytes((2,))
            + pack_bits([(0, 2), (200, 8), (1, 2), (200, 8)])
            + b"\x00"
        )
        text_asset = rasterize_define_text(payload, {1: ["A", "B"]})

        self.assertIsNotNone(text_asset)
        with Image.open(io.BytesIO(text_asset["data"])) as image:
            alpha_bounds = image.getchannel("A").getbbox()
            self.assertIsNotNone(alpha_bounds)
            self.assertGreater(alpha_bounds[3] - alpha_bounds[1], 4)

    def test_converts_safe_root_timeline_actions_to_current_f3dt(self):
        action_script = bytes((0x07, 0x81, 2, 0, 0, 0, 0))
        movie = parse_swf(make_swf(action_script=action_script))

        self.assertEqual(
            movie["action_scripts"], [[(action_script, True)]]
        )
        self.assertEqual(movie["action_opcode_counts"], {"Stop": 1, "GotoFrame": 1})
        self.assertEqual(movie["root_executable_commands"], 2)
        encoded = encode_timeline(movie)
        self.assertEqual(struct.unpack_from("<H", encoded, 4)[0], FORMAT_VERSION)
        self.assertIn(action_script, encoded)

    def test_accepts_callmethod_action_script(self):
        action_script = bytes((0x52, 0x07, 0))
        movie = parse_swf(make_swf(action_script=action_script))

        self.assertEqual(movie["action_scripts"], [[(action_script, True)]])
        self.assertEqual(movie["root_executable_commands"], 2)
        self.assertEqual(movie["action_scripts_skipped"], 0)
        self.assertNotIn("CallMethod", movie["unsupported_action_opcodes"])
        encoded = encode_timeline(movie)
        self.assertIn(action_script, encoded)

    def test_accepts_all_previously_missing_valid_avm1_actions(self):
        # 0x08 ToggleQuality, 0x0F Less, 0x45 TargetPath, 0x89 StrictMode.
        action_script = bytes((
            0x08,
            0x0F,
            0x45,
            0x89, 1, 0, 1,
            0,
        ))
        movie = parse_swf(make_swf(action_script=action_script))

        self.assertEqual(movie["action_scripts"], [[(action_script, True)]])
        self.assertEqual(movie["action_scripts_skipped"], 0)
        self.assertEqual(
            movie["action_opcode_counts"],
            {"ToggleQuality": 1, "Less": 1, "TargetPath": 1, "StrictMode": 1},
        )

    def test_accepts_each_supported_avm1_opcode_with_minimal_valid_operands(self):
        self.assertEqual(AVM1_SUPPORTED_ACTIONS, set(AVM1_ACTION_NAMES))

        for opcode in sorted(AVM1_SUPPORTED_ACTIONS):
            with self.subTest(opcode=f"0x{opcode:02X}"):
                if opcode < 0x80:
                    self.assertIn(opcode, AVM1_SIMPLE_ACTIONS)
                    action = bytes((opcode,))
                else:
                    operand = AVM1_MINIMAL_LONG_OPERANDS.get(opcode, b"")
                    action = bytes((opcode,)) + struct.pack("<H", len(operand)) + operand
                action += b"\x00"

                movie = parse_swf(make_swf(action_script=action))

                self.assertEqual(movie["action_scripts"], [[(action, True)]])
                self.assertEqual(movie["action_opcode_counts"][AVM1_ACTION_NAMES[opcode]], 1)

    def test_rejects_malformed_operands_for_each_supported_long_avm1_opcode(self):
        long_opcodes = sorted(opcode for opcode in AVM1_SUPPORTED_ACTIONS if opcode >= 0x80)
        self.assertEqual(len(long_opcodes), 19)

        for opcode in long_opcodes:
            with self.subTest(opcode=f"0x{opcode:02X}"):
                operand = AVM1_MINIMAL_LONG_OPERANDS.get(opcode, b"") + b"\x00"
                action = (
                    bytes((opcode,))
                    + struct.pack("<H", len(operand))
                    + operand
                    + b"\x00"
                )
                with self.assertRaises(SWFError):
                    parse_swf(make_swf(action_script=action))

    def test_rejects_malformed_strict_mode_action(self):
        action_script = bytes((0x89, 2, 0, 1, 0, 0))
        with self.assertRaises(ValueError):
            parse_swf(make_swf(action_script=action_script))

    def test_skips_action_script_with_unsupported_opcode(self):
        action_script = bytes((0x5D, 0))
        movie = parse_swf(make_swf(action_script=action_script))

        self.assertEqual(movie["action_scripts"], [[(action_script, False)]])
        self.assertEqual(movie["root_executable_commands"], 0)
        self.assertEqual(movie["action_scripts_skipped"], 1)
        self.assertEqual(movie["unsupported_action_opcodes"]["0x5D"], 1)

    def test_accepts_basic_avm1_stack_variable_and_branch_actions(self):
        action_script = bytes((
            0x96, 3, 0, 0, ord("x"), 0,
            0x96, 5, 0, 7, 1, 0, 0, 0,
            0x1D, 0x96, 3, 0, 0, ord("x"), 0, 0x1C,
            0x96, 5, 0, 7, 1, 0, 0, 0, 0x49,
            0x9D, 2, 0, 0, 0, 0,
        ))
        movie = parse_swf(make_swf(action_script=action_script))

        self.assertEqual(movie["action_scripts"], [[(action_script, True)]])
        self.assertEqual(movie["root_executable_commands"], 8)

    def test_accepts_avm1_registers_and_flash_double_encoding(self):
        double_bytes = struct.pack("<II", 0x3FF80000, 0)
        action_script = (
            bytes((0x96, 2, 0, 4, 3, 0x87, 1, 0, 3, 0x96, 9, 0, 6))
            + double_bytes
            + bytes((0x17, 0))
        )
        movie = parse_swf(make_swf(action_script=action_script))

        self.assertEqual(movie["action_scripts"], [[(action_script, True)]])
        self.assertEqual(movie["root_executable_commands"], 4)

    def test_accepts_avm1_object_and_member_action_opcodes(self):
        action_script = bytes((0x43, 0x42, 0x4E, 0x4F, 0))
        movie = parse_swf(make_swf(action_script=action_script))

        self.assertEqual(movie["action_scripts"], [[(action_script, True)]])
        self.assertEqual(movie["root_executable_commands"], 4)

    def test_reports_branch_that_does_not_target_an_action_boundary(self):
        action_script = bytes((0x99, 2, 0, 2, 0, 0x07, 0))
        movie = parse_swf(make_swf(action_script=action_script))

        self.assertEqual(movie["action_scripts"], [[(action_script, False)]])
        self.assertEqual(
            movie["unsupported_action_opcodes"]["InvalidBranchTarget"], 1
        )

    def test_accepts_concatenated_action_segments_after_action_end(self):
        action_script = bytes((0x07, 0, 0x06, 0))
        movie = parse_swf(make_swf(action_script=action_script))

        self.assertEqual(movie["action_scripts"], [[(action_script, True)]])
        self.assertEqual(movie["root_executable_commands"], 2)

    def test_skips_goto_frame_actions_outside_the_root_timeline(self):
        action_script = bytes((0x81, 2, 0, 1, 0, 0))
        movie = parse_swf(make_swf(action_script=action_script))

        self.assertEqual(movie["action_scripts"], [[(action_script, False)]])
        self.assertEqual(movie["root_executable_commands"], 0)
        self.assertEqual(movie["unsupported"]["GotoFrameOutsideRootTimeline"], 1)

    def test_converts_set_background_color_into_frame_data(self):
        movie = parse_swf(
            make_swf(background_color=(0x12, 0x34, 0x56))
        )

        self.assertEqual(movie["backgrounds"], [0x123456FF])
        encoded = encode_timeline(movie)
        self.assertIn(struct.pack("<I", 0x123456FF), encoded)

    def test_decodes_uncompressed_sound_and_places_start_event(self):
        sound_id = 5
        sound_data = struct.pack("<HBI", sound_id, 0x3E, 2) + b"\x00\x00\xff\x7f"
        sound_info = struct.pack("<HB", sound_id, 0)
        tags = tag(14, sound_data) + tag(15, sound_info) + tag(1) + tag(0)
        stage = rect(0, 4000, 0, 2400)
        body = stage + struct.pack("<HH", 30 * 256, 1) + tags
        swf = b"FWS\x09" + struct.pack("<I", len(body) + 8) + body

        movie = parse_swf(swf)
        sound = movie["sounds"][sound_id]
        wav_bytes = convert_sound_to_wav(sound, None)

        self.assertEqual(movie["frame_sounds"], [[(sound_id, 0, 1)]])
        self.assertEqual(
            struct.unpack_from("<H", encode_timeline(movie), 4)[0],
            FORMAT_VERSION,
        )
        with wave.open(io.BytesIO(wav_bytes), "rb") as wav:
            self.assertEqual((wav.getnchannels(), wav.getframerate()), (1, 44100))
            self.assertEqual((wav.getsampwidth(), wav.getnframes()), (2, 2))

    def test_expands_eight_bit_pcm_to_signed_sixteen_bit_wav(self):
        for sound_format in (0, 3):
            sound = {
                "format": sound_format,
                "sample_rate": 44100,
                "channels": 1,
                "sample_width": 1,
                "sample_count": 2,
                "data": b"\x00\xff",
            }

            with wave.open(io.BytesIO(convert_sound_to_wav(sound, None)), "rb") as wav:
                self.assertEqual(wav.getsampwidth(), 2)
                self.assertEqual(wav.readframes(2), b"\x00\x80\x00\x7f")

    def test_decodes_uncompressed_sound_stream_block_to_frame_sound(self):
        stream_flags = (3 << 2) | 2
        tags = (
            tag(18, b"\x00" + bytes((stream_flags,)) + struct.pack("<H", 2))
            + tag(19, b"\x00\x00\xff\x7f")
            + tag(1)
            + tag(0)
        )
        stage = rect(0, 4000, 0, 2400)
        body = stage + struct.pack("<HH", 30 * 256, 1) + tags
        movie = parse_swf(b"FWS\x09" + struct.pack("<I", len(body) + 8) + body)
        stream_sound_id = movie["frame_sounds"][0][0][0]
        sound = movie["sounds"][stream_sound_id]

        self.assertEqual(sound["format"], 0)
        with wave.open(io.BytesIO(convert_sound_to_wav(sound, None)), "rb") as wav:
            self.assertEqual((wav.getframerate(), wav.getnframes()), (44100, 2))
            self.assertEqual(wav.readframes(2), b"\x00\x00\xff\x7f")

    def test_joins_stream_blocks_into_continuous_timeline_audio(self):
        stream_flags = (3 << 2) | 2
        tags = (
            tag(18, b"\x00" + bytes((stream_flags,)) + struct.pack("<H", 2))
            + tag(19, struct.pack("<2h", 100, 200))
            + tag(1)
            + tag(19, struct.pack("<2h", 300, 400))
            + tag(1)
            + tag(0)
        )
        stage = rect(0, 4000, 0, 2400)
        body = stage + struct.pack("<HH", 30 * 256, 2) + tags
        movie = parse_swf(b"FWS\x09" + struct.pack("<I", len(body) + 8) + body)
        stream_sound_id = movie["frame_sounds"][0][0][0]
        self.assertEqual(movie["frame_sounds"], [[(stream_sound_id, 0, 1)], []])

        with wave.open(
            io.BytesIO(convert_sound_to_wav(movie["sounds"][stream_sound_id], None)),
            "rb",
        ) as wav:
            self.assertEqual(wav.getnframes(), 4)
            self.assertEqual(struct.unpack("<4h", wav.readframes(4)), (100, 200, 300, 400))

    def test_decodes_adpcm_sound_stream_block_to_frame_sound(self):
        stream_flags = (1 << 4) | (3 << 2) | 2
        tags = (
            tag(18, b"\x00" + bytes((stream_flags,)) + struct.pack("<H", 1))
            + tag(19, b"\x00\x00\x00")
            + tag(1)
            + tag(0)
        )
        stage = rect(0, 4000, 0, 2400)
        body = stage + struct.pack("<HH", 30 * 256, 1) + tags
        movie = parse_swf(b"FWS\x09" + struct.pack("<I", len(body) + 8) + body)
        stream_sound_id = movie["frame_sounds"][0][0][0]
        sound = movie["sounds"][stream_sound_id]

        self.assertEqual(sound["format"], 1)
        with wave.open(io.BytesIO(convert_sound_to_wav(sound, None)), "rb") as wav:
            self.assertEqual((wav.getnchannels(), wav.getframerate(), wav.getnframes()),
                             (1, 44100, 1))

    def test_preserves_mp3_stream_block_sample_count_and_seek(self):
        stream_flags = (2 << 4) | (3 << 2) | 2
        head = b"\x00" + bytes((stream_flags,)) + struct.pack("<HH", 1152, 0)
        block = struct.pack("<Hh", 64, -12) + b"\xff\xfb\x90\x64"
        tags = tag(18, head) + tag(19, block) + tag(1) + tag(0)
        stage = rect(0, 4000, 0, 2400)
        body = stage + struct.pack("<HH", 30 * 256, 1) + tags
        movie = parse_swf(b"FWS\x09" + struct.pack("<I", len(body) + 8) + body)
        stream_sound_id = movie["frame_sounds"][0][0][0]
        sound = movie["sounds"][stream_sound_id]

        self.assertEqual((sound["format"], sound["sample_count"],
                          sound["mp3_seek_samples"]),
                         (2, 64, -12))
        self.assertEqual(sound["data"], b"\xff\xfb\x90\x64")

    def test_sound_in_out_points_and_envelope_are_baked_into_event_asset(self):
        sound_id = 5
        pcm = struct.pack("<4h", 0, 1000, 2000, 3000)
        define_sound = struct.pack("<HBI", sound_id, 0x3E, 4) + pcm
        envelope = (
            struct.pack("<IHH", 1, 0, 0)
            + struct.pack("<IHH", 3, 32768, 32768)
        )
        sound_info = (
            struct.pack("<HBII", sound_id, 0x0B, 1, 4)
            + bytes((2,))
            + envelope
        )
        tags = tag(14, define_sound) + tag(15, sound_info) + tag(1) + tag(0)
        stage = rect(0, 4000, 0, 2400)
        body = stage + struct.pack("<HH", 30 * 256, 1) + tags
        movie = parse_swf(b"FWS\x09" + struct.pack("<I", len(body) + 8) + body)
        self.assertEqual(movie["frame_sounds"][0][0][3]["in_point"], 1)
        self.assertEqual(movie["frame_sounds"][0][0][3]["out_point"], 4)

        with tempfile.TemporaryDirectory() as output:
            export_audio_assets(movie, Path(output))
            event_sound_id = movie["frame_sounds"][0][0][0]
            with wave.open(
                str(Path(output) / "sounds" / f"{event_sound_id}.wav"), "rb"
            ) as wav:
                self.assertEqual(wav.getnframes(), 3)
                self.assertEqual(struct.unpack("<3h", wav.readframes(3)), (0, 1000, 3000))
            self.assertTrue(encode_timeline(movie).startswith(b"F3DT"))

    def test_preserves_start_sound_loop_count_and_no_multiple_flag(self):
        sound_id = 5
        sound_data = struct.pack("<HBI", sound_id, 0x3E, 1) + b"\x00\x00"
        sound_info = struct.pack("<HBH", sound_id, 0x14, 4)
        tags = tag(14, sound_data) + tag(15, sound_info) + tag(1) + tag(0)
        stage = rect(0, 4000, 0, 2400)
        body = stage + struct.pack("<HH", 30 * 256, 1) + tags
        swf = b"FWS\x09" + struct.pack("<I", len(body) + 8) + body

        movie = parse_swf(swf)
        self.assertEqual(movie["frame_sounds"], [[(sound_id, 2, 4)]])
        encoded = encode_timeline(movie)
        sound_marker = struct.pack("<HBH", sound_id, 2, 4)
        self.assertIn(sound_marker, encoded)

    def test_decodes_nellymoser_flv_and_trims_padding(self):
        sound = {
            "character_id": 12,
            "format": 6,
            "sample_rate": 44100,
            "channels": 1,
            "sample_count": 100,
            "data": b"\x55" * 64,
        }
        decoded_pcm = bytes(256 * 2)
        fake_result = subprocess.CompletedProcess(
            args=["ffmpeg"], returncode=0, stdout=decoded_pcm, stderr=b""
        )

        with patch(
            "tools.swf2f3d.subprocess.run",
            return_value=fake_result,
        ) as run_ffmpeg:
            wav_bytes = convert_sound_to_wav(sound, "ffmpeg")

        flv_data = run_ffmpeg.call_args.kwargs["input"]
        self.assertTrue(flv_data.startswith(b"FLV\x01\x04\x00\x00\x00\x09\x00\x00\x00\x00"))
        self.assertEqual(flv_data[24], 0x6E)
        with wave.open(io.BytesIO(wav_bytes), "rb") as wav:
            self.assertEqual((wav.getframerate(), wav.getnframes()), (44100, 100))

    def test_drops_unsupported_and_undefined_sound_events_with_report(self):
        movie = {
            "sounds": {
                5: {
                    "format": 99,
                    "sample_rate": 44100,
                    "channels": 1,
                    "sample_count": 1,
                    "data": b"\x00",
                }
            },
            "frame_sounds": [[(5, 0, 1), (6, 0, 1)]],
        }
        with tempfile.TemporaryDirectory() as output:
            export_audio_assets(movie, Path(output))

        self.assertEqual(movie["frame_sounds"], [[]])
        self.assertEqual(movie["audio_unsupported"]["unknown-format-99"], 1)
        self.assertEqual(movie["audio_unsupported"]["UnavailableSoundReferences"], 1)
        self.assertEqual(movie["audio_unsupported"]["UndefinedSoundReferences"], 1)

    def test_reads_cws_and_reports_unimplemented_actionscript(self):
        movie = parse_swf(make_swf(compressed=True, include_as3=True))

        self.assertEqual(movie["script_tags"], 1)
        self.assertEqual(movie["unsupported"]["DoABC"], 1)
        self.assertEqual(len(movie["frames"]), 1)

    def test_flattens_nested_sprite_frames_with_parent_transforms(self):
        movie = parse_swf(make_swf_with_nested_sprite())

        self.assertEqual(len(movie["frames"]), 2)
        self.assertEqual(
            movie["frames"],
            [
                [(1, 60, 20, 100, 50, 0xFF0000FF, 0, 0)],
                [(1, 70, 20, 100, 50, 0xFF0000FF, 0, 0)],
            ],
        )
        self.assertNotIn("DefineSprite", movie["unsupported"])

    def test_inherits_color_transform_through_nested_sprite(self):
        movie = parse_swf(make_swf_with_nested_sprite(color_transform_bytes()))

        self.assertEqual(
            [frame[0][5] for frame in movie["frames"]],
            [0x8914007F, 0x8914007F],
        )

    def test_reads_place_object3_character_matrix_and_class_name(self):
        movie = parse_swf(make_swf_with_place_object3())
        self.assertEqual(
            movie["frames"],
            [[(1, 10, 20, 100, 50, 0xFF0000FF, 0, 0)]],
        )
        self.assertEqual(movie["unsupported"]["ClassBindings"], 1)
        self.assertNotIn("PlaceObject3", movie["unsupported"])

    def test_decodes_jpeg4_bitmap_and_preserves_alpha(self):
        from PIL import Image

        movie = parse_swf(make_swf_with_jpeg4())
        asset = movie["bitmap_assets"][7]
        self.assertEqual(asset["asset_type"], "bitmap")
        self.assertEqual(asset["extension"], "png")
        self.assertEqual(movie["frames"][0][0][6], 7)
        self.assertEqual(movie["unsupported"].get("DefineBitsJPEG4", 0), 0)
        self.assertEqual(movie["approximations"].get("JPEG4DeblockingIgnored", 0), 0)
        with Image.open(io.BytesIO(asset["data"])) as decoded:
            self.assertEqual(decoded.convert("RGBA").tobytes()[3::4],
                             bytes((0, 64, 128, 255)))
        self.assertIn(struct.pack("<H", 7), encode_timeline(movie))

    def test_decodes_png_and_gif_payloads_in_jpeg4_tags(self):
        from PIL import Image

        for image_format in ("PNG", "GIF"):
            with self.subTest(image_format=image_format):
                source = io.BytesIO()
                Image.new("RGBA", (2, 2), (25, 100, 200, 255)).save(
                    source, format=image_format
                )
                image_data = source.getvalue()
                external_alpha = bytes((0, 64, 128, 255)) if image_format == "PNG" else b""
                payload = (
                    struct.pack("<HIH", 7, len(image_data), 0x0080)
                    + image_data
                    + (zlib.compress(external_alpha) if external_alpha else b"")
                )
                place = b"\x06" + struct.pack("<HH", 1, 7) + matrix(200, 400)
                stage = rect(0, 4000, 0, 2400)
                body = (
                    stage + struct.pack("<HH", 30 * 256, 1)
                    + tag(90, payload) + tag(26, place) + tag(1) + tag(0)
                )
                movie = parse_swf(
                    b"FWS\x0A" + struct.pack("<I", len(body) + 8) + body
                )

                asset = movie["bitmap_assets"][7]
                self.assertEqual(asset["extension"], "png")
                self.assertEqual(asset["image_width"], 2)
                with Image.open(io.BytesIO(asset["data"])) as decoded:
                    self.assertEqual(decoded.convert("RGBA").getpixel((0, 0))[:3],
                                     (25, 100, 200))
                    if external_alpha:
                        self.assertEqual(
                            [decoded.getpixel((x, 0))[3] for x in range(2)],
                            [0, 64],
                        )

    def test_decodes_video_frames_to_playable_bitmap_assets(self):
        from PIL import Image

        stream = struct.pack("<HHHHBB", 7, 2, 2, 2, 0, 2)
        place = b"\x06" + struct.pack("<HH", 1, 7) + matrix(200, 400)
        stage = rect(0, 4000, 0, 2400)
        body = (
            stage + struct.pack("<HH", 30 * 256, 2)
            + tag(60, stream) + tag(26, place)
            + tag(61, struct.pack("<HH", 7, 0) + b"\x00")
            + tag(1)
            + tag(61, struct.pack("<HH", 7, 1) + b"\x01")
            + tag(1) + tag(0)
        )
        swf = b"FWS\x0A" + struct.pack("<I", len(body) + 8) + body
        decoded_frames = bytes((255, 0, 0, 255)) * 4 + bytes((0, 255, 0, 255)) * 4
        completed = subprocess.CompletedProcess(
            args=["ffmpeg"], returncode=0, stdout=decoded_frames, stderr=b""
        )

        with patch("tools.swf2f3d.shutil.which", return_value="ffmpeg"), patch(
            "tools.swf2f3d.subprocess.run", return_value=completed
        ) as run_ffmpeg:
            movie = parse_swf(swf)

        self.assertEqual(len(movie["frames"]), 2)
        first_bitmap = movie["frames"][0][0][6]
        second_bitmap = movie["frames"][1][0][6]
        self.assertNotEqual(first_bitmap, second_bitmap)
        self.assertEqual(movie["bitmap_assets"][first_bitmap]["extension"], "png")
        self.assertEqual(movie["bitmap_assets"][second_bitmap]["extension"], "png")
        for character_id, expected_color in (
            (first_bitmap, (255, 0, 0, 255)),
            (second_bitmap, (0, 255, 0, 255)),
        ):
            asset_data = movie["bitmap_assets"][character_id]["data"]
            with Image.open(io.BytesIO(asset_data)) as image:
                self.assertEqual(image.convert("RGBA").getpixel((0, 0)), expected_color)
        self.assertNotIn("DefineVideoStream", movie["unsupported"])
        self.assertNotIn("VideoFrame", movie["unsupported"])
        self.assertIn(b"FLV\x01\x01", run_ffmpeg.call_args.kwargs["input"])
        self.assertEqual(len(movie["v14_data"]["graphics"]), 2)
        encode_timeline(movie)

    def test_resolves_import_assets_from_a_local_exported_bitmap(self):
        from PIL import Image

        encoded_image = io.BytesIO()
        Image.new("RGB", (2, 2), (25, 100, 200)).save(encoded_image, format="JPEG")

        def make_movie(tags):
            body = rect(0, 4000, 0, 2400) + struct.pack("<HH", 30 * 256, 1)
            body += tags + tag(1) + tag(0)
            return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body

        export = struct.pack("<HH", 1, 7) + b"logo\0"
        library = make_movie(
            tag(21, struct.pack("<H", 7) + encoded_image.getvalue())
            + tag(56, export)
        )
        place = b"\x06" + struct.pack("<HH", 1, 42) + matrix(200, 400)
        for import_tag in (57, 71):
            with self.subTest(import_tag=import_tag), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                (root / "library.swf").write_bytes(library)
                import_payload = b"library.swf\0"
                if import_tag == 71:
                    import_payload += b"\x00\x01"
                import_payload += struct.pack("<HH", 1, 42) + b"logo\0"
                main_path = root / "main.swf"
                main_path.write_bytes(
                    make_movie(
                        tag(import_tag, import_payload)
                        + tag(26, place)
                    )
                )

                movie = parse_swf(main_path.read_bytes(), source_path=main_path)
                graphic = movie["v14_data"]["graphics"][42]
                self.assertEqual(graphic[5], 1)
                self.assertIn(graphic[7], movie["bitmap_assets"])
                self.assertIn((42, "logo"), movie["symbol_linkages"])
                self.assertEqual(
                    collect_bitmap_assets_used(movie), {graphic[7]}
                )
                self.assertNotIn("ImportAssets", movie["unsupported"])
                self.assertNotIn("ImportAssets2", movie["unsupported"])
                encode_timeline(movie)

    def test_imports_exported_sound_for_timeline_playback(self):
        def make_movie(tags):
            body = rect(0, 4000, 0, 2400) + struct.pack("<HH", 30 * 256, 1)
            body += tags + tag(1) + tag(0)
            return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body

        sound_id = 7
        local_id = 42
        sound = (
            struct.pack("<HBI", sound_id, 0x0E, 2)
            + b"\x00\x00\xff\x7f"
        )
        export = struct.pack("<HH", 1, sound_id) + b"button_sound\0"
        library = make_movie(tag(14, sound) + tag(56, export))

        for import_tag in (57, 71):
            with self.subTest(import_tag=import_tag), tempfile.TemporaryDirectory() as temp:
                root = Path(temp)
                (root / "library.swf").write_bytes(library)
                import_payload = b"library.swf\0"
                if import_tag == 71:
                    import_payload += b"\x00\x01"
                import_payload += (
                    struct.pack("<HH", 1, local_id) + b"button_sound\0"
                )
                main_path = root / "main.swf"
                main_path.write_bytes(make_movie(
                    tag(import_tag, import_payload)
                    + tag(15, struct.pack("<HB", local_id, 0))
                ))

                movie = parse_swf(main_path.read_bytes(), source_path=main_path)
                self.assertEqual(movie["frame_sounds"], [[(local_id, 0, 1)]])
                self.assertEqual(movie["sounds"][local_id]["character_id"], local_id)
                self.assertEqual(movie["sounds"][local_id]["data"], b"\x00\x00\xff\x7f")

                output_dir = root / "romfs"
                export_audio_assets(movie, output_dir)
                self.assertTrue((output_dir / "sounds" / f"{local_id}.wav").is_file())
                encode_timeline(movie)

    def test_imports_exported_buttons_and_edit_text_fields(self):
        external = {
            "bitmap_assets": {},
            "symbol_linkages": [(10, "button"), (11, "label")],
            "symbols": [],
            "v14_data": {
                "graphics": {5: (0, 2000, 0, 1000, 0xFF0000FF, 0, 0, 0)},
                "edit_texts": {
                    11: {
                        "character_id": 11,
                        "width": 100,
                        "height": 20,
                        "variable": "label",
                        "initial_text": "Ready",
                    },
                },
                "buttons": {
                    10: {
                        "records": [
                            {"state_mask": 1, "character_id": 12, "depth": 1},
                        ],
                        "actions": [],
                    },
                },
                "sprite_defs": [{
                    "character_id": 12,
                    "labels": [],
                    "init_actions": [],
                    "frames": [{
                        "sounds": [],
                        "action_scripts": [],
                        "placements": [
                            (
                                1, 5, 3, (1.0, 0.0, 0.0, 1.0, 0.0, 0.0),
                                ((256, 256, 256, 256), (0, 0, 0, 0)),
                                "", [], 0, 0,
                            ),
                        ],
                    }],
                }],
            },
        }
        movie = parse_swf(make_swf_with_place_object3())
        root_frame = movie["v14_data"]["sprite_defs"][0]["frames"][0]
        identity_transform = ((256, 256, 256, 256), (0, 0, 0, 0))
        for depth, character_id in ((2, 42), (3, 43)):
            root_frame["placements"].append((
                depth, character_id, 3, (1.0, 0.0, 0.0, 1.0, 0.0, 0.0),
                identity_transform, "", [], 0, 0,
            ))

        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            main_path = root / "main.swf"
            library_path = root / "library.swf"
            main_path.write_bytes(b"fixture")
            library_path.write_bytes(b"fixture")
            with patch("tools.swf2f3d.parse_swf", return_value=external):
                _resolve_import_assets(
                    movie,
                    [("library.swf", 42, "button"), ("library.swf", 43, "label")],
                    main_path,
                    (),
                )

        imported_button = movie["v14_data"]["buttons"][42]
        imported_graphic_id = imported_button["records"][0]["character_id"]
        imported_sprite = next(
            sprite for sprite in movie["v14_data"]["sprite_defs"]
            if sprite["character_id"] == imported_graphic_id
        )
        imported_graphic_id = imported_sprite["frames"][0]["placements"][0][1]
        self.assertNotEqual(imported_graphic_id, 5)
        self.assertEqual(
            movie["v14_data"]["graphics"][imported_graphic_id],
            external["v14_data"]["graphics"][5],
        )
        self.assertEqual(
            movie["v14_data"]["edit_texts"][43]["initial_text"], "Ready"
        )
        imported_root_placements = {
            placement[1]: placement[2]
            for placement in movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"]
        }
        self.assertEqual(imported_root_placements[42], 2)
        self.assertEqual(imported_root_placements[43], 4)
        self.assertIn((42, "button"), movie["symbol_linkages"])
        self.assertIn((43, "label"), movie["symbol_linkages"])
        encode_timeline(movie)

    def test_import_assets_rejects_collisions_and_nonlocal_paths(self):
        movie = parse_swf(make_swf_with_place_object3())
        with tempfile.TemporaryDirectory() as temp:
            main_path = Path(temp) / "main.swf"
            for url, local_id, error in (
                ("library.swf", 1, "identifiant ImportAssets"),
                ("../library.swf", 42, "sort du dossier source"),
                ("https://example.invalid/library.swf", 42, "ImportAssets réseau"),
            ):
                with self.subTest(url=url, local_id=local_id):
                    with self.assertRaisesRegex(SWFError, error):
                        _resolve_import_assets(
                            movie, [(url, local_id, "missing")], main_path, ()
                        )

    def test_imports_linked_sprite_frames_and_image_assets(self):
        shape = (
            struct.pack("<H", 8) + rect(0, 2000, 0, 1000)
            + b"\x01\x00" + bytes((255, 0, 0, 255)) + b"\x00\x00"
        )
        child_place = b"\x06" + struct.pack("<HH", 1, 8) + matrix(0, 0)
        sprite_records = tag(26, child_place) + tag(1) + tag(0)
        sprite = struct.pack("<HH", 7, 1) + sprite_records
        export = struct.pack("<HH", 1, 7) + b"icon\0"
        library_body = (
            rect(0, 4000, 0, 2400) + struct.pack("<HH", 30 * 256, 1)
            + tag(32, shape) + tag(39, sprite) + tag(56, export) + tag(1) + tag(0)
        )
        library = b"FWS\x09" + struct.pack("<I", len(library_body) + 8) + library_body
        import_payload = b"library.swf\0" + struct.pack("<HH", 1, 42) + b"icon\0"
        root_place = b"\x06" + struct.pack("<HH", 1, 42) + matrix(200, 400)
        main_body = (
            rect(0, 4000, 0, 2400) + struct.pack("<HH", 30 * 256, 1)
            + tag(57, import_payload) + tag(26, root_place) + tag(1) + tag(0)
        )
        main = b"FWS\x09" + struct.pack("<I", len(main_body) + 8) + main_body

        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            library_path = root / "library.swf"
            main_path = root / "main.swf"
            library_path.write_bytes(library)
            main_path.write_bytes(main)
            movie = parse_swf(main, source_path=main_path)

        imported_sprite = next(
            sprite for sprite in movie["v14_data"]["sprite_defs"]
            if sprite["character_id"] == 42
        )
        self.assertEqual(len(imported_sprite["frames"]), 1)
        self.assertEqual(imported_sprite["frames"][0]["placements"][0][2], 3)
        self.assertEqual(
            movie["v14_data"]["sprite_defs"][0]["frames"][0]["placements"][0][2],
            1,
        )
        self.assertIn((42, "icon"), movie["symbol_linkages"])
        encode_timeline(movie)

    def test_applies_color_transforms_on_place_object2_and3(self):
        for tag_code in (26, 70):
            with self.subTest(tag_code=tag_code):
                movie = parse_swf(make_swf_with_color_transform(tag_code))

                self.assertEqual(movie["frames"][0][0][5], 0x8914007F)
                self.assertNotIn("ColorTransform", movie["unsupported"])

    def test_parse_clip_actions_remaps_swf_event_flags(self):
        # SWF ClipEventFlags (little-endian UI32):
        # 0x00000001 = Load -> 0x00000080
        # 0x00000002 = EnterFrame -> 0x00000040
        # 0x00020000 = KeyPress (with 1-byte key_code) -> 0x00020000
        payload = (
            b"\x00\x00"  # Reserved
            + struct.pack("<I", 0x00020003)  # AllEventFlags
            + struct.pack("<II", 0x00000001, 1) + b"\x00"
            + struct.pack("<II", 0x00000002, 1) + b"\x00"
            + struct.pack("<II", 0x00020000, 2) + b"\x0D\x00"
            + struct.pack("<I", 0)  # Terminator
        )
        records = parse_clip_actions(payload, 0, 8)
        self.assertEqual(
            records,
            [
                (0x00000080, 0, b"\x00"),
                (0x00000040, 0, b"\x00"),
                (0x00020000, 13, b"\x00"),
            ],
        )

    def test_supports_legacy_and_extended_swf_tags(self):
        from tools.swf2f3d import SUPPORTED_TAGS, decode_png_rgba, encode_rgba_png

        for tag_id in (6, 7, 10, 13, 17, 62, 74, 89):
            self.assertIn(tag_id, SUPPORTED_TAGS)

        # Pure-Python PNG roundtrip
        rgba = bytes([255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 255, 255, 255, 255, 0])
        png_bytes = encode_rgba_png(2, 2, rgba)
        decoded = decode_png_rgba(png_bytes)
        self.assertIsNotNone(decoded)
        self.assertEqual(decoded, (2, 2, rgba))

        # DefineButton (7), DefineFont (10), DefineFontInfo (13), DefineButtonSound (17),
        # CSMTextSettings (74), DefineSound (14), ExportAssets (56), StartSound2 (89)
        define_font = struct.pack("<HH", 5, 2)
        define_font_info = struct.pack("<HB", 5, 4) + b"Test" + b"\x00" + struct.pack("<H", 65)
        define_button = (
            struct.pack("<H", 6)
            + bytes([0x01]) + struct.pack("<HH", 5, 1) + b"\x00"  # hit/up record with identity matrix
            + bytes([0x00])  # end records
            + b"\x07\x00"  # ActionStop + ActionEnd
        )
        define_sound = struct.pack("<HBI", 8, 0x02, 2) + b"\x00\x00\x00\x00"
        define_button_sound = (
            struct.pack("<H", 6)
            + struct.pack("<H", 0)
            + struct.pack("<HB", 8, 0x00)
            + struct.pack("<H", 0)
            + struct.pack("<H", 0)
        )
        csm_settings = struct.pack("<HBff", 9, 0x40, 0.0, 0.0)
        export_assets = struct.pack("<HH", 1, 8) + b"sfx_beep\x00"
        start_sound2 = b"sfx_beep\x00\x00"
        tags = b"".join([
            tag(10, define_font),
            tag(13, define_font_info),
            tag(7, define_button),
            tag(14, define_sound),
            tag(17, define_button_sound),
            tag(74, csm_settings),
            tag(56, export_assets),
            tag(89, start_sound2),
            tag(1, b""),
            tag(0, b""),
        ])
        body = rect(0, 4000, 0, 2400) + struct.pack("<HH", 30 * 256, 1) + tags
        swf_bytes = b"FWS\x08" + struct.pack("<I", len(body) + 8) + body
        movie = parse_swf(swf_bytes)
        for name in ("DefineButton", "DefineFont", "DefineFontInfo", "DefineButtonSound", "CSMTextSettings", "StartSound2"):
            self.assertNotIn(name, movie["unsupported"])
        self.assertIn(6, movie["v14_data"]["buttons"])
        self.assertIn("idle_to_over_up", movie["v14_data"]["buttons"][6]["sounds"])


if __name__ == "__main__":
    unittest.main()
