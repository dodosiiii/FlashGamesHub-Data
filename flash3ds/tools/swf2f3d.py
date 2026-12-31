#!/usr/bin/env python3
"""Convert the supported SWF timeline subset to Flash3DS timeline.bin."""

import array
import argparse
import collections
from functools import lru_cache
import hashlib
import io
from html.parser import HTMLParser
import json
import lzma
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from urllib.parse import unquote, urlsplit
import wave
import zlib
from pathlib import Path

if __package__:
    from .font_whitelist import write_font_whitelist
    from .swf_fonts import extract_embedded_fonts
else:
    from font_whitelist import write_font_whitelist
    from swf_fonts import extract_embedded_fonts


MAGIC = b"F3DT"
FORMAT_VERSION = 19
MAX_OBJECTS_PER_FRAME = 4096
MAX_ACTION_SCRIPTS_PER_FRAME = 4096
MAX_ACTION_SCRIPT_BYTES = 16 * 1024 * 1024
MAX_AVM1_CONSTANTS = 4096
MAX_AVM1_STRING_BYTES = 4096
MAX_SPRITE_DEPTH = 32
MAX_BITMAP_PIXELS = 16 * 1024 * 1024
MAX_TEXTURE_DIMENSION = 1024
MAX_VIDEO_FRAME_COUNT = 2048
MAX_VIDEO_DECODE_BYTES = 128 * 1024 * 1024
MAX_SYMBOL_DATA_BYTES = 32 * 1024 * 1024
SOUND_SAMPLE_RATES = (5512, 11025, 22050, 44100)
NELLY_FLV_RATE_CODES = {5512: 0, 11025: 1, 22050: 2, 44100: 3}
NELLY_FRAME_BYTES = 64
NELLY_SAMPLES_PER_FRAME = 256
SOUND_FORMAT_NAMES = {
    0: "uncompressed-native",
    1: "swf-adpcm",
    2: "mp3",
    3: "uncompressed-little-endian",
    4: "nellymoser-16khz",
    5: "nellymoser-8khz",
    6: "nellymoser",
    11: "speex",
}
ColorTransform = tuple[tuple[int, int, int, int], tuple[int, int, int, int]]
IDENTITY_COLOR_TRANSFORM: ColorTransform = ((256, 256, 256, 256), (0, 0, 0, 0))

TAG_NAMES = {
    1: "ShowFrame",
    2: "DefineShape",
    4: "PlaceObject",
    5: "RemoveObject",
    6: "DefineBits",
    7: "DefineButton",
    8: "JPEGTables",
    9: "SetBackgroundColor",
    10: "DefineFont",
    11: "DefineText",
    12: "DoAction",
    13: "DefineFontInfo",
    14: "DefineSound",
    15: "StartSound",
    17: "DefineButtonSound",
    18: "SoundStreamHead",
    19: "SoundStreamBlock",
    20: "DefineBitsLossless",
    21: "DefineBitsJPEG2",
    22: "DefineShape2",
    26: "PlaceObject2",
    28: "RemoveObject2",
    32: "DefineShape3",
    33: "DefineText2",
    35: "DefineBitsJPEG3",
    36: "DefineBitsLossless2",
    39: "DefineSprite",
    43: "FrameLabel",
    45: "SoundStreamHead2",
    37: "DefineEditText",
    34: "DefineButton2",
    46: "DefineMorphShape",
    56: "ExportAssets",
    57: "ImportAssets",
    59: "DoInitAction",
    60: "DefineVideoStream",
    61: "VideoFrame",
    62: "DefineFontInfo2",
    70: "PlaceObject3",
    71: "ImportAssets2",
    72: "DoABCDefine",
    74: "CSMTextSettings",
    75: "DefineFont3",
    48: "DefineFont2",
    76: "SymbolClass",
    77: "Metadata",
    78: "DefineScalingGrid",
    82: "DoABC",
    83: "DefineShape4",
    84: "DefineMorphShape2",
    87: "DefineBinaryData",
    88: "DefineFontName",
    89: "StartSound2",
    90: "DefineBitsJPEG4",
}

SUPPORTED_TAGS = {0, 1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17, 18, 19, 20, 21, 22, 26, 28, 32, 33, 34, 35, 36, 37, 39, 43, 45, 46, 48, 56, 57, 59, 60, 61, 62, 70, 71, 74, 75, 76, 78, 83, 84, 88, 89, 90}

AVM1_ACTION_NAMES = {
    0x08: "ToggleQuality",
    0x04: "NextFrame",
    0x05: "PreviousFrame",
    0x06: "Play",
    0x07: "Stop",
    0x09: "StopSounds",
    0x0A: "Add",
    0x0B: "Subtract",
    0x0C: "Multiply",
    0x0D: "Divide",
    0x0E: "Equals",
    0x0F: "Less",
    0x10: "And",
    0x11: "Or",
    0x12: "Not",
    0x13: "StringEquals",
    0x15: "StringExtract",
    0x17: "Pop",
    0x18: "ToInteger",
    0x24: "CloneSprite",
    0x26: "Trace",
    0x27: "StartDrag",
    0x28: "EndDrag",
    0x29: "StringLess",
    0x25: "RemoveSprite",
    0x2A: "Throw",
    0x2B: "CastOp",
    0x2C: "ImplementsOp",
    0x2D: "FSCommand2",
    0x31: "MBStringLength",
    0x32: "CharToAscii",
    0x33: "AsciiToChar",
    0x35: "MBStringExtract",
    0x36: "MBCharToAscii",
    0x37: "MBAsciiToChar",
    0x3A: "Delete",
    0x3B: "Delete2",
    0x42: "InitArray",
    0x43: "InitObject",
    0x44: "TypeOf",
    0x45: "TargetPath",
    0x1C: "GetVariable",
    0x1D: "SetVariable",
    0x20: "SetTarget2",
    0x14: "StringLength",
    0x21: "StringAdd",
    0x22: "GetProperty",
    0x23: "SetProperty",
    0x30: "RandomNumber",
    0x34: "GetTime",
    0x3F: "Modulo",
    0x40: "NewObject",
    0x3D: "CallFunction",
    0x3C: "DefineLocal",
    0x3E: "Return",
    0x41: "DefineLocal2",
    0x47: "Add2",
    0x48: "Less2",
    0x49: "Equals2",
    0x4A: "ToNumber",
    0x4B: "ToString",
    0x4C: "PushDuplicate",
    0x4D: "StackSwap",
    0x4E: "GetMember",
    0x4F: "SetMember",
    0x52: "CallMethod",
    0x53: "NewMethod",
    0x54: "InstanceOf",
    0x46: "Enumerate",
    0x55: "Enumerate2",
    0x60: "BitAnd",
    0x61: "BitOr",
    0x62: "BitXor",
    0x63: "BitLShift",
    0x64: "BitRShift",
    0x65: "BitURShift",
    0x50: "Increment",
    0x51: "Decrement",
    0x81: "GotoFrame",
    0x83: "GetURL",
    0x87: "StoreRegister",
    0x88: "ConstantPool",
    0x89: "StrictMode",
    0x8A: "WaitForFrame",
    0x8B: "SetTarget",
    0x8C: "GotoLabel",
    0x8D: "WaitForFrame2",
    0x8E: "DefineFunction2",
    0x8F: "Try",
    0x94: "With",
    0x96: "Push",
    0x99: "Jump",
    0x9A: "GetURL2",
    0x9B: "DefineFunction",
    0x9D: "If",
    0x9E: "Call",
    0x9F: "GotoFrame2",
    0x66: "StrictEquals",
    0x67: "Greater",
    0x68: "StringGreater",
    0x69: "Extends",
}
AVM1_TIMELINE_ACTIONS = {0x04, 0x05, 0x06, 0x07, 0x81}
AVM1_SUPPORTED_ACTIONS = AVM1_TIMELINE_ACTIONS | {
    0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x14, 0x17, 0x1C, 0x1D, 0x20, 0x21, 0x22, 0x23, 0x25, 0x2A, 0x30, 0x34, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x47,
    0x18, 0x26, 0x27, 0x28, 0x29, 0x32, 0x33, 0x3A, 0x3B, 0x48, 0x49, 0x4A, 0x4B, 0x4C, 0x4D, 0x4E, 0x4F, 0x52, 0x67, 0x87,
    0x46, 0x50, 0x51, 0x66, 0x88, 0x89, 0x8B, 0x8C, 0x8E, 0x94, 0x96, 0x99, 0x9B, 0x9D, 0x9F,
    0x53, 0x54, 0x55, 0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x68, 0x69, 0x83, 0x9A,
    0x13, 0x15, 0x24, 0x2B, 0x2C, 0x2D, 0x31, 0x35, 0x36, 0x37, 0x8A, 0x8D, 0x8F, 0x9E,
}
AVM1_SIMPLE_ACTIONS = {
    0x04, 0x05, 0x06, 0x07, 0x0B, 0x0C, 0x0D, 0x12, 0x13, 0x15, 0x17, 0x1C,
    0x08, 0x09, 0x0A, 0x0E, 0x0F, 0x10, 0x11, 0x14, 0x18, 0x1D, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x47, 0x48, 0x49, 0x4A, 0x4B, 0x4C, 0x4D,
    0x45, 0x46, 0x4E, 0x4F, 0x50, 0x51, 0x52, 0x53, 0x54, 0x55, 0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x9E,
}


class SWFError(ValueError):
    """Raised when an SWF is malformed or uses invalid tag data."""


class UnsupportedSoundFormat(SWFError):
    """Raised when a sound codec is not available in the converter."""


def _validate_avm1_push(data: bytes) -> bool:
    offset = 0
    supported = True
    while offset < len(data):
        value_type = data[offset]
        offset += 1
        if value_type == 0:
            end = data.find(b"\0", offset)
            if end < 0:
                raise SWFError("chaîne ActionPush non terminée")
            if end - offset > MAX_AVM1_STRING_BYTES:
                supported = False
            offset = end + 1
        elif value_type in (1, 7):
            if offset + 4 > len(data):
                raise SWFError("valeur numérique ActionPush tronquée")
            offset += 4
        elif value_type in (2, 3):
            continue
        elif value_type == 5:
            if offset >= len(data):
                raise SWFError("booléen ActionPush tronqué")
            offset += 1
        elif value_type in (4, 8):
            if offset >= len(data):
                raise SWFError("registre ou constante ActionPush tronqué")
            offset += 1
        elif value_type == 6:
            if offset + 8 > len(data):
                raise SWFError("valeur double ActionPush tronquée")
            offset += 8
        elif value_type == 9:
            if offset + 2 > len(data):
                raise SWFError("constante ActionPush tronquée")
            offset += 2
        else:
            return False
    return supported


def _validate_avm1_constant_pool(data: bytes) -> bool:
    if len(data) < 2:
        raise SWFError("ActionConstantPool tronquée")
    count = struct.unpack_from("<H", data)[0]
    offset = 2
    supported = count <= MAX_AVM1_CONSTANTS
    for _ in range(count):
        end = data.find(b"\0", offset)
        if end < 0:
            raise SWFError("chaîne ActionConstantPool non terminée")
        if end - offset > MAX_AVM1_STRING_BYTES:
            supported = False
        offset = end + 1
    if offset != len(data):
        raise SWFError("données supplémentaires dans ActionConstantPool")
    return supported


class BitReader:
    def __init__(self, data: bytes):
        self.data = data
        self.bit_position = 0

    def read(self, bit_count: int) -> int:
        if bit_count < 0 or self.bit_position + bit_count > len(self.data) * 8:
            raise SWFError("fin de données inattendue dans un champ binaire")
        value = 0
        for _ in range(bit_count):
            byte_index, offset = divmod(self.bit_position, 8)
            value = (value << 1) | ((self.data[byte_index] >> (7 - offset)) & 1)
            self.bit_position += 1
        return value

    def signed(self, bit_count: int) -> int:
        value = self.read(bit_count)
        if bit_count and value & (1 << (bit_count - 1)):
            value -= 1 << bit_count
        return value

    def align(self) -> None:
        self.bit_position = (self.bit_position + 7) & ~7

    @property
    def byte_position(self) -> int:
        return self.bit_position // 8


def read_rect(data: bytes, offset: int = 0) -> tuple[tuple[int, int, int, int], int]:
    reader = BitReader(data[offset:])
    bit_count = reader.read(5)
    rect = tuple(reader.signed(bit_count) for _ in range(4))
    reader.align()
    return rect, offset + reader.byte_position


def read_full_matrix_at(
    data: bytes, offset: int
) -> tuple[tuple[float, float, float, float, int, int], int]:
    reader = BitReader(data[offset:])
    a = d = 1.0
    b = c = 0.0
    if reader.read(1):
        bit_count = reader.read(5)
        a = reader.signed(bit_count) / 65536.0
        d = reader.signed(bit_count) / 65536.0
    if reader.read(1):
        bit_count = reader.read(5)
        b = reader.signed(bit_count) / 65536.0
        c = reader.signed(bit_count) / 65536.0
    bit_count = reader.read(5)
    tx = reader.signed(bit_count)
    ty = reader.signed(bit_count)
    reader.align()
    return (a, b, c, d, tx, ty), offset + reader.byte_position


def compose_full_matrices(
    parent: tuple[float, float, float, float, float, float],
    local: tuple[float, float, float, float, float, float],
) -> tuple[float, float, float, float, float, float]:
    pa, pb, pc, pd, ptx, pty = parent
    la, lb, lc, ld, ltx, lty = local
    return (
        pa * la + pc * lb,
        pb * la + pd * lb,
        pa * lc + pc * ld,
        pb * lc + pd * ld,
        pa * ltx + pc * lty + ptx,
        pb * ltx + pd * lty + pty,
    )


def read_matrix_at(
    data: bytes, offset: int
) -> tuple[tuple[float, float, int, int, bool], int]:
    (a, b, c, d, translate_x, translate_y), next_offset = read_full_matrix_at(data, offset)
    rotated = (b != 0.0 or c != 0.0)
    return (
        (a, d, translate_x, translate_y, rotated),
        next_offset,
    )


def read_matrix(data: bytes, offset: int) -> tuple[float, float, int, int, bool]:
    return read_matrix_at(data, offset)[0]


def read_cxform_with_alpha(data: bytes, offset: int) -> tuple[ColorTransform, int]:
    reader = BitReader(data[offset:])
    has_add_terms = reader.read(1)
    has_mult_terms = reader.read(1)
    bit_width = reader.read(4)
    if bit_width == 0 and (has_add_terms or has_mult_terms):
        raise SWFError("largeur CXFORMWITHALPHA invalide")

    multipliers = [256, 256, 256, 256]
    additions = [0, 0, 0, 0]
    if has_mult_terms:
        multipliers = [reader.signed(bit_width) for _ in range(4)]
    if has_add_terms:
        additions = [reader.signed(bit_width) for _ in range(4)]
    reader.align()
    transform = (tuple(multipliers), tuple(additions))
    return transform, offset + reader.byte_position


def divide_toward_zero(value: int) -> int:
    return value // 256 if value >= 0 else -((-value) // 256)


def compose_color_transforms(
    parent: ColorTransform, local: ColorTransform
) -> ColorTransform:
    parent_multipliers, parent_additions = parent
    local_multipliers, local_additions = local

    multipliers = tuple(
        divide_toward_zero(parent_multipliers[index] * local_multipliers[index])
        for index in range(4)
    )
    additions = tuple(
        divide_toward_zero(parent_additions[index] * local_multipliers[index])
        + local_additions[index]
        for index in range(4)
    )
    return multipliers, additions


def apply_color_transform(color: int, transform: ColorTransform) -> int:
    multipliers, additions = transform
    channels = [
        (color >> 24) & 0xFF, (color >> 16) & 0xFF,
        (color >> 8) & 0xFF, color & 0xFF,
    ]
    transformed = []
    for index, channel in enumerate(channels):
        scaled = divide_toward_zero(channel * multipliers[index])
        transformed.append(max(0, min(255, scaled + additions[index])))
    return (
        (transformed[0] << 24)
        | (transformed[1] << 16)
        | (transformed[2] << 8)
        | transformed[3]
    )


def decompress_swf(data: bytes) -> tuple[int, bytes]:
    if len(data) < 8:
        raise SWFError("fichier SWF trop court")
    signature, version, declared_length = data[:3], data[3], struct.unpack_from("<I", data, 4)[0]
    if signature == b"FWS":
        body = data[8:]
    elif signature == b"CWS":
        body = zlib.decompress(data[8:])
    elif signature == b"ZWS":
        if len(data) < 17:
            raise SWFError("en-tête ZWS incomplet")
        properties = data[12:17]
        property_byte = properties[0]
        filters = [{
            "id": lzma.FILTER_LZMA1,
            "dict_size": int.from_bytes(properties[1:], "little"),
            "lc": property_byte & 7,
            "lp": (property_byte >> 3) & 7,
            "pb": (property_byte >> 5) & 7,
        }]
        body = lzma.decompress(data[17:], format=lzma.FORMAT_RAW, filters=filters)
    else:
        raise SWFError(f"signature SWF inconnue : {signature!r}")

    if declared_length != len(body) + 8:
        raise SWFError(
            f"taille SWF incohérente (en-tête {declared_length}, données {len(body) + 8})"
        )
    return version, body


def first_fill_color(
    tag_code: int, payload: bytes, offset: int
) -> tuple[int | None, int, bool, int | None, tuple[int, list[tuple[int, int, int, int, int]]] | None]:
    if offset >= len(payload):
        raise SWFError("liste de styles absente dans une définition de forme")
    count = payload[offset]
    offset += 1
    if count == 0xFF and tag_code in (22, 32, 83):
        if offset + 2 > len(payload):
            raise SWFError("compte de styles tronqué")
        count = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    if count == 0:
        return None, offset, False, None, None

    color_size = 4 if tag_code in (32, 83) else 3
    fill_sample = None
    sample_is_gradient = False
    sample_bitmap_id = None
    sample_gradient = None
    sample_chosen = False
    for _ in range(count):
        if offset >= len(payload):
            raise SWFError("style de remplissage tronqué")
        fill_type = payload[offset]
        offset += 1
        candidate = None
        is_gradient = False
        bitmap_id = None
        if fill_type == 0:
            if offset + color_size > len(payload):
                raise SWFError("couleur de remplissage tronquée")
            red, green, blue = payload[offset:offset + 3]
            alpha = payload[offset + 3] if color_size == 4 else 255
            candidate = (red << 24) | (green << 16) | (blue << 8) | alpha
            offset += color_size
        elif fill_type in (0x10, 0x12, 0x13):
            _, offset = read_matrix_at(payload, offset)
            if offset >= len(payload):
                raise SWFError("en-tête de dégradé tronqué")
            gradient_header = payload[offset]
            offset += 1
            stop_count = gradient_header & 0x0F
            stops = []
            for _ in range(stop_count):
                if offset + 1 + color_size > len(payload):
                    raise SWFError("arrêt de dégradé tronqué")
                ratio = payload[offset]
                offset += 1
                red, green, blue = payload[offset:offset + 3]
                alpha = payload[offset + 3] if color_size == 4 else 255
                offset += color_size
                stops.append((ratio, red, green, blue, alpha))
            if stop_count == 0:
                raise SWFError("dégradé sans arrêts")
            if fill_type == 0x13:
                if offset + 2 > len(payload):
                    raise SWFError("point focal de dégradé tronqué")
                offset += 2
            lower = stops[0]
            upper = stops[-1]
            for stop in stops[1:]:
                if stop[0] >= 128:
                    upper = stop
                    break
                lower = stop
            ratio_span = upper[0] - lower[0]
            amount = max(0.0, min(1.0,
                (128 - lower[0]) / ratio_span if ratio_span else 0.0))
            channels = [round(lower[i] + (upper[i] - lower[i]) * amount) for i in range(1, 5)]
            candidate = (channels[0] << 24) | (channels[1] << 16) | (channels[2] << 8) | channels[3]
            is_gradient = True
            gradient = (fill_type, stops)
        elif 0x40 <= fill_type <= 0x43:
            if offset + 2 > len(payload):
                raise SWFError("identifiant de bitmap de remplissage tronqué")
            bitmap_id = struct.unpack_from("<H", payload, offset)[0]
            offset += 2
            _, offset = read_matrix_at(payload, offset)
        else:
            raise SWFError(f"type de remplissage inconnu : 0x{fill_type:02x}")

        if not sample_chosen and (candidate is not None or bitmap_id is not None):
            fill_sample = candidate
            sample_is_gradient = is_gradient
            sample_bitmap_id = bitmap_id
            sample_gradient = gradient if is_gradient else None
            sample_chosen = True
    return fill_sample, offset, sample_is_gradient, sample_bitmap_id, sample_gradient


def rasterize_gradient_fill(
    character_id: int,
    bounds: tuple[int, int, int, int],
    gradient: tuple[int, list[tuple[int, int, int, int, int]]],
) -> dict:
    x_min, x_max, y_min, y_max = bounds
    width = max(1, math.ceil((x_max - x_min) / 20))
    height = max(1, math.ceil((y_max - y_min) / 20))
    scale = min(1.0, MAX_TEXTURE_DIMENSION / width, MAX_TEXTURE_DIMENSION / height)
    image_width = max(1, int(width * scale))
    image_height = max(1, int(height * scale))
    fill_type, stops = gradient
    if not stops:
        raise SWFError("dégradé sans arrêts")
    stops = sorted(stops, key=lambda stop: stop[0])
    pixels = bytearray(image_width * image_height * 4)
    for y in range(image_height):
        for x in range(image_width):
            if fill_type == 0x10:
                ratio = (x / max(1, image_width - 1)) * 255
            else:
                nx = (x / max(1, image_width - 1) - 0.5) * 2
                ny = (y / max(1, image_height - 1) - 0.5) * 2
                ratio = min(255.0, math.sqrt(nx * nx + ny * ny) * 180)
            lower = stops[0]
            upper = stops[-1]
            for stop in stops[1:]:
                if stop[0] >= ratio:
                    upper = stop
                    break
                lower = stop
            amount = max(0.0, min(1.0,
                (ratio - lower[0]) / (upper[0] - lower[0])
                if upper[0] != lower[0] else 0.0))
            color = tuple(round(lower[channel] +
                                (upper[channel] - lower[channel]) * amount)
                          for channel in range(1, 5))
            pos = (y * image_width + x) * 4
            pixels[pos:pos + 4] = bytes(color)
    return {
        "character_id": character_id, "width": width, "height": height,
        "image_width": image_width, "image_height": image_height,
        "extension": "png",
        "data": encode_rgba_png(image_width, image_height, bytes(pixels)),
        "asset_type": "bitmap",
    }


def rasterize_simple_shape(
    tag_code: int,
    payload: bytes,
    bounds: tuple[int, int, int, int],
    color: int,
) -> dict | None:
    if tag_code not in (2, 22, 32):
        return None
    _, offset = read_rect(payload, 2)
    style_start = offset
    fill_count = payload[offset]
    offset += 1
    if fill_count == 0xFF and tag_code in (22, 32):
        fill_count = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    if fill_count != 1:
        return None
    _, offset, _, _, _ = first_fill_color(tag_code, payload, style_start)
    if offset >= len(payload):
        return None
    line_count = payload[offset]
    offset += 1
    if line_count == 0xFF and tag_code in (22, 32):
        line_count = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    color_size = 4 if tag_code == 32 else 3
    for _ in range(line_count):
        if offset + 2 + color_size > len(payload):
            return None
        offset += 2 + color_size
    if offset >= len(payload):
        return None
    reader = BitReader(payload[offset:])
    fill_bits = reader.read(4)
    line_bits = reader.read(4)
    fill0 = fill1 = 0
    x = y = 0
    segments: list[tuple[tuple[int, int], tuple[int, int]]] = []
    try:
        for _ in range(200000):
            if reader.read(1):
                straight = reader.read(1)
                bit_count = reader.read(4) + 2
                start = (x, y)
                points = []
                if straight:
                    if reader.read(1):
                        dx = reader.signed(bit_count)
                        dy = reader.signed(bit_count)
                    elif reader.read(1):
                        dx, dy = 0, reader.signed(bit_count)
                    else:
                        dx, dy = reader.signed(bit_count), 0
                    x += dx
                    y += dy
                    points.append((x, y))
                else:
                    control_x = x + reader.signed(bit_count)
                    control_y = y + reader.signed(bit_count)
                    end_x = control_x + reader.signed(bit_count)
                    end_y = control_y + reader.signed(bit_count)
                    for sample in range(1, 9):
                        t = sample / 8.0
                        u = 1.0 - t
                        points.append((
                            round(u * u * x + 2 * u * t * control_x + t * t * end_x),
                            round(u * u * y + 2 * u * t * control_y + t * t * end_y),
                        ))
                    x, y = end_x, end_y
                if fill1 == 1:
                    previous = start
                    for point in points:
                        segments.append((previous, point))
                        previous = point
                elif fill0 == 1:
                    previous = points[-1]
                    for point in reversed([start] + points[:-1]):
                        segments.append((previous, point))
                        previous = point
            else:
                flags = reader.read(5)
                if flags == 0:
                    break
                if flags & 0x01:
                    move_bits = reader.read(5)
                    x = reader.signed(move_bits)
                    y = reader.signed(move_bits)
                if flags & 0x02:
                    fill0 = reader.read(fill_bits) if fill_bits else 0
                if flags & 0x04:
                    fill1 = reader.read(fill_bits) if fill_bits else 0
                if flags & 0x08 and line_bits:
                    reader.read(line_bits)
                if flags & 0x10:
                    return None
    except SWFError:
        return None
    if not segments:
        return None

    x_min, x_max, y_min, y_max = bounds
    width = max(1, math.ceil((x_max - x_min) / 20))
    height = max(1, math.ceil((y_max - y_min) / 20))
    scale = min(1.0, MAX_TEXTURE_DIMENSION / width, MAX_TEXTURE_DIMENSION / height)
    image_width = max(1, int(width * scale))
    image_height = max(1, int(height * scale))
    draw_width, draw_height = image_width * 2, image_height * 2
    try:
        from PIL import Image, ImageDraw
    except ImportError:
        return None
    image = Image.new("RGBA", (draw_width, draw_height), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    from collections import defaultdict
    adjacency = defaultdict(list)
    for segment_index, (start, end) in enumerate(segments):
        adjacency[start].append(segment_index)
        adjacency[end].append(segment_index)
    used_segments: set[int] = set()
    for seed_index, (first, second) in enumerate(segments):
        if seed_index in used_segments:
            continue
        used_segments.add(seed_index)
        contour = [first, second]
        while len(contour) <= len(segments):
            if contour[-1] == contour[0]:
                break
            candidate = next((index for index in adjacency[contour[-1]]
                              if index not in used_segments), None)
            if candidate is None:
                break
            used_segments.add(candidate)
            start, end = segments[candidate]
            if start == contour[-1]:
                contour.append(end)
            else:
                contour.append(start)
        if len(contour) < 4 or contour[-1] != contour[0]:
            continue
        polygon = [(
            round((point[0] - x_min) / max(1, x_max - x_min) * (draw_width - 1)),
            round((point[1] - y_min) / max(1, y_max - y_min) * (draw_height - 1)),
        ) for point in contour]
        draw.polygon(polygon, fill=(color >> 24, (color >> 16) & 0xFF,
                                   (color >> 8) & 0xFF, color & 0xFF))
    image = image.resize((image_width, image_height), Image.Resampling.LANCZOS)
    return {
        "character_id": struct.unpack_from("<H", payload)[0],
        "width": width, "height": height,
        "image_width": image_width, "image_height": image_height,
        "extension": "png", "data": encode_rgba_png(
            image_width, image_height, image.tobytes()),
        "asset_type": "bitmap",
    }


def _parse_fill_styles_table(
    tag_code: int, payload: bytes, offset: int
) -> tuple[list[dict], int]:
    if offset >= len(payload):
        raise SWFError("liste de remplissages absente dans la forme")
    count = payload[offset]
    offset += 1
    if count == 0xFF and tag_code in (22, 32, 83):
        if offset + 2 > len(payload):
            raise SWFError("compte de remplissages tronqué")
        count = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    color_size = 4 if tag_code in (32, 83) else 3
    styles = []
    for _ in range(count):
        if offset >= len(payload):
            raise SWFError("style de remplissage tronqué")
        fill_type = payload[offset]
        offset += 1
        if fill_type == 0:
            if offset + color_size > len(payload):
                raise SWFError("couleur de remplissage tronquée")
            r, g, b = payload[offset:offset + 3]
            a = payload[offset + 3] if color_size == 4 else 255
            offset += color_size
            styles.append({"type": "solid", "color": (r, g, b, a)})
        elif fill_type in (0x10, 0x12, 0x13):
            grad_matrix, offset = read_full_matrix_at(payload, offset)
            if offset >= len(payload):
                raise SWFError("en-tête de dégradé tronqué")
            grad_header = payload[offset]
            offset += 1
            stop_count = grad_header & 0x0F
            stops = []
            for _ in range(stop_count):
                if offset + 1 + color_size > len(payload):
                    raise SWFError("arrêt de dégradé tronqué")
                ratio = payload[offset]
                offset += 1
                r, g, b = payload[offset:offset + 3]
                a = payload[offset + 3] if color_size == 4 else 255
                offset += color_size
                stops.append((ratio, r, g, b, a))
            focal = 0.0
            if fill_type == 0x13:
                if offset + 2 > len(payload):
                    raise SWFError("point focal tronqué")
                focal = struct.unpack_from("<h", payload, offset)[0] / 256.0
                offset += 2
            styles.append({
                "type": "gradient",
                "fill_type": fill_type,
                "spread": (grad_header >> 6) & 0x03,
                "matrix": grad_matrix,
                "stops": stops,
                "focal": focal,
            })
        elif 0x40 <= fill_type <= 0x43:
            if offset + 2 > len(payload):
                raise SWFError("bitmap_id tronqué")
            bmp_id = struct.unpack_from("<H", payload, offset)[0]
            offset += 2
            bmp_matrix, offset = read_full_matrix_at(payload, offset)
            styles.append({
                "type": "bitmap",
                "fill_type": fill_type,
                "bitmap_id": bmp_id,
                "matrix": bmp_matrix,
            })
        else:
            raise SWFError(f"type de remplissage inconnu : 0x{fill_type:02x}")
    return styles, offset


def _parse_line_styles_table(
    tag_code: int, payload: bytes, offset: int
) -> tuple[list[dict], int]:
    if offset >= len(payload):
        raise SWFError("liste de traits absente dans la forme")
    count = payload[offset]
    offset += 1
    if count == 0xFF and tag_code in (22, 32, 83):
        if offset + 2 > len(payload):
            raise SWFError("compte de traits tronqué")
        count = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    color_size = 4 if tag_code in (32, 83) else 3
    styles = []
    for _ in range(count):
        if offset + 2 > len(payload):
            raise SWFError("largeur de trait tronquée")
        width = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
        line_style = {"width": width, "start_cap": 0, "join": 0,
                      "end_cap": 0, "miter_limit": 3.0}
        if tag_code == 83:
            if offset + 2 > len(payload):
                raise SWFError("flags LINESTYLE2 tronqués")
            flags = struct.unpack_from("<H", payload, offset)[0]
            offset += 2
            line_style["start_cap"] = (flags >> 6) & 0x03
            line_style["join"] = (flags >> 4) & 0x03
            line_style["end_cap"] = (flags >> 8) & 0x03
            if line_style["join"] == 2:
                if offset + 2 > len(payload):
                    raise SWFError("MiterLimit LINESTYLE2 tronqué")
                line_style["miter_limit"] = (
                    struct.unpack_from("<H", payload, offset)[0] / 256.0
                )
                offset += 2
            if flags & 0x0008:
                # LINESTYLE2 carries a complete FILLSTYLE, including gradients
                # and bitmap matrices, rather than only a solid RGBA value.
                fill_styles, fill_end = _parse_fill_styles_table(
                    83, b"\x01" + payload[offset:], 0
                )
                if fill_end <= 1:
                    raise SWFError("remplissage de trait vide")
                offset += fill_end - 1
                line_style["fill_style"] = fill_styles[0]
                if fill_styles[0]["type"] == "solid":
                    line_style["color"] = fill_styles[0]["color"]
                else:
                    line_style["color"] = (255, 255, 255, 255)
                styles.append(line_style)
                continue
            if offset + 4 > len(payload):
                raise SWFError("couleur LINESTYLE2 tronquée")
            r, g, b, a = payload[offset:offset + 4]
            offset += 4
            line_style["color"] = (r, g, b, a)
            styles.append(line_style)
        else:
            if offset + color_size > len(payload):
                raise SWFError("couleur de trait tronquée")
            r, g, b = payload[offset:offset + 3]
            a = payload[offset + 3] if color_size == 4 else 255
            offset += color_size
            line_style["color"] = (r, g, b, a)
            styles.append(line_style)
    return styles, offset


def _draw_shape_stroke(
    draw,
    points: list[tuple[float, float]],
    color: tuple[int, int, int, int] | int,
    width: int,
    style: dict,
) -> None:
    if len(points) < 2:
        return
    radius = max(0.5, width * 0.5)
    closed = len(points) > 2 and points[0] == points[-1]
    path = list(points)
    if not closed and style.get("start_cap", 0) == 2:
        dx, dy = path[1][0] - path[0][0], path[1][1] - path[0][1]
        length = math.hypot(dx, dy)
        if length:
            path[0] = (path[0][0] - dx * radius / length,
                       path[0][1] - dy * radius / length)
    if not closed and style.get("end_cap", 0) == 2:
        dx, dy = path[-1][0] - path[-2][0], path[-1][1] - path[-2][1]
        length = math.hypot(dx, dy)
        if length:
            path[-1] = (path[-1][0] + dx * radius / length,
                        path[-1][1] + dy * radius / length)

    join_style = style.get("join", 0)
    if join_style == 0:
        draw.line(path, fill=color, width=width, joint="curve")
        if closed:
            x, y = path[0]
            draw.ellipse((x - radius, y - radius, x + radius, y + radius),
                         fill=color)
    else:
        draw.line(path, fill=color, width=width)
        vertices = path[:-1] if closed else path
        indices = (
            [(index, (index - 1) % len(vertices), (index + 1) % len(vertices))
             for index in range(len(vertices))]
            if closed else
            [(index, index - 1, index + 1)
             for index in range(1, len(vertices) - 1)]
        )
        for index, previous, following in indices:
            point = vertices[index]
            prev_dx = point[0] - vertices[previous][0]
            prev_dy = point[1] - vertices[previous][1]
            next_dx = vertices[following][0] - point[0]
            next_dy = vertices[following][1] - point[1]
            prev_length = math.hypot(prev_dx, prev_dy)
            next_length = math.hypot(next_dx, next_dy)
            if not prev_length or not next_length:
                continue
            prev_dx, prev_dy = prev_dx / prev_length, prev_dy / prev_length
            next_dx, next_dy = next_dx / next_length, next_dy / next_length
            turn = prev_dx * next_dy - prev_dy * next_dx
            if abs(turn) < 1e-8:
                continue
            side = -1.0 if turn > 0 else 1.0
            n1 = (prev_dy * side, -prev_dx * side)
            n2 = (next_dy * side, -next_dx * side)
            outer1 = (point[0] + n1[0] * radius, point[1] + n1[1] * radius)
            outer2 = (point[0] + n2[0] * radius, point[1] + n2[1] * radius)
            join_points = [point, outer1, outer2]
            if join_style == 2:
                miter_x, miter_y = n1[0] + n2[0], n1[1] + n2[1]
                miter_length = math.hypot(miter_x, miter_y)
                if miter_length:
                    miter_x, miter_y = miter_x / miter_length, miter_y / miter_length
                    projection = miter_x * n1[0] + miter_y * n1[1]
                    limit = max(1.0, float(style.get("miter_limit", 3.0)))
                    if projection > 1e-8 and radius / projection <= radius * limit:
                        miter = (point[0] + miter_x * radius / projection,
                                 point[1] + miter_y * radius / projection)
                        join_points = [point, outer1, miter, outer2]
            draw.polygon(join_points, fill=color)

    if not closed:
        for endpoint, cap in ((points[0], style.get("start_cap", 0)),
                              (points[-1], style.get("end_cap", 0))):
            if cap == 0:
                x, y = endpoint
                draw.ellipse((x - radius, y - radius, x + radius, y + radius),
                             fill=color)


def _build_gradient_lut(stops: list[tuple[int, int, int, int, int]]) -> list[tuple[int, int, int, int]]:
    if not stops:
        return [(128, 128, 128, 255)] * 256
    sorted_stops = sorted(stops, key=lambda s: s[0])
    lut = []
    for ratio in range(256):
        lower = sorted_stops[0]
        upper = sorted_stops[-1]
        for stop in sorted_stops[1:]:
            if stop[0] >= ratio:
                upper = stop
                break
            lower = stop
        span = upper[0] - lower[0]
        t = max(0.0, min(1.0, (ratio - lower[0]) / span if span else 0.0))
        lut.append(tuple(round(lower[i] + (upper[i] - lower[i]) * t) for i in range(1, 5)))
    return lut


def _spread_gradient_index(position: float, spread: int) -> int:
    if spread == 1:
        reflected = position % 510.0
        return int(reflected if reflected <= 255.0 else 510.0 - reflected)
    if spread == 2:
        return int(position % 256.0)
    return max(0, min(255, int(position)))


def _render_fill_image(
    style: dict,
    bounds: tuple[int, int, int, int],
    draw_w: int,
    draw_h: int,
    bitmap_images: dict,
):
    from PIL import Image
    x_min, x_max, y_min, y_max = bounds
    kx = (x_max - x_min) / max(1, draw_w)
    ky = (y_max - y_min) / max(1, draw_h)
    kind = style["type"]
    if kind == "solid":
        return Image.new("RGBA", (draw_w, draw_h), style["color"])
    if kind == "gradient":
        lut = _build_gradient_lut(style["stops"])
        a, b, c, d, tx, ty = style["matrix"]
        det = a * d - b * c
        if abs(det) < 1e-12:
            return Image.new("RGBA", (draw_w, draw_h), lut[128])
        spread = style.get("spread", 0)
        if style["fill_type"] == 0x10:
            scale = 255.0 / 32768.0
            ma = (d * kx / det) * scale
            mb = (-c * ky / det) * scale
            mc = ((d * (x_min - tx) - c * (y_min - ty)) / det + 16384.0) * scale
            mc -= (ma + mb) * 0.5
            samples = [
                ma * px + mb * py + mc
                for px, py in (
                    (0, 0), (draw_w - 1, 0),
                    (0, draw_h - 1), (draw_w - 1, draw_h - 1),
                )
            ]
            first = math.floor(min(samples)) - 1
            last = math.ceil(max(samples)) + 1
            if last - first + 1 > 65536:
                return None
            strip = Image.new("RGBA", (last - first + 1, 1))
            strip.putdata([
                lut[_spread_gradient_index(position, spread)]
                for position in range(first, last + 1)
            ])
            return strip.transform(
                (draw_w, draw_h), Image.Transform.AFFINE,
                (ma, mb, mc - first, 0.0, 0.0, 0.0),
                resample=Image.Resampling.BILINEAR,
            )
        size = 128
        rad = Image.new("RGBA", (size, size))
        cx = (size - 1) * 0.5
        focal_offset = max(-0.95, min(0.95, style.get("focal", 0.0))) * cx
        rad_pixels = []
        for py in range(size):
            dy = (py - cx) / cx
            for px in range(size):
                dx = (px - (cx + focal_offset)) / cx
                dist = math.sqrt(dx * dx + dy * dy)
                idx = _spread_gradient_index(dist * 255.0, spread)
                rad_pixels.append(lut[idx])
        rad.putdata(rad_pixels)
        scale = (size - 1) / 32768.0
        ma = (d * kx / det) * scale
        mb = (-c * ky / det) * scale
        mc = ((d * (x_min - tx) - c * (y_min - ty)) / det + 16384.0) * scale
        md = (-b * kx / det) * scale
        me = (a * ky / det) * scale
        mf = ((-b * (x_min - tx) + a * (y_min - ty)) / det + 16384.0) * scale
        mc -= (ma + mb) * 0.5
        mf -= (md + me) * 0.5
        return rad.transform(
            (draw_w, draw_h), Image.Transform.AFFINE,
            (ma, mb, mc, md, me, mf), resample=Image.Resampling.BILINEAR,
        )
    if kind == "bitmap":
        bmp_id = style["bitmap_id"]
        src_entry = bitmap_images.get(bmp_id)
        if src_entry is None:
            return None
        src_img, orig_w, orig_h = src_entry
        a, b, c, d, tx, ty = style["matrix"]
        det = a * d - b * c
        if abs(det) < 1e-12:
            return None
        sx_ratio = src_img.width / max(1.0, orig_w)
        sy_ratio = src_img.height / max(1.0, orig_h)
        ma = (d * kx / det) * sx_ratio
        mb = (-c * ky / det) * sx_ratio
        mc = ((d * (x_min - tx) - c * (y_min - ty)) / det) * sx_ratio
        md = (-b * kx / det) * sy_ratio
        me = (a * ky / det) * sy_ratio
        mf = ((-b * (x_min - tx) + a * (y_min - ty)) / det) * sy_ratio
        mc -= (ma + mb) * 0.5
        mf -= (md + me) * 0.5
        resample = (
            Image.Resampling.BILINEAR
            if style["fill_type"] in (0x42, 0x43)
            else Image.Resampling.NEAREST
        )
        if style["fill_type"] in (0x40, 0x42):
            samples = [
                (ma * px + mb * py + mc, md * px + me * py + mf)
                for px, py in (
                    (0, 0), (draw_w - 1, 0),
                    (0, draw_h - 1), (draw_w - 1, draw_h - 1),
                )
            ]
            first_x = math.floor(min(point[0] for point in samples) / src_img.width) - 1
            last_x = math.floor(max(point[0] for point in samples) / src_img.width) + 1
            first_y = math.floor(min(point[1] for point in samples) / src_img.height) - 1
            last_y = math.floor(max(point[1] for point in samples) / src_img.height) + 1
            tile_columns = last_x - first_x + 1
            tile_rows = last_y - first_y + 1
            tile_width = tile_columns * src_img.width
            tile_height = tile_rows * src_img.height
            if tile_width * tile_height > MAX_BITMAP_PIXELS:
                return None
            tiled = Image.new("RGBA", (tile_width, tile_height))
            tiled.paste(src_img, (0, 0))
            filled_width = src_img.width
            while filled_width < tile_width:
                copy_width = min(filled_width, tile_width - filled_width)
                tiled.paste(
                    tiled.crop((0, 0, copy_width, src_img.height)),
                    (filled_width, 0),
                )
                filled_width += copy_width
            filled_height = src_img.height
            while filled_height < tile_height:
                copy_height = min(filled_height, tile_height - filled_height)
                tiled.paste(
                    tiled.crop((0, 0, tile_width, copy_height)),
                    (0, filled_height),
                )
                filled_height += copy_height
            src_img = tiled
            mc -= first_x * (tile_width // tile_columns)
            mf -= first_y * (tile_height // tile_rows)
        return src_img.transform(
            (draw_w, draw_h), Image.Transform.AFFINE,
            (ma, mb, mc, md, me, mf), resample=resample,
        )
    return None


def rasterize_full_shape(
    tag_code: int,
    payload: bytes,
    bounds: tuple[int, int, int, int],
    bitmap_images: dict | None = None,
) -> dict | None:
    if tag_code not in (2, 22, 32, 83):
        return None
    try:
        from PIL import Image, ImageChops, ImageDraw
    except ImportError:
        return None

    character_id = struct.unpack_from("<H", payload)[0]
    _, offset = read_rect(payload, 2)
    if tag_code == 83:
        _, offset = read_rect(payload, offset)
        if offset >= len(payload):
            return None
        offset += 1

    try:
        fill_styles, offset = _parse_fill_styles_table(tag_code, payload, offset)
        line_styles, offset = _parse_line_styles_table(tag_code, payload, offset)
    except SWFError:
        return None
    if offset >= len(payload):
        return None

    reader = BitReader(payload[offset:])
    fill_bits = reader.read(4)
    line_bits = reader.read(4)
    fill0 = fill1 = line_style = 0
    x = y = 0

    layers = []
    current_edges: dict[int, list[tuple[tuple[int, int], tuple[int, int]]]] = collections.defaultdict(list)
    current_strokes: dict[int, list[list[tuple[int, int]]]] = collections.defaultdict(list)
    active_stroke_key = None

    def flush_layer() -> None:
        nonlocal current_edges, current_strokes, active_stroke_key
        if current_edges or current_strokes:
            layers.append((fill_styles, line_styles, current_edges, current_strokes))
        current_edges = collections.defaultdict(list)
        current_strokes = collections.defaultdict(list)
        active_stroke_key = None

    try:
        for _ in range(250000):
            if reader.read(1):
                straight = reader.read(1)
                bit_count = reader.read(4) + 2
                start = (x, y)
                points = []
                if straight:
                    if reader.read(1):
                        dx = reader.signed(bit_count)
                        dy = reader.signed(bit_count)
                    elif reader.read(1):
                        dx, dy = 0, reader.signed(bit_count)
                    else:
                        dx, dy = reader.signed(bit_count), 0
                    x += dx
                    y += dy
                    points.append((x, y))
                else:
                    cx = x + reader.signed(bit_count)
                    cy = y + reader.signed(bit_count)
                    ex = cx + reader.signed(bit_count)
                    ey = cy + reader.signed(bit_count)
                    for sample in range(1, 9):
                        t = sample / 8.0
                        u = 1.0 - t
                        points.append((
                            round(u * u * x + 2 * u * t * cx + t * t * ex),
                            round(u * u * y + 2 * u * t * cy + t * t * ey),
                        ))
                    x, y = ex, ey
                if fill1 > 0:
                    prev = start
                    for pt in points:
                        if prev != pt:
                            current_edges[fill1].append((prev, pt))
                        prev = pt
                if fill0 > 0:
                    prev = points[-1]
                    for pt in reversed([start] + points[:-1]):
                        if prev != pt:
                            current_edges[fill0].append((prev, pt))
                        prev = pt
                if line_style > 0:
                    pts_list = current_strokes[line_style]
                    if not pts_list or pts_list[-1][-1] != start:
                        pts_list.append([start] + points)
                    else:
                        pts_list[-1].extend(points)
            else:
                flags = reader.read(5)
                if flags == 0:
                    break
                if flags & 0x01:
                    move_bits = reader.read(5)
                    x = reader.signed(move_bits)
                    y = reader.signed(move_bits)
                if flags & 0x02:
                    fill0 = reader.read(fill_bits) if fill_bits else 0
                if flags & 0x04:
                    fill1 = reader.read(fill_bits) if fill_bits else 0
                if flags & 0x08:
                    line_style = reader.read(line_bits) if line_bits else 0
                if flags & 0x10:
                    flush_layer()
                    reader.align()
                    new_offset = offset + reader.byte_position
                    fill_styles, new_offset = _parse_fill_styles_table(tag_code, payload, new_offset)
                    line_styles, new_offset = _parse_line_styles_table(tag_code, payload, new_offset)
                    if new_offset >= len(payload):
                        return None
                    offset = new_offset
                    reader = BitReader(payload[offset:])
                    fill_bits = reader.read(4)
                    line_bits = reader.read(4)
                    fill0 = fill1 = line_style = 0
    except SWFError:
        return None

    flush_layer()
    if not layers:
        return None
    return _rasterize_shape_layers(character_id, bounds, layers, bitmap_images)


def _rasterize_shape_layers(
    character_id: int,
    bounds: tuple[int, int, int, int],
    layers: list,
    bitmap_images: dict | None = None,
) -> dict | None:
    try:
        from PIL import Image, ImageChops, ImageDraw
    except ImportError:
        return None

    x_min, x_max, y_min, y_max = bounds
    width = max(1, math.ceil((x_max - x_min) / 20))
    height = max(1, math.ceil((y_max - y_min) / 20))
    scale = min(1.0, MAX_TEXTURE_DIMENSION / width, MAX_TEXTURE_DIMENSION / height)
    image_width = max(1, int(width * scale))
    image_height = max(1, int(height * scale))
    draw_w, draw_h = image_width * 2, image_height * 2
    span_x = max(1, x_max - x_min)
    span_y = max(1, y_max - y_min)

    def to_px(pt: tuple[int, int]) -> tuple[float, float]:
        return (
            (pt[0] - x_min) / span_x * (draw_w - 1),
            (pt[1] - y_min) / span_y * (draw_h - 1),
        )

    canvas = Image.new("RGBA", (draw_w, draw_h), (0, 0, 0, 0))
    bmp_lookup = bitmap_images or {}

    for layer_fills, layer_lines, edges_by_fill, strokes_by_line in layers:
        for fill_idx in sorted(edges_by_fill.keys()):
            if fill_idx <= 0 or fill_idx > len(layer_fills):
                continue
            style = layer_fills[fill_idx - 1]
            segments = edges_by_fill[fill_idx]
            adjacency = collections.defaultdict(list)
            for seg_idx, (s_pt, e_pt) in enumerate(segments):
                adjacency[s_pt].append(seg_idx)
                adjacency[e_pt].append(seg_idx)
            used: set[int] = set()
            mask = Image.new("1", (draw_w, draw_h), 0)
            has_ring = False
            for seed_idx, (first_pt, second_pt) in enumerate(segments):
                if seed_idx in used:
                    continue
                used.add(seed_idx)
                contour = [first_pt, second_pt]
                while len(contour) <= len(segments):
                    if contour[-1] == contour[0]:
                        break
                    cand = next(
                        (idx for idx in adjacency[contour[-1]]
                         if idx not in used and segments[idx][0] == contour[-1]),
                        None,
                    )
                    if cand is None:
                        cand = next(
                            (idx for idx in adjacency[contour[-1]] if idx not in used),
                            None,
                        )
                    if cand is None:
                        break
                    used.add(cand)
                    sp, ep = segments[cand]
                    contour.append(ep if sp == contour[-1] else sp)
                if contour[-1] != contour[0]:
                    contour.append(contour[0])
                if len(contour) < 4:
                    continue
                poly = [to_px(p) for p in contour]
                ring = Image.new("1", (draw_w, draw_h), 0)
                ImageDraw.Draw(ring).polygon(poly, fill=1)
                mask = ImageChops.logical_xor(mask, ring)
                has_ring = True
            if not has_ring:
                continue
            fill_img = _render_fill_image(style, bounds, draw_w, draw_h, bmp_lookup)
            if fill_img is None:
                return None
            if style["type"] == "solid" and style["color"][3] == 255:
                canvas.paste(style["color"], (0, 0), mask)
            else:
                masked = Image.new("RGBA", (draw_w, draw_h), (0, 0, 0, 0))
                masked.paste(fill_img, (0, 0), mask)
                canvas = Image.alpha_composite(canvas, masked)

        px_per_twip = (draw_w / span_x + draw_h / span_y) * 0.5
        for line_idx in sorted(strokes_by_line.keys()):
            if line_idx <= 0 or line_idx > len(layer_lines):
                continue
            lstyle = layer_lines[line_idx - 1]
            col = lstyle["color"]
            if col[3] == 0:
                continue
            stroke_w = max(1, round(lstyle["width"] * px_per_twip))
            stroke_mask = Image.new("L", (draw_w, draw_h), 0)
            draw_stroke = ImageDraw.Draw(stroke_mask)
            for polyline in strokes_by_line[line_idx]:
                if len(polyline) < 2:
                    continue
                px_pts = [to_px(p) for p in polyline]
                _draw_shape_stroke(draw_stroke, px_pts, 255, stroke_w, lstyle)
            stroke_fill = lstyle.get("fill_style") or {"type": "solid", "color": col}
            stroke_image = _render_fill_image(stroke_fill, bounds, draw_w, draw_h, bmp_lookup)
            if stroke_image is None:
                return None
            stroke_image.putalpha(ImageChops.multiply(stroke_image.getchannel("A"), stroke_mask))
            canvas = Image.alpha_composite(canvas, stroke_image)

    canvas = canvas.resize((image_width, image_height), Image.Resampling.LANCZOS)
    return {
        "character_id": character_id,
        "width": width,
        "height": height,
        "image_width": image_width,
        "image_height": image_height,
        "extension": "png",
        "data": encode_rgba_png(image_width, image_height, canvas.tobytes()),
        "asset_type": "bitmap",
    }


def parse_shape(
    tag_code: int, payload: bytes
) -> tuple[int, tuple[int, int, int, int], int | None, bool, int | None, tuple[int, list[tuple[int, int, int, int, int]]] | None]:
    if len(payload) < 3:
        raise SWFError(f"définition de forme {tag_code} tronquée")
    character_id = struct.unpack_from("<H", payload)[0]
    bounds, offset = read_rect(payload, 2)
    if tag_code == 83:
        _, offset = read_rect(payload, offset)
        offset += 1
    color, _, gradient_approximated, bitmap_id, gradient = first_fill_color(tag_code, payload, offset)
    return character_id, bounds, color, gradient_approximated, bitmap_id, gradient


def parse_morph_shape_bounds(
    payload: bytes, tag_code: int
) -> tuple[int, tuple[int, int, int, int], tuple[int, int, int, int], int, int]:
    """Return endpoints for a conservative animated solid-bounds approximation."""
    if len(payload) < 8:
        raise SWFError("DefineMorphShape tronqué")
    character_id = struct.unpack_from("<H", payload)[0]
    start_bounds, offset = read_rect(payload, 2)
    end_bounds, offset = read_rect(payload, offset)
    if tag_code == 84:
        _, offset = read_rect(payload, offset)
        _, offset = read_rect(payload, offset)
        if offset >= len(payload):
            raise SWFError("options DefineMorphShape2 tronquées")
        offset += 1
    if offset + 4 > len(payload):
        raise SWFError("MorphOffset tronqué")
    offset += 4
    if offset >= len(payload):
        raise SWFError("styles DefineMorphShape absents")
    fill_count = payload[offset]
    offset += 1
    if fill_count == 0xFF:
        if offset + 2 > len(payload):
            raise SWFError("compte de remplissages morphés tronqué")
        fill_count = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    start_color = end_color = 0x808080FF
    if fill_count and offset < len(payload):
        fill_type = payload[offset]
        offset += 1
        if fill_type == 0 and offset + 8 <= len(payload):
            start = payload[offset:offset + 4]
            end = payload[offset + 4:offset + 8]
            start_color = int.from_bytes(start, "big")
            end_color = int.from_bytes(end, "big")
        elif fill_type in (0x10, 0x12, 0x13):
            start_color = end_color = 0x808080FF
            try:
                _, offset = read_matrix_at(payload, offset)
                _, offset = read_matrix_at(payload, offset)
                if offset < len(payload):
                    num_records = payload[offset] & 0x0F
                    offset += 1
                    if num_records > 0 and offset + 10 <= len(payload):
                        start_color = int.from_bytes(payload[offset + 1:offset + 5], "big")
                        end_color = int.from_bytes(payload[offset + 6:offset + 10], "big")
            except SWFError:
                pass
        elif 0x40 <= fill_type <= 0x43:
            start_color = end_color = 0x808080FF
        else:
            raise SWFError(f"type de remplissage morphé inconnu: 0x{fill_type:02x}")
    return character_id, start_bounds, end_bounds, start_color, end_color


def _lerp_color(c0: tuple[int, int, int, int], c1: tuple[int, int, int, int], t: float) -> tuple[int, int, int, int]:
    return (
        max(0, min(255, round(c0[0] + (c1[0] - c0[0]) * t))),
        max(0, min(255, round(c0[1] + (c1[1] - c0[1]) * t))),
        max(0, min(255, round(c0[2] + (c1[2] - c0[2]) * t))),
        max(0, min(255, round(c0[3] + (c1[3] - c0[3]) * t))),
    )


def _lerp_matrix(m0: tuple[float, ...], m1: tuple[float, ...], t: float) -> tuple[float, ...]:
    return tuple(a + (b - a) * t for a, b in zip(m0, m1))


def _decode_morph_edges(data: bytes) -> list[tuple]:
    reader = BitReader(data)
    fill_bits = reader.read(4)
    line_bits = reader.read(4)
    x = y = 0
    fill0 = fill1 = line_style = 0
    ops: list[tuple] = []
    for _ in range(250000):
        if reader.read(1):
            straight = reader.read(1)
            bit_count = reader.read(4) + 2
            sx, sy = x, y
            if straight:
                if reader.read(1):
                    dx = reader.signed(bit_count)
                    dy = reader.signed(bit_count)
                elif reader.read(1):
                    dx, dy = 0, reader.signed(bit_count)
                else:
                    dx, dy = reader.signed(bit_count), 0
                x += dx
                y += dy
                ops.append(("line", sx, sy, x, y))
            else:
                cx = sx + reader.signed(bit_count)
                cy = sy + reader.signed(bit_count)
                x = cx + reader.signed(bit_count)
                y = cy + reader.signed(bit_count)
                ops.append(("curve", sx, sy, cx, cy, x, y))
        else:
            flags = reader.read(5)
            if flags == 0:
                break
            if flags & 0x01:
                move_bits = reader.read(5)
                x = reader.signed(move_bits)
                y = reader.signed(move_bits)
                ops.append(("move", x, y))
            if flags & 0x02:
                fill0 = reader.read(fill_bits)
            if flags & 0x04:
                fill1 = reader.read(fill_bits)
            if flags & 0x08:
                line_style = reader.read(line_bits)
            if flags & 0x02 or flags & 0x04 or flags & 0x08:
                ops.append(("style", fill0, fill1, line_style))
            if flags & 0x10:
                raise SWFError("NewStyles dans MorphShape non géré")
    return ops


def parse_morph_shape_def(payload: bytes, tag_code: int) -> dict | None:
    """Parse DefineMorphShape (46) / DefineMorphShape2 (84) into interpolatable vector data."""
    if len(payload) < 8:
        return None
    try:
        character_id = struct.unpack_from("<H", payload)[0]
        start_bounds, offset = read_rect(payload, 2)
        end_bounds, offset = read_rect(payload, offset)
        if tag_code == 84:
            _, offset = read_rect(payload, offset)
            _, offset = read_rect(payload, offset)
            if offset >= len(payload):
                return None
            offset += 1
        if offset + 4 > len(payload):
            return None
        morph_offset = struct.unpack_from("<I", payload, offset)[0]
        offset += 4
        end_edges_offset = offset + morph_offset
        if end_edges_offset > len(payload):
            return None

        def read_count() -> int:
            nonlocal offset
            if offset >= len(payload):
                raise SWFError("style count tronqué")
            c = payload[offset]
            offset += 1
            if c == 0xFF:
                if offset + 2 > len(payload):
                    raise SWFError("extended style count tronqué")
                c = struct.unpack_from("<H", payload, offset)[0]
                offset += 2
            return c

        def read_morph_fill() -> dict:
            nonlocal offset
            if offset >= len(payload):
                raise SWFError("morph fill tronqué")
            ft = payload[offset]
            offset += 1
            if ft == 0x00:
                if offset + 8 > len(payload):
                    raise SWFError("morph solid fill tronqué")
                sc = tuple(payload[offset:offset + 4])
                ec = tuple(payload[offset + 4:offset + 8])
                offset += 8
                return {"type": "solid", "start": sc, "end": ec}
            if ft in (0x10, 0x12, 0x13):
                sm, offset = read_full_matrix_at(payload, offset)
                em, offset = read_full_matrix_at(payload, offset)
                if offset >= len(payload):
                    raise SWFError("morph gradient tronqué")
                flags = payload[offset]
                offset += 1
                num_stops = flags & 0x0F
                stops = []
                for _ in range(num_stops):
                    if offset + 10 > len(payload):
                        raise SWFError("morph gradient stop tronqué")
                    sr = payload[offset]
                    sc = tuple(payload[offset + 1:offset + 5])
                    er = payload[offset + 5]
                    ec = tuple(payload[offset + 6:offset + 10])
                    offset += 10
                    stops.append((sr, sc, er, ec))
                sfp = efp = 0.0
                if ft == 0x13:
                    if offset + 4 > len(payload):
                        raise SWFError("morph focal point tronqué")
                    sfp = struct.unpack_from("<h", payload, offset)[0] / 256.0
                    efp = struct.unpack_from("<h", payload, offset + 2)[0] / 256.0
                    offset += 4
                return {
                    "type": "radial" if ft in (0x12, 0x13) else "linear",
                    "fill_type": ft,
                    "spread": (flags >> 6) & 0x03,
                    "interp": (flags >> 4) & 0x03,
                    "start_matrix": sm,
                    "end_matrix": em,
                    "stops": stops,
                    "start_focal": sfp,
                    "end_focal": efp,
                }
            if 0x40 <= ft <= 0x43:
                if offset + 2 > len(payload):
                    raise SWFError("morph bitmap fill tronqué")
                bmp_id = struct.unpack_from("<H", payload, offset)[0]
                offset += 2
                sm, offset = read_full_matrix_at(payload, offset)
                em, offset = read_full_matrix_at(payload, offset)
                return {
                    "type": "bitmap",
                    "fill_type": ft,
                    "bitmap_id": bmp_id,
                    "repeat": ft in (0x40, 0x42),
                    "smoothed": ft in (0x40, 0x41),
                    "start_matrix": sm,
                    "end_matrix": em,
                }
            raise SWFError(f"morph fill inconnu 0x{ft:02x}")

        fill_count = read_count()
        morph_fills = [read_morph_fill() for _ in range(fill_count)]
        line_count = read_count()
        morph_lines = []
        for _ in range(line_count):
            if offset + 4 > len(payload):
                raise SWFError("morph line tronqué")
            sw, ew = struct.unpack_from("<HH", payload, offset)
            offset += 4
            if tag_code == 84:
                if offset + 2 > len(payload):
                    raise SWFError("morph line2 flags tronqués")
                lflags = struct.unpack_from("<H", payload, offset)[0]
                offset += 2
                start_cap = (lflags >> 14) & 0x03
                join_style = (lflags >> 12) & 0x03
                has_fill = bool(lflags & 0x0800)
                end_cap = (lflags >> 1) & 0x03
                miter_limit = 3.0
                if join_style == 2:
                    if offset + 2 > len(payload):
                        raise SWFError("morph miter tronqué")
                    miter_limit = struct.unpack_from("<H", payload, offset)[0] / 256.0
                    offset += 2
                if has_fill:
                    lfill = read_morph_fill()
                    sc = ec = (0, 0, 0, 255)
                else:
                    if offset + 8 > len(payload):
                        raise SWFError("morph line2 color tronqué")
                    sc = tuple(payload[offset:offset + 4])
                    ec = tuple(payload[offset + 4:offset + 8])
                    offset += 8
                    lfill = None
                morph_lines.append({
                    "start_width": sw, "end_width": ew,
                    "start_color": sc, "end_color": ec,
                    "fill": lfill, "start_cap": start_cap,
                    "end_cap": end_cap, "join_style": join_style,
                    "miter_limit": miter_limit,
                })
            else:
                if offset + 8 > len(payload):
                    raise SWFError("morph line color tronqué")
                sc = tuple(payload[offset:offset + 4])
                ec = tuple(payload[offset + 4:offset + 8])
                offset += 8
                morph_lines.append({
                    "start_width": sw, "end_width": ew,
                    "start_color": sc, "end_color": ec,
                    "fill": None, "start_cap": 0, "end_cap": 0,
                    "join_style": 0, "miter_limit": 3.0,
                })

        if offset > end_edges_offset:
            return None
        start_ops = _decode_morph_edges(payload[offset:end_edges_offset])
        end_ops = _decode_morph_edges(payload[end_edges_offset:])
        return {
            "character_id": character_id,
            "start_bounds": start_bounds,
            "end_bounds": end_bounds,
            "morph_fills": morph_fills,
            "morph_lines": morph_lines,
            "start_ops": start_ops,
            "end_ops": end_ops,
        }
    except SWFError:
        return None


def rasterize_morph_shape(
    morph_def: dict,
    ratio: int,
    bitmap_images: dict | None = None,
) -> dict | None:
    t = max(0, min(65535, ratio)) / 65535.0

    def eval_fill(mf: dict) -> dict:
        ft = mf["type"]
        if ft == "solid":
            return {"type": "solid", "color": _lerp_color(mf["start"], mf["end"], t)}
        if ft in ("linear", "radial"):
            return {
                "type": "gradient",
                "fill_type": mf["fill_type"],
                "spread": mf["spread"],
                "interp": mf["interp"],
                "matrix": _lerp_matrix(mf["start_matrix"], mf["end_matrix"], t),
                "stops": [
                    (round(sr + (er - sr) * t), *_lerp_color(sc, ec, t))
                    for sr, sc, er, ec in mf["stops"]
                ],
                "focal": mf["start_focal"] + (mf["end_focal"] - mf["start_focal"]) * t,
            }
        return {
            "type": "bitmap",
            "fill_type": mf["fill_type"],
            "bitmap_id": mf["bitmap_id"],
            "repeat": mf["repeat"],
            "smoothed": mf["smoothed"],
            "matrix": _lerp_matrix(mf["start_matrix"], mf["end_matrix"], t),
        }

    fill_styles = [eval_fill(mf) for mf in morph_def["morph_fills"]]
    line_styles = []
    for ml in morph_def["morph_lines"]:
        fs = eval_fill(ml["fill"]) if ml["fill"] is not None else None
        col = fs["color"] if (fs and fs["type"] == "solid") else _lerp_color(ml["start_color"], ml["end_color"], t)
        line_styles.append({
            "width": round(ml["start_width"] + (ml["end_width"] - ml["start_width"]) * t),
            "color": col,
            "fill_style": fs,
            "start_cap": ml["start_cap"],
            "end_cap": ml["end_cap"],
            "join_style": ml["join_style"],
            "miter_limit": ml["miter_limit"],
        })

    end_edges = [op for op in morph_def["end_ops"] if op[0] in ("line", "curve")]
    end_idx = 0
    fill0 = fill1 = line_style = 0
    edges_by_fill: dict[int, list[tuple[tuple[int, int], tuple[int, int]]]] = collections.defaultdict(list)
    strokes_by_line: dict[int, list[list[tuple[int, int]]]] = collections.defaultdict(list)
    active_stroke_key = None

    def interp_pt(sx: int, sy: int, ex: int, ey: int) -> tuple[int, int]:
        return (round(sx + (ex - sx) * t), round(sy + (ey - sy) * t))

    for sop in morph_def["start_ops"]:
        kind = sop[0]
        if kind == "style":
            _, fill0, fill1, line_style = sop
            active_stroke_key = None
        elif kind == "move":
            active_stroke_key = None
        elif kind == "line":
            _, sx0, sy0, sx1, sy1 = sop
            if end_idx < len(end_edges):
                eop = end_edges[end_idx]
                end_idx += 1
                if eop[0] == "line":
                    _, ex0, ey0, ex1, ey1 = eop
                else:
                    _, ex0, ey0, _, _, ex1, ey1 = eop
            else:
                ex0, ey0, ex1, ey1 = sx0, sy0, sx1, sy1
            p0 = interp_pt(sx0, sy0, ex0, ey0)
            p1 = interp_pt(sx1, sy1, ex1, ey1)
            if fill0:
                edges_by_fill[fill0].append((p1, p0))
            if fill1:
                edges_by_fill[fill1].append((p0, p1))
            if line_style:
                if active_stroke_key == line_style and strokes_by_line[line_style] and strokes_by_line[line_style][-1][-1] == p0:
                    strokes_by_line[line_style][-1].append(p1)
                else:
                    strokes_by_line[line_style].append([p0, p1])
                active_stroke_key = line_style
        elif kind == "curve":
            _, sx0, sy0, scx, scy, sx1, sy1 = sop
            if end_idx < len(end_edges):
                eop = end_edges[end_idx]
                end_idx += 1
                if eop[0] == "curve":
                    _, ex0, ey0, ecx, ecy, ex1, ey1 = eop
                else:
                    _, ex0, ey0, ex1, ey1 = eop
                    ecx = (ex0 + ex1) // 2
                    ecy = (ey0 + ey1) // 2
            else:
                ex0, ey0, ecx, ecy, ex1, ey1 = sx0, sy0, scx, scy, sx1, sy1
            p0 = interp_pt(sx0, sy0, ex0, ey0)
            pc = interp_pt(scx, scy, ecx, ecy)
            p1 = interp_pt(sx1, sy1, ex1, ey1)
            pts = [p0]
            for step in range(1, 9):
                u = step / 8.0
                inv = 1.0 - u
                pts.append((
                    round(inv * inv * p0[0] + 2 * inv * u * pc[0] + u * u * p1[0]),
                    round(inv * inv * p0[1] + 2 * inv * u * pc[1] + u * u * p1[1]),
                ))
            for a, b in zip(pts, pts[1:]):
                if fill0:
                    edges_by_fill[fill0].append((b, a))
                if fill1:
                    edges_by_fill[fill1].append((a, b))
            if line_style:
                if active_stroke_key == line_style and strokes_by_line[line_style] and strokes_by_line[line_style][-1][-1] == p0:
                    strokes_by_line[line_style][-1].extend(pts[1:])
                else:
                    strokes_by_line[line_style].append(pts)
                active_stroke_key = line_style

    if not edges_by_fill and not strokes_by_line:
        return None
    bounds = tuple(
        round(a + (b - a) * t)
        for a, b in zip(morph_def["start_bounds"], morph_def["end_bounds"])
    )
    if bounds[1] <= bounds[0] or bounds[3] <= bounds[2]:
        all_pts = [pt for segs in edges_by_fill.values() for seg in segs for pt in seg]
        all_pts.extend(pt for pls in strokes_by_line.values() for pl in pls for pt in pl)
        if not all_pts:
            return None
        bounds = (
            min(p[0] for p in all_pts),
            max(p[0] for p in all_pts) + 20,
            min(p[1] for p in all_pts),
            max(p[1] for p in all_pts) + 20,
        )
    return _rasterize_shape_layers(
        morph_def["character_id"], bounds,
        [(fill_styles, line_styles, edges_by_fill, strokes_by_line)],
        bitmap_images,
    )


def _png_chunk(kind: bytes, data: bytes) -> bytes:
    body = kind + data
    return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)


def encode_rgba_png(width: int, height: int, pixels: bytes) -> bytes:
    if width <= 0 or height <= 0 or width * height > MAX_BITMAP_PIXELS or len(pixels) != width * height * 4:
        raise SWFError("dimensions ou données bitmap hors limites")
    scanlines = b"".join(
        b"\0" + pixels[y * width * 4:(y + 1) * width * 4]
        for y in range(height)
    )
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", header) + _png_chunk(b"IDAT", zlib.compress(scanlines, 6)) + _png_chunk(b"IEND", b"")


def resize_rgba_to_texture_limit(width: int, height: int, pixels: bytes) -> tuple[int, int, bytes]:
    scale = min(1.0, MAX_TEXTURE_DIMENSION / width, MAX_TEXTURE_DIMENSION / height)
    if scale == 1.0:
        return width, height, pixels
    target_width = max(1, int(width * scale))
    target_height = max(1, int(height * scale))
    output = bytearray(target_width * target_height * 4)
    for y in range(target_height):
        y0, y1 = y * height // target_height, max(y * height // target_height + 1, (y + 1) * height // target_height)
        for x in range(target_width):
            x0, x1 = x * width // target_width, max(x * width // target_width + 1, (x + 1) * width // target_width)
            premultiplied = [0, 0, 0]
            alpha_sum = 0
            count = (x1 - x0) * (y1 - y0)
            for source_y in range(y0, y1):
                row_start = (source_y * width + x0) * 4
                for source_x in range(x0, x1):
                    index = row_start + (source_x - x0) * 4
                    alpha = pixels[index + 3]
                    alpha_sum += alpha
                    for channel in range(3):
                        premultiplied[channel] += pixels[index + channel] * alpha
            destination = (y * target_width + x) * 4
            average_alpha = (alpha_sum + count // 2) // count
            if alpha_sum:
                rgb = [(value + alpha_sum // 2) // alpha_sum for value in premultiplied]
            else:
                rgb = [0, 0, 0]
            output[destination:destination + 4] = bytes((*rgb, average_alpha))
    return target_width, target_height, bytes(output)


def resize_alpha_plane(
    alpha: bytes, width: int, height: int, target_width: int, target_height: int
) -> bytes:
    if len(alpha) != width * height:
        raise SWFError("plan alpha de dimensions incorrectes")
    if (width, height) == (target_width, target_height):
        return alpha
    output = bytearray(target_width * target_height)
    for y in range(target_height):
        y0 = y * height // target_height
        y1 = max(y0 + 1, (y + 1) * height // target_height)
        for x in range(target_width):
            x0 = x * width // target_width
            x1 = max(x0 + 1, (x + 1) * width // target_width)
            total = sum(alpha[row * width + col] for row in range(y0, y1) for col in range(x0, x1))
            count = (y1 - y0) * (x1 - x0)
            output[y * target_width + x] = (total + count // 2) // count
    return bytes(output)


def decode_lossless_bitmap(tag_code: int, payload: bytes) -> dict:
    if len(payload) < 7:
        raise SWFError("définition bitmap sans perte tronquée")
    character_id, bitmap_format, width, height = struct.unpack_from("<HBHH", payload)
    if width <= 0 or height <= 0 or width * height > MAX_BITMAP_PIXELS:
        raise SWFError("dimensions bitmap sans perte hors limites")
    offset = 7
    color_count = 0
    if bitmap_format == 3:
        if offset >= len(payload):
            raise SWFError("taille de palette bitmap absente")
        color_count = payload[offset] + 1
        offset += 1
    try:
        raw = zlib.decompress(payload[offset:])
    except zlib.error as exc:
        raise SWFError(f"données bitmap zlib invalides: {exc}") from exc
    pixels = bytearray(width * height * 4)
    is_alpha = tag_code == 36
    if bitmap_format == 3:
        color_stride = 4 if is_alpha else 3
        palette_size = color_count * color_stride
        row_stride = (width + 3) & ~3
        if len(raw) < palette_size + row_stride * height:
            raise SWFError("palette ou indices bitmap tronqués")
        palette = []
        for index in range(color_count):
            entry = raw[index * color_stride:(index + 1) * color_stride]
            palette.append((entry[0], entry[1], entry[2], entry[3] if is_alpha else 255))
        indices = palette_size
        for y in range(height):
            row = raw[indices + y * row_stride:indices + y * row_stride + width]
            for x, palette_index in enumerate(row):
                if palette_index >= color_count:
                    raise SWFError("indice palette bitmap hors limites")
                pixels[(y * width + x) * 4:(y * width + x + 1) * 4] = bytes(palette[palette_index])
    elif bitmap_format == 4 and tag_code == 20:
        row_stride = ((width * 2 + 3) // 4) * 4
        if len(raw) < row_stride * height:
            raise SWFError("pixels RGB15 bitmap tronqués")
        for y in range(height):
            for x in range(width):
                value = struct.unpack_from("<H", raw, y * row_stride + x * 2)[0] & 0x7FFF
                red = ((value >> 10) & 31) * 255 // 31
                green = ((value >> 5) & 31) * 255 // 31
                blue = (value & 31) * 255 // 31
                pixels[(y * width + x) * 4:(y * width + x + 1) * 4] = bytes((red, green, blue, 255))
    elif bitmap_format == 5:
        required = width * height * 4
        if len(raw) < required:
            raise SWFError("pixels ARGB bitmap tronqués")
        for index in range(width * height):
            a, r, g, b = raw[index * 4:index * 4 + 4]
            if is_alpha and a:
                r = min(255, (r * 255 + a // 2) // a)
                g = min(255, (g * 255 + a // 2) // a)
                b = min(255, (b * 255 + a // 2) // a)
            elif not is_alpha:
                a = 255
            pixels[index * 4:index * 4 + 4] = bytes((r, g, b, a))
    else:
        raise SWFError(f"format bitmap sans perte non pris en charge: {bitmap_format}")
    image_width, image_height, image_pixels = resize_rgba_to_texture_limit(width, height, bytes(pixels))
    return {
        "character_id": character_id, "width": width, "height": height,
        "image_width": image_width, "image_height": image_height,
        "extension": "png", "data": encode_rgba_png(image_width, image_height, image_pixels),
        "asset_type": "bitmap",
    }


def jpeg_dimensions(data: bytes) -> tuple[int, int]:
    if len(data) < 4 or data[:2] != b"\xff\xd8":
        raise SWFError("données JPEG invalides")
    offset = 2
    while offset + 4 <= len(data):
        while offset < len(data) and data[offset] != 0xFF:
            offset += 1
        while offset < len(data) and data[offset] == 0xFF:
            offset += 1
        if offset >= len(data):
            break
        marker = data[offset]
        offset += 1
        if marker in (0xD8, 0xD9) or 0xD0 <= marker <= 0xD7:
            continue
        if offset + 2 > len(data):
            break
        segment_length = int.from_bytes(data[offset:offset + 2], "big")
        if segment_length < 2 or offset + segment_length > len(data):
            break
        if marker in (0xC0, 0xC1, 0xC2, 0xC3, 0xC5, 0xC6, 0xC7, 0xC9, 0xCA, 0xCB, 0xCD, 0xCE, 0xCF):
            if segment_length < 7:
                break
            height, width = struct.unpack_from(">HH", data, offset + 3)
            if width and height and width * height <= MAX_BITMAP_PIXELS:
                return width, height
            break
        offset += segment_length
    raise SWFError("dimensions JPEG absentes ou hors limites")


def normalize_swf_jpeg(data: bytes) -> bytes:
    # Some older SWF encoders prepend an EOI and duplicate the following SOI.
    while data.startswith(b"\xff\xd9"):
        data = data[2:]
    while data.startswith(b"\xff\xd8\xff\xd8"):
        data = data[2:]
    return data


def decode_jpeg_rgba(ffmpeg: str, data: bytes, width: int, height: int) -> bytes:
    try:
        from PIL import Image
    except ImportError:
        Image = None
    if Image is not None:
        try:
            with Image.open(io.BytesIO(data)) as image:
                rgba_image = image.convert("RGBA")
                if rgba_image.size == (width, height):
                    return rgba_image.tobytes()
        except Exception:
            pass
    command = [
        ffmpeg, "-loglevel", "error", "-i", "pipe:0", "-frames:v", "1",
        "-f", "rawvideo", "-pix_fmt", "rgba", "pipe:1",
    ]
    try:
        decoded = subprocess.run(command, input=data, capture_output=True,
                                  check=False, timeout=120)
    except subprocess.TimeoutExpired as exc:
        raise SWFError("décodage JPEG bitmap trop long") from exc
    expected = width * height * 4
    if decoded.returncode != 0 or len(decoded.stdout) != expected:
        detail = decoded.stderr.decode("utf-8", errors="replace").strip()
        raise SWFError(f"échec du décodage JPEG bitmap: {detail[:160]}")
    return decoded.stdout


def decode_swf_video_stream(
    ffmpeg: str,
    codec_id: int,
    width: int,
    height: int,
    fps: float,
    packets: list[tuple[int, bytes]],
) -> list[bytes]:
    if codec_id not in (2, 3, 4, 5):
        raise SWFError(f"codec vidéo SWF non pris en charge: {codec_id}")
    if width <= 0 or height <= 0 or width * height > MAX_BITMAP_PIXELS:
        raise SWFError("dimensions vidéo SWF hors limites")
    if not packets or len(packets) > MAX_VIDEO_FRAME_COUNT:
        raise SWFError("nombre de frames vidéo SWF hors limites")
    frame_bytes = width * height * 4
    if frame_bytes * len(packets) > MAX_VIDEO_DECODE_BYTES:
        raise SWFError("décodage vidéo SWF dépasse la limite mémoire")

    flv = bytearray(b"FLV\x01\x01\x00\x00\x00\x09\x00\x00\x00\x00")
    for index, (_, packet) in enumerate(packets):
        if not packet:
            raise SWFError("frame vidéo SWF vide")
        timestamp = max(0, round(index * 1000 / fps))
        if timestamp > 0xFFFFFFFF:
            raise SWFError("durée vidéo SWF hors limites")
        tag_data = bytes((((1 if index == 0 else 2) << 4) | codec_id,)) + packet
        if len(tag_data) > 0xFFFFFF:
            raise SWFError("frame vidéo SWF trop volumineuse")
        flv.extend(b"\x09")
        flv.extend(len(tag_data).to_bytes(3, "big"))
        flv.extend((timestamp & 0xFFFFFF).to_bytes(3, "big"))
        flv.append((timestamp >> 24) & 0xFF)
        flv.extend(b"\x00\x00\x00")
        flv.extend(tag_data)
        flv.extend((11 + len(tag_data)).to_bytes(4, "big"))

    command = [
        ffmpeg, "-loglevel", "error", "-f", "flv", "-i", "pipe:0",
        "-an", "-vsync", "0", "-f", "rawvideo", "-pix_fmt", "rgba", "pipe:1",
    ]
    try:
        decoded = subprocess.run(
            command, input=bytes(flv), capture_output=True, check=False, timeout=120
        )
    except subprocess.TimeoutExpired as exc:
        raise SWFError("décodage vidéo SWF trop long") from exc
    expected_size = frame_bytes * len(packets)
    if decoded.returncode != 0 or len(decoded.stdout) != expected_size:
        detail = decoded.stderr.decode("utf-8", errors="replace").strip()
        raise SWFError(f"échec du décodage vidéo SWF: {detail[:160]}")
    images = []
    for index in range(len(packets)):
        pixels = decoded.stdout[index * frame_bytes:(index + 1) * frame_bytes]
        image_width, image_height, pixels = resize_rgba_to_texture_limit(
            width, height, pixels
        )
        images.append(encode_rgba_png(image_width, image_height, pixels))
    return images


def make_jpeg_asset(character_id: int, data: bytes) -> dict:
    width, height = jpeg_dimensions(data)
    try:
        from PIL import Image
    except ImportError:
        Image = None
    if Image is not None:
        try:
            with Image.open(io.BytesIO(data)) as image:
                rgba = image.convert("RGBA")
                rgba.load()
                image_width, image_height, pixels = resize_rgba_to_texture_limit(
                    width, height, rgba.tobytes()
                )
                return {
                    "character_id": character_id, "width": width, "height": height,
                    "image_width": image_width, "image_height": image_height,
                    "extension": "png",
                    "data": encode_rgba_png(image_width, image_height, pixels),
                    "asset_type": "bitmap",
                }
        except Exception as exc:
            raise SWFError(f"décodage JPEG {character_id} impossible: {exc}") from exc
    return {
        "character_id": character_id, "width": width, "height": height,
        "extension": "jpg", "data": data,
        "asset_type": "bitmap",
    }

def _paeth_predictor(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def decode_png_rgba(data: bytes) -> tuple[int, int, bytes] | None:
    """Pure-Python PNG decoder supporting 8-bit RGB, RGBA, Grayscale, Gray+Alpha, and Indexed."""
    if len(data) < 33 or data[:8] != b"\x89PNG\r\n\x1a\n":
        return None
    pos = 8
    width = height = bit_depth = color_type = interlace = 0
    palette: list[tuple[int, int, int, int]] = []
    trns = b""
    idat_chunks: list[bytes] = []
    while pos + 12 <= len(data):
        length = struct.unpack_from(">I", data, pos)[0]
        ctype = data[pos + 4:pos + 8]
        cdata_start = pos + 8
        cdata_end = cdata_start + length
        if cdata_end + 4 > len(data):
            return None
        cdata = data[cdata_start:cdata_end]
        pos = cdata_end + 4
        if ctype == b"IHDR" and len(cdata) >= 13:
            width, height, bit_depth, color_type, _, _, interlace = struct.unpack_from(">IIBBBBB", cdata)
            if interlace != 0 or bit_depth != 8 or width <= 0 or height <= 0:
                return None
        elif ctype == b"PLTE":
            palette = [(cdata[i], cdata[i + 1], cdata[i + 2], 255) for i in range(0, len(cdata) - 2, 3)]
        elif ctype == b"tRNS":
            trns = cdata
        elif ctype == b"IDAT":
            idat_chunks.append(cdata)
        elif ctype == b"IEND":
            break
    if width <= 0 or height <= 0 or not idat_chunks or width * height > MAX_BITMAP_PIXELS:
        return None
    if color_type == 3 and trns:
        for i, a in enumerate(trns):
            if i < len(palette):
                r, g, b, _ = palette[i]
                palette[i] = (r, g, b, a)
    bpp_map = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
    bpp = bpp_map.get(color_type)
    if bpp is None:
        return None
    raw = zlib.decompress(b"".join(idat_chunks))
    stride = width * bpp
    if len(raw) < height * (1 + stride):
        return None
    recon = bytearray(height * stride)
    for y in range(height):
        ftype = raw[y * (1 + stride)]
        row_in = y * (1 + stride) + 1
        row_out = y * stride
        prev_out = (y - 1) * stride
        for x in range(stride):
            val = raw[row_in + x]
            a = recon[row_out + x - bpp] if x >= bpp else 0
            b = recon[prev_out + x] if y > 0 else 0
            c = recon[prev_out + x - bpp] if (y > 0 and x >= bpp) else 0
            if ftype == 0:
                recon[row_out + x] = val
            elif ftype == 1:
                recon[row_out + x] = (val + a) & 0xFF
            elif ftype == 2:
                recon[row_out + x] = (val + b) & 0xFF
            elif ftype == 3:
                recon[row_out + x] = (val + ((a + b) >> 1)) & 0xFF
            elif ftype == 4:
                recon[row_out + x] = (val + _paeth_predictor(a, b, c)) & 0xFF
            else:
                return None
    out = bytearray(width * height * 4)
    if color_type == 6:
        out[:] = recon[:width * height * 4]
    elif color_type == 2:
        for i in range(width * height):
            out[i * 4:i * 4 + 3] = recon[i * 3:i * 3 + 3]
            out[i * 4 + 3] = 255
    elif color_type == 0:
        for i in range(width * height):
            v = recon[i]
            out[i * 4:i * 4 + 4] = bytes((v, v, v, 255))
    elif color_type == 4:
        for i in range(width * height):
            v, a = recon[i * 2], recon[i * 2 + 1]
            out[i * 4:i * 4 + 4] = bytes((v, v, v, a))
    elif color_type == 3:
        for i in range(width * height):
            idx = recon[i]
            r, g, b, a = palette[idx] if idx < len(palette) else (0, 0, 0, 255)
            out[i * 4:i * 4 + 4] = bytes((r, g, b, a))
    return width, height, bytes(out)


def apply_jpeg_deblocking(rgba: bytearray, width: int, height: int, deblock: int) -> None:
    """Apply an 8x8 JPEG block-boundary deblocking filter (SWF DefineBitsJPEG4)."""
    if deblock <= 0 or width < 16 or height < 16:
        return
    strength = min(1.0, (deblock / 256.0) * 0.5)
    threshold = max(8, min(64, int(12 + (deblock / 256.0) * 16)))
    # Vertical block boundaries (x = 8, 16, ...)
    for y in range(height):
        row = y * width * 4
        for bx in range(8, width - 1, 8):
            p1 = row + (bx - 2) * 4
            p0 = row + (bx - 1) * 4
            q0 = row + bx * 4
            q1 = row + (bx + 1) * 4
            for c in range(3):
                diff = abs(rgba[p0 + c] - rgba[q0 + c])
                if 0 < diff < threshold:
                    delta = (rgba[q0 + c] - rgba[p0 + c]) * strength * 0.5
                    rgba[p0 + c] = max(0, min(255, int(round(rgba[p0 + c] + delta))))
                    rgba[q0 + c] = max(0, min(255, int(round(rgba[q0 + c] - delta))))
                    rgba[p1 + c] = max(0, min(255, int(round(rgba[p1 + c] + delta * 0.5))))
                    rgba[q1 + c] = max(0, min(255, int(round(rgba[q1 + c] - delta * 0.5))))
    # Horizontal block boundaries (y = 8, 16, ...)
    for by in range(8, height - 1, 8):
        for x in range(width):
            p1 = ((by - 2) * width + x) * 4
            p0 = ((by - 1) * width + x) * 4
            q0 = (by * width + x) * 4
            q1 = ((by + 1) * width + x) * 4
            for c in range(3):
                diff = abs(rgba[p0 + c] - rgba[q0 + c])
                if 0 < diff < threshold:
                    delta = (rgba[q0 + c] - rgba[p0 + c]) * strength * 0.5
                    rgba[p0 + c] = max(0, min(255, int(round(rgba[p0 + c] + delta))))
                    rgba[q0 + c] = max(0, min(255, int(round(rgba[q0 + c] - delta))))
                    rgba[p1 + c] = max(0, min(255, int(round(rgba[p1 + c] + delta * 0.5))))
                    rgba[q1 + c] = max(0, min(255, int(round(rgba[q1 + c] - delta * 0.5))))


def make_swf_bitmap_asset(character_id: int, data: bytes) -> dict:
    data = normalize_swf_jpeg(data)
    if data.startswith(b"\xff\xd8"):
        return make_jpeg_asset(character_id, data)
    decoded_png = decode_png_rgba(data)
    if decoded_png is not None:
        width, height, raw_rgba = decoded_png
        image_width, image_height, pixels = resize_rgba_to_texture_limit(width, height, raw_rgba)
        return {
            "character_id": character_id, "width": width, "height": height,
            "image_width": image_width, "image_height": image_height,
            "extension": "png",
            "data": encode_rgba_png(image_width, image_height, pixels),
            "asset_type": "bitmap",
        }
    try:
        from PIL import Image
    except ImportError as exc:
        raise SWFError(
            f"DefineBitsJPEG4 {character_id}: Pillow requis pour les images PNG/GIF"
        ) from exc
    try:
        with Image.open(io.BytesIO(data)) as source:
            width, height = source.size
            if (width <= 0 or height <= 0 or
                    width * height > MAX_BITMAP_PIXELS):
                raise SWFError(f"dimensions bitmap {character_id} hors limites")
            source.seek(0)
            rgba = source.convert("RGBA")
            image_width, image_height, pixels = resize_rgba_to_texture_limit(
                width, height, rgba.tobytes()
            )
    except (OSError, ValueError) as exc:
        raise SWFError(f"image PNG/GIF {character_id} invalide: {exc}") from exc
    return {
        "character_id": character_id, "width": width, "height": height,
        "image_width": image_width, "image_height": image_height,
        "extension": "png",
        "data": encode_rgba_png(image_width, image_height, pixels),
        "asset_type": "bitmap",
    }


def strip_swf_html_text(value: str) -> str:
    class TextParser(HTMLParser):
        def __init__(self):
            super().__init__(convert_charrefs=True)
            self.parts = []

        def _newline(self):
            if self.parts and not self.parts[-1].endswith("\n"):
                self.parts.append("\n")

        def handle_starttag(self, tag, attrs):
            tag = tag.lower()
            if tag in ("br", "hr"):
                self._newline()
            elif tag in ("p", "div", "li") and self.parts:
                self._newline()

        def handle_endtag(self, tag):
            if tag.lower() in ("p", "div", "li"):
                self._newline()

        def handle_data(self, data):
            self.parts.append(data)

    parser = TextParser()
    parser.feed(value)
    parser.close()
    return "".join(parser.parts)


def _safe_font_stem(font_face: str) -> str:
    safe = "".join(
        character if character.isascii() and (character.isalnum() or character in "_-")
        else "_"
        for character in font_face
    ).strip("_")
    return safe[:64] or "font"


@lru_cache(maxsize=32)
def _font_family_index(directory: str) -> dict[str, Path]:
    from PIL import ImageFont

    font_dir = Path(directory)
    if not font_dir.is_dir():
        return {}
    families = {}
    for candidate in sorted(font_dir.rglob("*"), key=lambda path: path.as_posix().casefold()):
        if candidate.suffix.lower() not in (".ttf", ".otf"):
            continue
        try:
            family = ImageFont.truetype(str(candidate), 12).getname()[0]
        except (OSError, ValueError):
            continue
        families.setdefault(family.casefold(), candidate)
    return families


def _font_pack_root() -> Path:
    return Path(__file__).resolve().parents[1] / "assets" / "fonts"


@lru_cache(maxsize=1)
def _font_pack_families() -> dict[str, Path]:
    root = _font_pack_root()
    manifest = root / "font_families.tsv"
    if not manifest.is_file():
        return {}
    families = {}
    for line_number, line in enumerate(manifest.read_text(encoding="utf-8").splitlines(), 1):
        if not line:
            continue
        fields = line.split("\t")
        if len(fields) != 2 or not fields[0] or not fields[1]:
            raise SWFError(f"entrée de famille de police invalide à la ligne {line_number}")
        source = (root / "source" / fields[1]).resolve()
        if not source.is_relative_to((root / "source").resolve()):
            raise SWFError(f"chemin de police hors du pack à la ligne {line_number}")
        families.setdefault(fields[0].casefold(), source)
    return families


@lru_cache(maxsize=1)
def _font_pack_aliases() -> dict[str, str]:
    manifest = _font_pack_root() / "font_aliases.tsv"
    if not manifest.is_file():
        return {}
    aliases = {}
    for line_number, line in enumerate(manifest.read_text(encoding="utf-8").splitlines(), 1):
        if not line:
            continue
        fields = line.split("\t")
        if len(fields) != 2 or not fields[0] or not fields[1]:
            raise SWFError(f"alias de police invalide à la ligne {line_number}")
        aliases.setdefault(fields[0].casefold(), fields[1])
    return aliases


def _find_edit_text_font(font_face: str, font_dir: Path | None) -> Path | None:
    directories = []
    if font_dir is not None:
        directories.append(Path(font_dir))
    windows_fonts = Path(os.environ.get("WINDIR", r"C:\Windows")) / "Fonts"
    if windows_fonts not in directories:
        directories.append(windows_fonts)

    stem = _safe_font_stem(font_face)
    for directory in directories:
        if not directory.is_dir():
            continue
        index = _font_family_index(str(directory.resolve()))
        match = index.get(font_face.casefold())
        if match is not None:
            return match
        for extension in (".ttf", ".otf"):
            candidate = directory / f"{stem}{extension}"
            if candidate.is_file():
                return candidate

    pack_root = _font_pack_root()
    pack_fonts = pack_root / "source"
    pack_families = _font_pack_families()
    packaged_family = pack_families.get(font_face.casefold())
    if packaged_family is not None and packaged_family.is_file():
        return packaged_family
    alias = _font_pack_aliases().get(font_face.casefold())
    if alias:
        packaged_family = pack_families.get(alias.casefold())
        if packaged_family is not None and packaged_family.is_file():
            return packaged_family
        index = _font_family_index(str(pack_fonts.resolve()))
        match = index.get(alias.casefold())
        if match is not None:
            return match
    return None


_FONT_STYLE_SUFFIX = re.compile(
    r"[\s_,-]*(bolditalic|bold|italic|oblique|regular|roman|psmt|mt|ps)$", re.IGNORECASE
)
_HTML_FONT_FACE = re.compile(
    r"<font\b[^>]*?\bface\s*=\s*(?:\"([^\"]*)\"|'([^']*)')", re.IGNORECASE
)


def _font_name_candidates(name: str) -> list[str]:
    """Nom exact puis variantes sans suffixe de style (Arial-BoldMT -> Arial)."""
    base = name.split("\0", 1)[0].strip()
    candidates: list[str] = []

    def add(value: str) -> None:
        value = value.strip()
        if value and value not in candidates:
            candidates.append(value)

    add(base)
    for separator in ("-", ","):
        if separator in base:
            add(base.split(separator, 1)[0])
    stripped = base
    for _ in range(3):
        shorter = _FONT_STYLE_SUFFIX.sub("", stripped)
        if shorter == stripped:
            break
        stripped = shorter
        add(stripped)
    return candidates


@lru_cache(maxsize=1)
def _font_pack_family_names() -> dict[str, str]:
    manifest = _font_pack_root() / "font_families.tsv"
    if not manifest.is_file():
        return {}
    names = {}
    for line in manifest.read_text(encoding="utf-8").splitlines():
        fields = line.split("\t")
        if len(fields) == 2 and fields[0]:
            names.setdefault(fields[0].casefold(), fields[0])
    return names


def _canonical_font_face(font_face: str, font_dir: Path | None) -> str:
    """Ramène le nom de police d'un SWF à une famille réellement disponible.

    Sans cela, un nom comme "Arial-BoldMT" ne correspond à aucun fichier .bcfnt
    et le runtime retombe sur la police système de la console.
    """
    if not font_face:
        return font_face
    pack_names = _font_pack_family_names()
    aliases = _font_pack_aliases()
    for candidate in _font_name_candidates(font_face):
        key = candidate.casefold()
        if key in pack_names:
            return pack_names[key]
        if key in aliases:
            return candidate
        try:
            found = _find_edit_text_font(candidate, font_dir)
        except ImportError:
            found = None
        if found is not None:
            return candidate
    return font_face


def _html_font_face(raw_html: str) -> str:
    match = _HTML_FONT_FACE.search(raw_html)
    if not match:
        return ""
    face = (match.group(1) or match.group(2) or "").split(",", 1)[0]
    return face.strip().strip("\"'")


def rasterize_edit_text(
    payload: bytes,
    swf_version: int,
    font_names: dict[int, str] | None = None,
    font_dir: Path | None = None,
) -> dict | None:
    if len(payload) < 5:
        raise SWFError("DefineEditText tronqué")
    character_id = struct.unpack_from("<H", payload)[0]
    (x_min, x_max, y_min, y_max), offset = read_rect(payload, 2)
    if offset + 2 > len(payload):
        raise SWFError("indicateurs DefineEditText tronqués")
    flags1, flags2 = payload[offset], payload[offset + 1]
    offset += 2
    has_text = bool(flags1 & 0x80)
    word_wrap = bool(flags1 & 0x40)
    multiline = bool(flags1 & 0x20)
    has_color = bool(flags1 & 0x04)
    has_font = bool(flags1 & 0x01)
    has_font_class = bool(flags2 & 0x80)
    has_layout = bool(flags2 & 0x20)
    has_border = bool(flags2 & 0x08)
    has_html = bool(flags2 & 0x02)
    no_select = bool(flags2 & 0x10)
    password = bool(flags1 & 0x10)
    read_only = bool(flags1 & 0x08)
    font_height = 16.0
    font_face = "Arial"
    if has_font:
        if offset + 4 > len(payload):
            raise SWFError("FontID/FontHeight DefineEditText tronqués")
        font_id = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
        font_height = max(1.0, struct.unpack_from("<H", payload, offset)[0] / 20.0)
        offset += 2
        font_face = (font_names or {}).get(font_id, font_face) or font_face
    elif has_font_class:
        end = payload.find(b"\0", offset)
        if end < 0 or end - offset > 4096 or end + 3 > len(payload):
            raise SWFError("FontClass DefineEditText invalide")
        font_face = payload[offset:end].decode(
            "utf-8" if swf_version >= 6 else "cp1252", errors="replace"
        ) or font_face
        font_face = _canonical_font_face(font_face, font_dir)
        offset = end + 1
        font_height = max(1.0, struct.unpack_from("<H", payload, offset)[0] / 20.0)
        offset += 2
    color = (0, 0, 0, 255)
    if has_color:
        if offset + 4 > len(payload):
            raise SWFError("TextColor DefineEditText tronquée")
        color = tuple(payload[offset:offset + 4])
        offset += 4
    if flags1 & 0x02:
        if offset + 2 > len(payload):
            raise SWFError("MaxLength DefineEditText tronqué")
        offset += 2
    left_margin = right_margin = indent = 0
    align = 0
    if has_layout:
        if offset + 9 > len(payload):
            raise SWFError("mise en page DefineEditText tronquée")
        align = payload[offset]
        left_margin, right_margin, indent, leading_twips = struct.unpack_from(
            "<HHHh", payload, offset + 1
        )
        offset += 9
    else:
        leading_twips = 0
    variable_start = offset
    variable_end = payload.find(b"\0", offset)
    if variable_end < 0 or variable_end - offset > 4096:
        raise SWFError("VariableName DefineEditText tronqué")
    offset = variable_end + 1
    text_value = ""
    if has_text:
        text_end = payload.find(b"\0", offset)
        if text_end < 0 or text_end - offset > 65535:
            raise SWFError("InitialText DefineEditText tronqué")
        raw_text = payload[offset:text_end]
        text_value = raw_text.decode("utf-8" if swf_version >= 6 else "cp1252", errors="replace")
        if has_html:
            html_face = _html_font_face(text_value)
            if html_face:
                font_face = _canonical_font_face(html_face, font_dir)
            text_value = strip_swf_html_text(text_value)
    field_width = max(1, math.ceil((x_max - x_min) / 20))
    field_height = max(1, math.ceil((y_max - y_min) / 20))
    if not has_font and not has_font_class:
        font_height = float(min(16, max(8, round(field_height * 0.78))))
    if field_width * field_height > MAX_BITMAP_PIXELS:
        raise SWFError("champ texte DefineEditText trop grand")
    variable_name = payload[variable_start:variable_end].decode(
        "utf-8" if swf_version >= 6 else "cp1252", errors="replace"
    )
    color_rgba = (color[0] << 24) | (color[1] << 16) | (color[2] << 8) | color[3]
    meta = {
        "bounds": (x_min, x_max, y_min, y_max),
        "font_height": font_height,
        "leading": leading_twips / 20.0,
        "font_face": font_face,
        "color_rgba": color_rgba,
        "align": align,
        "has_border": has_border,
        "multiline": multiline,
        "word_wrap": word_wrap,
        "no_select": no_select,
        "read_only": read_only,
        "password": password,
    }
    if not text_value and not has_border:
        return {
            "character_id": character_id, "width": field_width, "height": field_height,
            "variable": variable_name,
            "initial_text": "", "image": None,
            **meta,
        }
    try:
        from PIL import Image, ImageDraw, ImageFont
    except ImportError as exc:
        raise SWFError("Pillow est requis pour rasteriser DefineEditText") from exc
    font_path = _find_edit_text_font(font_face, font_dir)
    if font_path is None:
        font_path = Path(os.environ.get("WINDIR", r"C:\Windows")) / "Fonts" / "arial.ttf"
    try:
        font = ImageFont.truetype(str(font_path), max(1, round(font_height)))
        can_resize_font = True
    except OSError:
        fallback_font_path = Path(os.environ.get("WINDIR", r"C:\Windows")) / "Fonts" / "arial.ttf"
        try:
            font = ImageFont.truetype(str(fallback_font_path), max(1, round(font_height)))
            can_resize_font = True
        except OSError:
            font = ImageFont.load_default()
            can_resize_font = False
    image = Image.new("RGBA", (field_width, field_height), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    if has_border:
        draw.rectangle((0, 0, field_width - 1, field_height - 1), outline=(0, 0, 0, 255))
    x = max(1, left_margin // 20 + indent // 20)
    y = max(1, 1)
    available_width = max(1, field_width - x - right_margin // 20)

    def layout_lines(current_font):
        result = []
        paragraphs = text_value.splitlines() if multiline else [text_value.replace("\n", " ")]
        for paragraph in paragraphs:
            if word_wrap:
                line = ""
                for word in paragraph.split(" "):
                    candidate = word if not line else line + " " + word
                    if line and draw.textbbox((0, 0), candidate, font=current_font)[2] > available_width:
                        result.append(line)
                        line = word
                    else:
                        line = candidate
                result.append(line)
            else:
                result.append(paragraph)
        return result

    lines = layout_lines(font)
    line_height = max(
        1.0, max(font_height, draw.textbbox((0, 0), "Ag", font=font)[3]) + leading_twips / 20.0
    )
    available_height = max(0, field_height - y)
    if (can_resize_font and read_only and not variable_name and text_value and
            "\n" not in text_value and "\r" not in text_value):
        rendered_line_height = max(line_height, math.ceil(font_height * 1.2) + leading_twips / 20.0)
        line_widths = []
        for line in lines:
            bounds = draw.textbbox((0, 0), line, font=font)
            line_widths.append(bounds[2] - bounds[0])
        if (len(lines) * rendered_line_height > available_height or
                any(width > available_width for width in line_widths)):
            minimum_font_height = max(1, math.floor(font_height / 2))
            for candidate_height in range(math.floor(font_height) - 1,
                                          minimum_font_height - 1, -1):
                try:
                    candidate_font = ImageFont.truetype(str(font_path), candidate_height)
                except OSError:
                    break
                candidate_lines = layout_lines(candidate_font)
                if len(candidate_lines) != 1:
                    continue
                candidate_bounds = draw.textbbox((0, 0), candidate_lines[0], font=candidate_font)
                candidate_width = candidate_bounds[2] - candidate_bounds[0]
                candidate_line_height = (
                    max(candidate_height, draw.textbbox((0, 0), "Ag", font=candidate_font)[3]) +
                    leading_twips / 20.0
                )
                runtime_line_height = math.ceil(candidate_height * 1.2) + leading_twips / 20.0
                if (candidate_width <= max(1, int(available_width * 0.85)) and
                        max(candidate_line_height, runtime_line_height) <= available_height):
                    font = candidate_font
                    font_height = candidate_height
                    lines = candidate_lines
                    line_height = candidate_line_height
                    break
    meta["font_height"] = float(font_height)
    for line in lines:
        line_width = draw.textbbox((0, 0), line, font=font)[2]
        draw_x = x
        if align == 1:
            draw_x = max(x, field_width - right_margin // 20 - line_width)
        elif align == 2:
            draw_x = max(x, x + (available_width - line_width) // 2)
        draw.text((draw_x, y), line, font=font, fill=color)
        y += line_height
        if y >= field_height:
            break
    image_width, image_height, pixels = resize_rgba_to_texture_limit(
        field_width, field_height, image.tobytes()
    )
    return {
        "character_id": character_id, "width": field_width, "height": field_height,
        "image_width": image_width, "image_height": image_height,
        "extension": "png", "data": encode_rgba_png(image_width, image_height, pixels),
        "variable": variable_name, "initial_text": text_value, "image": True,
        "asset_type": "text",
        **meta,
    }


def parse_define_font2_codes(payload: bytes) -> tuple[int, list[str]]:
    if len(payload) < 8:
        raise SWFError("DefineFont2/3 tronqué")
    character_id = struct.unpack_from("<H", payload)[0]
    flags = payload[2]
    name_length = payload[4]
    offset = 5 + name_length
    if offset + 2 > len(payload):
        raise SWFError("nom DefineFont2/3 tronqué")
    glyph_count = struct.unpack_from("<H", payload, offset)[0]
    offset += 2
    if glyph_count > 16384:
        raise SWFError("trop de glyphes dans DefineFont2/3")
    if glyph_count == 0:
        return character_id, []
    offset_table_start = offset
    entry_width = 4 if flags & 0x08 else 2
    code_table_offset_pos = offset + glyph_count * entry_width
    if code_table_offset_pos + entry_width > len(payload):
        raise SWFError("table des offsets de glyphes tronquée")
    code_table_offset = int.from_bytes(
        payload[code_table_offset_pos:code_table_offset_pos + entry_width], "little"
    )
    code_table_start = offset_table_start + code_table_offset
    code_width = 2 if flags & 0x04 else 1
    code_table_end = code_table_start + glyph_count * code_width
    if code_table_start < code_table_offset_pos + entry_width or code_table_end > len(payload):
        raise SWFError("table des codes de glyphes hors limites")
    codes = [
        chr(int.from_bytes(payload[pos:pos + code_width], "little"))
        for pos in range(code_table_start, code_table_end, code_width)
    ]
    return character_id, codes


def parse_define_font2_name(payload: bytes, swf_version: int) -> tuple[int, str]:
    if len(payload) < 5:
        raise SWFError("DefineFont2/3 tronqué")
    character_id = struct.unpack_from("<H", payload)[0]
    name_length = payload[4]
    name_end = 5 + name_length
    if name_end > len(payload):
        raise SWFError("nom DefineFont2/3 tronqué")
    name = payload[5:name_end].decode(
        "utf-8" if swf_version >= 6 else "cp1252", errors="replace"
    ).split("\0", 1)[0]
    return character_id, name


def parse_define_font_info_name(payload: bytes, swf_version: int) -> tuple[int, str]:
    """DefineFontInfo / DefineFontInfo2 : nom de la police d'un DefineFont v1."""
    if len(payload) < 3:
        raise SWFError("DefineFontInfo tronqué")
    character_id = struct.unpack_from("<H", payload)[0]
    name_end = 3 + payload[2]
    if name_end > len(payload):
        raise SWFError("nom DefineFontInfo tronqué")
    name = payload[3:name_end].decode(
        "utf-8" if swf_version >= 6 else "cp1252", errors="replace"
    ).split("\0", 1)[0]
    return character_id, name


def parse_define_font_info_codes(payload: bytes, tag_code: int) -> tuple[int, list[str]]:
    """DefineFontInfo (13) / DefineFontInfo2 (62) : table des codes pour DefineFont v1."""
    if len(payload) < 4:
        raise SWFError("DefineFontInfo tronqué")
    character_id = struct.unpack_from("<H", payload)[0]
    flags_offset = 3 + payload[2]
    header_size = flags_offset + (2 if tag_code == 62 else 1)
    if header_size > len(payload):
        raise SWFError("en-tête DefineFontInfo tronqué")
    flags = payload[flags_offset]
    code_width = 2 if (tag_code == 62 or (flags & 0x01)) else 1
    code_bytes = len(payload) - header_size
    code_bytes -= code_bytes % code_width
    codes = [
        chr(int.from_bytes(payload[pos:pos + code_width], "little"))
        for pos in range(header_size, header_size + code_bytes, code_width)
    ]
    return character_id, codes


def parse_define_font4_name(payload: bytes, swf_version: int) -> tuple[int, str]:
    if len(payload) < 4:
        raise SWFError("DefineFont4 tronqué")
    character_id = struct.unpack_from("<H", payload)[0]
    name_end = payload.find(b"\0", 3)
    if name_end < 0:
        raise SWFError("nom DefineFont4 tronqué")
    return character_id, payload[3:name_end].decode("utf-8", errors="replace")


def parse_define_font_name(payload: bytes, swf_version: int) -> tuple[int, str]:
    if len(payload) < 3:
        raise SWFError("DefineFontName tronqué")
    character_id = struct.unpack_from("<H", payload)[0]
    name_end = payload.find(b"\0", 2)
    if name_end < 0:
        raise SWFError("nom DefineFontName tronqué")
    name = payload[2:name_end].decode(
        "utf-8" if swf_version >= 6 else "cp1252", errors="replace"
    )
    return character_id, name


def rasterize_define_text(
    payload: bytes,
    fonts: dict[int, list[str]],
    define_text2: bool = False,
    font_names: dict[int, str] | None = None,
    font_dir: Path | None = None,
) -> dict | None:
    if len(payload) < 7:
        raise SWFError("DefineText tronqué")
    character_id = struct.unpack_from("<H", payload)[0]
    (x_min, x_max, y_min, y_max), offset = read_rect(payload, 2)
    text_matrix, offset = read_full_matrix_at(payload, offset)
    if offset + 2 > len(payload):
        raise SWFError("tailles de glyphes DefineText absentes")
    glyph_bits, advance_bits = payload[offset], payload[offset + 1]
    offset += 2
    if glyph_bits > 32 or advance_bits > 32:
        raise SWFError("largeur de glyphe DefineText invalide")
    current_font = 0
    font_height = 16
    color = (0, 0, 0, 255)
    text_records = []
    text_runs = []
    previous_y = None
    current_x = 0
    missing_glyphs = 0
    while offset < len(payload):
        flags = payload[offset]
        offset += 1
        if flags == 0:
            break
        if not flags & 0x80:
            raise SWFError("enregistrement de texte DefineText invalide")
        has_font = bool(flags & 0x08)
        has_color = bool(flags & 0x04)
        has_y_offset = bool(flags & 0x02)
        has_x_offset = bool(flags & 0x01)
        x_offset = 0
        if has_font:
            if offset + 2 > len(payload):
                raise SWFError("FontID DefineText tronqué")
            current_font = struct.unpack_from("<H", payload, offset)[0]
            offset += 2
        if has_color:
            color_size = 4 if define_text2 else 3
            if offset + color_size > len(payload):
                raise SWFError("TextColor DefineText tronquée")
            components = tuple(payload[offset:offset + color_size])
            color = components if define_text2 else (*components, 255)
            offset += color_size
        x_offset = 0
        y_offset = previous_y
        if has_x_offset:
            if offset + 2 > len(payload):
                raise SWFError("XOffset DefineText tronqué")
            x_offset = struct.unpack_from("<h", payload, offset)[0]
            offset += 2
            current_x = x_offset
        if has_y_offset:
            if offset + 2 > len(payload):
                raise SWFError("YOffset DefineText tronqué")
            y_offset = struct.unpack_from("<h", payload, offset)[0]
            offset += 2
        if has_font:
            if offset + 2 > len(payload):
                raise SWFError("TextHeight DefineText tronqué")
            font_height = max(1, struct.unpack_from("<H", payload, offset)[0] // 20)
            offset += 2
        if offset >= len(payload):
            raise SWFError("GlyphCount DefineText absent")
        glyph_count = payload[offset]
        offset += 1
        reader = BitReader(payload[offset:])
        glyph_map = fonts.get(current_font, [])
        text = []
        advances = []
        for _ in range(glyph_count):
            glyph_index = reader.read(glyph_bits) if glyph_bits else 0
            advances.append(reader.signed(advance_bits) if advance_bits else 0)
            if glyph_index < len(glyph_map):
                text.append(glyph_map[glyph_index])
            else:
                text.append("\uFFFD")
                missing_glyphs += 1
        reader.align()
        offset += reader.byte_position
        if text:
            if previous_y is not None and y_offset is not None and y_offset != previous_y:
                text_records.append("\n")
                if not has_x_offset:
                    current_x = 0
            if x_offset and text_records:
                text_records.append(" ")
            text_records.extend(text)
            text_runs.append((current_x, y_offset if y_offset is not None else 0,
                              font_height,
                              (font_names or {}).get(current_font, "Arial"),
                              color, "".join(text), advances))
            current_x += sum(advances)
        previous_y = y_offset
    text_value = "".join(text_records)
    if not text_value:
        return None
    field_width = max(1, math.ceil((x_max - x_min) / 20))
    field_height = max(1, math.ceil((y_max - y_min) / 20))
    if field_width * field_height > MAX_BITMAP_PIXELS:
        raise SWFError("DefineText trop grand")
    try:
        from PIL import Image, ImageDraw, ImageFont
    except ImportError as exc:
        raise SWFError("Pillow est requis pour rasteriser DefineText") from exc
    font_face = (font_names or {}).get(current_font, "Arial") or "Arial"
    font_path_cache = {}
    font_cache = {}

    def get_font(face: str, size: int):
        key = (face.casefold(), size)
        if key not in font_cache:
            if face not in font_path_cache:
                font_path = _find_edit_text_font(face, font_dir)
                if font_path is None and face.casefold() != "arial":
                    font_path = _find_edit_text_font("Arial", font_dir)
                font_path_cache[face] = font_path
            font_path = font_path_cache[face]
            if font_path is None:
                font_cache[key] = ImageFont.load_default()
            else:
                try:
                    font_cache[key] = ImageFont.truetype(str(font_path), size)
                except OSError:
                    font_cache[key] = ImageFont.load_default()
        return font_cache[key]

    ma, mb, mc, md, mtx, mty = text_matrix
    scale_x = math.hypot(ma, mb)
    scale_y = math.hypot(mc, md)
    image = Image.new("RGBA", (field_width, field_height), (0, 0, 0, 0))
    for (run_x, run_y, run_font_height, run_font_face, run_color, run_text,
         run_advances) in text_runs:
        run_font = get_font(
            run_font_face,
            max(1, round(run_font_height * scale_y)),
        )
        for chunk_start in range(0, len(run_text), 64):
            chunk = run_text[chunk_start:chunk_start + 64]
            chunk_advances = run_advances[chunk_start:chunk_start + len(chunk)]
            active_font = run_font
            try:
                bbox = active_font.getbbox(chunk, anchor="ls")
                text_width = max(1, bbox[2] - bbox[0])
                text_height = max(1, bbox[3] - bbox[1])
                glyph_image = Image.new("RGBA", (text_width, text_height), (0, 0, 0, 0))
                ImageDraw.Draw(glyph_image).text(
                    (-bbox[0], -bbox[1]), chunk, font=active_font, fill=run_color,
                    anchor="ls",
                )
            except OSError:
                active_font = ImageFont.load_default()
                bbox = active_font.getbbox(chunk, anchor="ls")
                text_width = max(1, bbox[2] - bbox[0])
                text_height = max(1, bbox[3] - bbox[1])
                glyph_image = Image.new("RGBA", (text_width, text_height), (0, 0, 0, 0))
                ImageDraw.Draw(glyph_image).text(
                    (-bbox[0], -bbox[1]), chunk, font=active_font, fill=run_color,
                    anchor="ls",
                )
            target_width = round(
                sum(chunk_advances) * scale_x / 20
            )
            if 0 < target_width < text_width:
                glyph_image = glyph_image.resize(
                    (target_width, text_height), Image.Resampling.LANCZOS,
                )
            local_x = run_x + sum(run_advances[:chunk_start])
            local_y = run_y
            x_twips = ma * local_x + mc * local_y + mtx
            y_twips = mb * local_x + md * local_y + mty
            if mb != 0.0 or mc != 0.0:
                angle_deg = -math.degrees(math.atan2(mb, ma))
                glyph_image = glyph_image.rotate(
                    angle_deg, resample=Image.Resampling.BICUBIC, expand=True,
                )
                x = round((x_twips - x_min) / 20) - glyph_image.width // 2
                y = round((y_twips - y_min) / 20) - glyph_image.height // 2
            else:
                x = round((x_twips - x_min) / 20) + bbox[0]
                y = round((y_twips - y_min) / 20) + bbox[1]
            image.alpha_composite(glyph_image, (x, y))
    image_width, image_height, pixels = resize_rgba_to_texture_limit(
        field_width, field_height, image.tobytes()
    )
    return {
        "character_id": character_id, "width": field_width, "height": field_height,
        "image_width": image_width, "image_height": image_height,
        "extension": "png", "data": encode_rgba_png(image_width, image_height, pixels),
        "initial_text": text_value, "missing_glyphs": missing_glyphs,
        "image": True, "asset_type": "text",
        "bounds": (x_min, x_max, y_min, y_max),
    }


def map_swf_clip_event_flags(raw_flags: int) -> int:
    # CLIPEVENTFLAGS stores UB[1] bit fields MSB-first within each byte,
    # whereas runtime F3D_CLIP_EVENT_* constants use ascending bit masks.
    mapped = 0
    for swf_flag, runtime_flag in (
        (0x00000080, 0x00000001),  # KeyUp
        (0x00000040, 0x00000002),  # KeyDown
        (0x00000020, 0x00000004),  # MouseUp
        (0x00000010, 0x00000008),  # MouseDown
        (0x00000008, 0x00000010),  # MouseMove
        (0x00000004, 0x00000020),  # Unload
        (0x00000002, 0x00000040),  # EnterFrame
        (0x00000001, 0x00000080),  # Load
        (0x00008000, 0x00000100),  # DragOver
        (0x00004000, 0x00000200),  # RollOut
        (0x00002000, 0x00000400),  # RollOver
        (0x00001000, 0x00000800),  # ReleaseOutside
        (0x00000800, 0x00001000),  # Release
        (0x00000400, 0x00002000),  # Press
        (0x00000200, 0x00010000),  # Initialize
        (0x00000100, 0x00008000),  # Data
        (0x00010000, 0x00004000),  # DragOut
        (0x00020000, 0x00020000),  # KeyPress
        (0x00040000, 0x00040000),  # Construct
    ):
        if raw_flags & swf_flag:
            mapped |= runtime_flag
    return mapped


def parse_clip_actions(payload: bytes, offset: int, swf_version: int) -> list[tuple[int, int, bytes]]:
    flag_size = 4 if swf_version >= 6 else 2
    if offset + 2 + flag_size > len(payload):
        raise SWFError("en-tête ClipActions tronqué")
    offset += 2  # Reserved
    offset += flag_size  # AllEventFlags
    records = []
    while offset + flag_size <= len(payload):
        raw_flags = int.from_bytes(payload[offset:offset + flag_size], "little")
        offset += flag_size
        if raw_flags == 0:
            if any(payload[offset:]):
                raise SWFError("données supplémentaires après ClipActions")
            return records
        if offset + 4 > len(payload):
            raise SWFError("taille d'action ClipActions tronquée")
        action_size = struct.unpack_from("<I", payload, offset)[0]
        offset += 4
        record_end = offset + action_size
        if record_end > len(payload):
            raise SWFError("action ClipActions tronquée")
        key_code = 0
        if swf_version >= 6 and raw_flags & 0x00020000:
            if offset >= record_end:
                raise SWFError("KeyCode ClipActions tronqué")
            key_code = payload[offset]
            offset += 1
        event_flags = map_swf_clip_event_flags(raw_flags)
        records.append((event_flags, key_code, payload[offset:record_end]))
        offset = record_end
    if not any(payload[offset:]):
        return records
    raise SWFError("terminateur ClipActions absent")


def parse_place_object2(
    payload: bytes,
    swf_version: int = 10,
) -> tuple[
    int,
    int | None,
    tuple[float, float, int, int, bool] | None,
    ColorTransform | None,
    int | None,
    str | None,
    int | None,
    list[tuple[int, int, bytes]],
]:
    if len(payload) < 3:
        raise SWFError("PlaceObject2 tronqué")
    flags = payload[0]
    offset = 1
    depth = struct.unpack_from("<H", payload, offset)[0]
    offset += 2
    character_id = None
    if flags & 0x02:
        if offset + 2 > len(payload):
            raise SWFError("CharacterId tronqué")
        character_id = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    matrix = None
    if flags & 0x04:
        matrix, offset = read_matrix_at(payload, offset)
    color_transform = None
    if flags & 0x08:
        color_transform, offset = read_cxform_with_alpha(payload, offset)
    morph_ratio = None
    if flags & 0x10:
        if offset + 2 > len(payload):
            raise SWFError("Ratio tronqué dans PlaceObject2")
        morph_ratio = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    name = None
    if flags & 0x20:
        end = payload.find(b"\0", offset)
        if end < 0 or end - offset > 4096:
            raise SWFError("nom d'instance tronqué dans PlaceObject2")
        name = payload[offset:end].decode("utf-8", errors="replace")
        offset = end + 1
    clip_depth = None
    if flags & 0x40:
        if offset + 2 > len(payload):
            raise SWFError("ClipDepth tronqué dans PlaceObject2")
        clip_depth = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    clip_actions = parse_clip_actions(payload, offset, swf_version) if flags & 0x80 else []
    return depth, character_id, matrix, color_transform, morph_ratio, name, clip_depth, clip_actions


def parse_place_object3(
    payload: bytes,
    swf_version: int = 10,
) -> tuple[
    int,
    int | None,
    tuple[float, float, int, int, bool] | None,
    ColorTransform | None,
    int | None,
    int,
    int,
    str | None,
    int | None,
    list[tuple[int, int, bytes]],
    list[tuple[int, tuple[float, ...]]],
    int | None,
]:
    if len(payload) < 4:
        raise SWFError("PlaceObject3 tronqué")
    flags1, flags2, depth = struct.unpack_from("<BBH", payload)
    offset = 4
    has_character = bool(flags1 & 0x02)
    has_image = bool(flags2 & 0x10)
    # SWF19 states HasImage && HasCharacter, but real files and compatible
    # readers use HasImage && !HasCharacter: a class name substitutes for an
    # image character ID only when no character ID is supplied.
    has_class_name = bool(flags2 & 0x08) or (has_image and not has_character)
    if has_class_name:
        class_name_end = payload.find(b"\0", offset)
        if class_name_end < 0:
            raise SWFError("nom de classe tronqué dans PlaceObject3")
        offset = class_name_end + 1
    character_id = None
    if has_character:
        if offset + 2 > len(payload):
            raise SWFError("CharacterId tronqué dans PlaceObject3")
        character_id = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    matrix = None
    if flags1 & 0x04:
        matrix, offset = read_matrix_at(payload, offset)
    color_transform = None
    if flags1 & 0x08:
        color_transform, offset = read_cxform_with_alpha(payload, offset)
    morph_ratio = None
    if flags1 & 0x10:
        if offset + 2 > len(payload):
            raise SWFError("Ratio tronqué dans PlaceObject3")
        morph_ratio = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    name = None
    if flags1 & 0x20:
        end = payload.find(b"\0", offset)
        if end < 0 or end - offset > 4096:
            raise SWFError("nom d'instance tronqué dans PlaceObject3")
        name = payload[offset:end].decode("utf-8", errors="replace")
        offset = end + 1
    clip_depth = None
    if flags1 & 0x40:
        if offset + 2 > len(payload):
            raise SWFError("ClipDepth tronqué dans PlaceObject3")
        clip_depth = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
    parsed_filters = []
    if flags2 & 0x01:
        if offset >= len(payload):
            raise SWFError("liste de filtres tronquée dans PlaceObject3")
        filter_count = payload[offset]
        offset += 1
        for _ in range(filter_count):
            if offset >= len(payload):
                raise SWFError("filtre tronqué dans PlaceObject3")
            filter_id = payload[offset]
            offset += 1
            fixed_sizes = {0: 23, 1: 9, 2: 15, 3: 27, 6: 80}
            if filter_id in fixed_sizes:
                filter_size = fixed_sizes[filter_id]
            elif filter_id in (4, 7):
                if offset >= len(payload):
                    raise SWFError("filtre gradient tronqué dans PlaceObject3")
                filter_size = 1 + payload[offset] * 5 + 19
            elif filter_id == 5:
                if offset + 2 > len(payload):
                    raise SWFError("filtre convolution tronqué dans PlaceObject3")
                matrix_size = payload[offset] * payload[offset + 1]
                filter_size = 15 + matrix_size * 4
            else:
                raise SWFError(f"identifiant de filtre inconnu dans PlaceObject3: {filter_id}")
            if filter_size > len(payload) - offset:
                raise SWFError("données de filtre tronquées dans PlaceObject3")
            if filter_id == 0:
                red, green, blue, alpha = payload[offset:offset + 4]
                blur_x, blur_y, angle, distance, strength = struct.unpack_from("<IIiiH", payload, offset + 4)
                filter_values = (
                    float(red), float(green), float(blue), float(alpha),
                    blur_x / 65536.0, blur_y / 65536.0,
                    angle / 65536.0, distance / 65536.0,
                    strength / 256.0, float(payload[offset + 22]),
                )
            elif filter_id == 6:
                filter_values = struct.unpack_from("<20f", payload, offset)
            elif filter_id == 1:
                blur_x, blur_y = struct.unpack_from("<II", payload, offset)
                filter_values = (blur_x / 65536.0, blur_y / 65536.0)
            elif filter_id == 2:
                red, green, blue, alpha = payload[offset:offset + 4]
                blur_x, blur_y, strength = struct.unpack_from("<IIH", payload, offset + 4)
                filter_values = (
                    float(red), float(green), float(blue), float(alpha),
                    blur_x / 65536.0, blur_y / 65536.0, strength / 256.0,
                    float(payload[offset + 14]),
                )
            elif filter_id == 3:
                shadow_color = tuple(float(value) for value in payload[offset:offset + 4])
                highlight_color = tuple(float(value) for value in payload[offset + 4:offset + 8])
                blur_x, blur_y, angle, distance, strength = struct.unpack_from(
                    "<IIiiH", payload, offset + 8
                )
                filter_values = (
                    shadow_color, highlight_color,
                    blur_x / 65536.0, blur_y / 65536.0,
                    angle / 65536.0, distance / 65536.0,
                    strength / 256.0, float(payload[offset + 26]),
                )
            elif filter_id in (4, 7):
                color_count = payload[offset]
                colors_start = offset + 1
                ratios_start = colors_start + color_count * 4
                params_start = ratios_start + color_count
                colors = tuple(
                    tuple(float(channel) for channel in payload[pos:pos + 4])
                    for pos in range(colors_start, ratios_start, 4)
                )
                ratios = tuple(payload[ratios_start:params_start])
                blur_x, blur_y, angle, distance, strength = struct.unpack_from(
                    "<IIiiH", payload, params_start
                )
                filter_values = (
                    colors, ratios, blur_x / 65536.0, blur_y / 65536.0,
                    angle / 65536.0, distance / 65536.0,
                    strength / 256.0, float(payload[params_start + 18]),
                )
            elif filter_id == 5:
                matrix_x, matrix_y = payload[offset], payload[offset + 1]
                divisor, bias = struct.unpack_from("<ff", payload, offset + 2)
                matrix_count = matrix_x * matrix_y
                matrix_values = struct.unpack_from(
                    f"<{matrix_count}f", payload, offset + 10
                )
                color_offset = offset + 10 + matrix_count * 4
                default_color = tuple(payload[color_offset:color_offset + 4])
                flags = payload[color_offset + 4]
                filter_values = (
                    matrix_x, matrix_y, divisor, bias, matrix_values,
                    default_color, flags,
                )
            else:
                filter_values = ()
            parsed_filters.append((filter_id, filter_values))
            offset += filter_size
    blend_mode = None
    for flag, size, feature in (
        (0x02, 1, "BlendMode"), (0x04, 1, "BitmapCache"),
        (0x20, 1, "Visibility"), (0x40, 4, "OpaqueBackground"),
    ):
        if flags2 & flag:
            if offset + size > len(payload):
                if flags1 & 0x80:
                    raise SWFError(f"{feature} tronqué avant ClipActions dans PlaceObject3")
                offset = len(payload)
                break
            if feature == "BlendMode":
                blend_mode = payload[offset]
            offset += size
    clip_actions = parse_clip_actions(payload, offset, swf_version) if flags1 & 0x80 else []
    return (depth, character_id, matrix, color_transform, morph_ratio, flags1,
            flags2, name, clip_depth, clip_actions, parsed_filters, blend_mode)


def skip_filter_list(data: bytes, offset: int) -> int:
    if offset >= len(data):
        raise SWFError("liste de filtres tronquée")
    filter_count = data[offset]
    offset += 1
    fixed_sizes = {0: 23, 1: 9, 2: 15, 3: 27, 6: 80}
    for _ in range(filter_count):
        if offset >= len(data):
            raise SWFError("filtre tronqué")
        filter_id = data[offset]
        offset += 1
        if filter_id in fixed_sizes:
            filter_size = fixed_sizes[filter_id]
        elif filter_id in (4, 7):
            if offset >= len(data):
                raise SWFError("filtre gradient tronqué")
            filter_size = 1 + data[offset] * 5 + 19
        elif filter_id == 5:
            if offset + 2 > len(data):
                raise SWFError("filtre convolution tronqué")
            matrix_size = data[offset] * data[offset + 1]
            filter_size = 15 + matrix_size * 4
        else:
            raise SWFError(f"identifiant de filtre inconnu: {filter_id}")
        if filter_size > len(data) - offset:
            raise SWFError("données de filtre tronquées")
        offset += filter_size
    return offset


def parse_define_button2(payload: bytes) -> tuple[int, list[dict], list[tuple[int, bytes]]]:
    if len(payload) < 5:
        raise SWFError("DefineButton2 tronqué")
    character_id = struct.unpack_from("<H", payload)[0]
    action_offset = struct.unpack_from("<H", payload, 3)[0]
    offset = 5
    visual_records = []
    while True:
        if offset >= len(payload):
            raise SWFError("liste ButtonRecord2 tronquée")
        flags = payload[offset]
        offset += 1
        if flags == 0:
            break
        if offset + 4 > len(payload):
            raise SWFError("ButtonRecord2 tronqué")
        placed_character, depth = struct.unpack_from("<HH", payload, offset)
        offset += 4
        full_matrix, offset = read_full_matrix_at(payload, offset)
        matrix = (full_matrix[0], full_matrix[3], full_matrix[4], full_matrix[5],
                  full_matrix[1] != 0.0 or full_matrix[2] != 0.0)
        color_transform, offset = read_cxform_with_alpha(payload, offset)
        if flags & 0x10:  # ButtonHasFilterList
            offset = skip_filter_list(payload, offset)
        if flags & 0x20:  # ButtonHasBlendMode
            if offset >= len(payload):
                raise SWFError("BlendMode ButtonRecord2 tronqué")
            offset += 1
        visual_records.append({
            "state_mask": flags & 0x0F,
            "character_id": placed_character,
            "depth": depth,
            "matrix": matrix,
            "full_matrix": full_matrix,
            "color_transform": color_transform,
        })
    actions = []
    if action_offset:
        # ActionOffset is relative to the beginning of its own UI16 field
        # (payload offset 3), not to the end of the ButtonRecord list.
        cursor = 3 + action_offset
        if cursor > len(payload):
            raise SWFError("ActionOffset DefineButton2 hors limites")
        while cursor + 4 <= len(payload):
            record_size = struct.unpack_from("<H", payload, cursor)[0]
            flags = struct.unpack_from("<H", payload, cursor + 2)[0]
            record_start = cursor + 4
            record_end = len(payload) if record_size == 0 else cursor + record_size
            if record_end < record_start or record_end > len(payload):
                raise SWFError("CondActionRecord DefineButton2 hors limites")
            if flags:
                actions.append((flags, payload[record_start:record_end]))
            if record_size == 0:
                break
            cursor = record_end
    return character_id, visual_records, actions


def parse_define_button(payload: bytes) -> tuple[int, list[dict], list[tuple[int, bytes]]]:
    if len(payload) < 4:
        raise SWFError("DefineButton tronqué")
    character_id = struct.unpack_from("<H", payload)[0]
    offset = 2
    visual_records = []
    while True:
        if offset >= len(payload):
            raise SWFError("liste ButtonRecord tronquée")
        flags = payload[offset]
        offset += 1
        if flags == 0:
            break
        if offset + 4 > len(payload):
            raise SWFError("ButtonRecord tronqué")
        placed_character, depth = struct.unpack_from("<HH", payload, offset)
        offset += 4
        full_matrix, offset = read_full_matrix_at(payload, offset)
        matrix = (full_matrix[0], full_matrix[3], full_matrix[4], full_matrix[5],
                  full_matrix[1] != 0.0 or full_matrix[2] != 0.0)
        visual_records.append({
            "state_mask": flags & 0x0F,
            "character_id": placed_character,
            "depth": depth,
            "matrix": matrix,
            "full_matrix": full_matrix,
            "color_transform": IDENTITY_COLOR_TRANSFORM,
        })
    actions = []
    if offset < len(payload):
        action_bytes = payload[offset:]
        # DefineButton actions run on release (overDownToOverUp = 0x0008 in SWF CondFlags).
        if action_bytes and action_bytes != b"\x00":
            actions.append((0x0008, action_bytes))
    return character_id, visual_records, actions


def parse_sound_info(payload: bytes, offset: int) -> tuple[int, int, dict, int]:
    if offset >= len(payload):
        raise SWFError("SoundInfo tronqué")
    sound_info = payload[offset]
    sound_cursor = offset + 1
    in_point = None
    out_point = None
    envelope = []
    if sound_info & 0x01:
        if sound_cursor + 4 > len(payload):
            raise SWFError("SoundInPoint tronqué")
        in_point = struct.unpack_from("<I", payload, sound_cursor)[0]
        sound_cursor += 4
    if sound_info & 0x02:
        if sound_cursor + 4 > len(payload):
            raise SWFError("SoundOutPoint tronqué")
        out_point = struct.unpack_from("<I", payload, sound_cursor)[0]
        sound_cursor += 4
    loops = 1
    if sound_info & 0x04:
        if sound_cursor + 2 > len(payload):
            raise SWFError("SoundLoopCount tronqué")
        loops = max(1, struct.unpack_from("<H", payload, sound_cursor)[0])
        sound_cursor += 2
    if sound_info & 0x08:
        if sound_cursor >= len(payload):
            raise SWFError("SoundEnvelope tronqué")
        envelope_count = payload[sound_cursor]
        sound_cursor += 1
        if sound_cursor + envelope_count * 8 > len(payload):
            raise SWFError("SoundEnvelope tronqué")
        previous_position = -1
        for _ in range(envelope_count):
            position, left_level, right_level = struct.unpack_from("<IHH", payload, sound_cursor)
            if position < previous_position:
                raise SWFError("SoundEnvelope non triée")
            envelope.append((position, left_level, right_level))
            previous_position = position
            sound_cursor += 8
    sound_flags = 2 if sound_info & 0x10 else 0
    if sound_info & 0x20:
        sound_flags |= 1
    options = {"in_point": in_point, "out_point": out_point, "envelope": envelope}
    return sound_flags, loops, options, sound_cursor


def parse_define_button_sound(payload: bytes) -> tuple[int, dict[str, tuple[int, int, int, dict]]]:
    if len(payload) < 2:
        raise SWFError("DefineButtonSound tronqué")
    button_id = struct.unpack_from("<H", payload)[0]
    offset = 2
    slots = ("over_up_to_idle", "idle_to_over_up", "over_up_to_over_down", "over_down_to_over_up")
    sounds: dict[str, tuple[int, int, int, dict]] = {}
    for slot in slots:
        if offset + 2 > len(payload):
            break
        sound_id = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
        if sound_id != 0:
            sound_flags, loops, options, offset = parse_sound_info(payload, offset)
            sounds[slot] = (sound_id, sound_flags, loops, options)
    return button_id, sounds


def parse_define_font(payload: bytes) -> tuple[int, int]:
    if len(payload) < 2:
        raise SWFError("DefineFont tronqué")
    font_id = struct.unpack_from("<H", payload)[0]
    if len(payload) < 4:
        return font_id, 0
    first_offset = struct.unpack_from("<H", payload, 2)[0]
    glyph_count = first_offset // 2 if first_offset >= 2 else 0
    return font_id, glyph_count


def parse_csm_text_settings(payload: bytes) -> dict:
    if len(payload) < 11:
        raise SWFError("CSMTextSettings tronqué")
    text_id, flags, thickness, sharpness = struct.unpack_from("<HBff", payload)
    return {
        "text_id": text_id,
        "use_flash_type": (flags >> 6) & 0x03,
        "grid_fit": (flags >> 3) & 0x07,
        "thickness": thickness,
        "sharpness": sharpness,
    }


def parse_start_sound2(payload: bytes) -> tuple[str, int, int, dict]:
    end = payload.find(b"\x00")
    if end < 0:
        raise SWFError("nom StartSound2 tronqué")
    class_name = payload[:end].decode("utf-8", errors="replace")
    sound_flags, loops, options, _ = parse_sound_info(payload, end + 1)
    return class_name, sound_flags, loops, options


def parse_define_sound(payload: bytes) -> dict:
    if len(payload) < 7:
        raise SWFError("DefineSound tronqué")
    character_id, flags, sample_count = struct.unpack_from("<HBI", payload)
    sound_format = flags >> 4
    rate_code = (flags >> 2) & 3
    channels = 2 if flags & 1 else 1
    sample_width = 2 if flags & 2 else 1
    sound_data = payload[7:]
    mp3_seek_samples = 0
    if sound_format == 2:
        if len(sound_data) < 2:
            raise SWFError("données MP3 tronquées dans DefineSound")
        mp3_seek_samples = struct.unpack_from("<h", sound_data)[0]
        sound_data = sound_data[2:]
    return {
        "character_id": character_id,
        "format": sound_format,
        "sample_rate": SOUND_SAMPLE_RATES[rate_code],
        "channels": channels,
        "sample_width": sample_width,
        "sample_count": sample_count,
        "mp3_seek_samples": mp3_seek_samples,
        "data": sound_data,
    }


def pcm16_wav(pcm_data: bytes, sample_rate: int, channels: int) -> bytes:
    block_size = channels * 2
    if channels not in (1, 2) or sample_rate <= 0 or len(pcm_data) % block_size:
        raise SWFError("données PCM audio invalides")
    output = io.BytesIO()
    with wave.open(output, "wb") as wav:
        wav.setnchannels(channels)
        wav.setsampwidth(2)
        wav.setframerate(sample_rate)
        wav.writeframes(pcm_data)
    return output.getvalue()


def wrap_nellymoser_in_flv(sound: dict) -> bytes:
    sample_rate = sound["sample_rate"]
    channels = sound["channels"]
    encoded = sound["data"]
    if channels != 1:
        raise UnsupportedSoundFormat("nellymoser-stereo")
    if sample_rate not in NELLY_FLV_RATE_CODES:
        raise UnsupportedSoundFormat("nellymoser-sample-rate")
    if not encoded or len(encoded) % NELLY_FRAME_BYTES:
        raise SWFError(f"trames Nellymoser invalides pour le son {sound['character_id']}")

    frame_count = len(encoded) // NELLY_FRAME_BYTES
    decoded_sample_limit = frame_count * NELLY_SAMPLES_PER_FRAME
    sample_count = sound["sample_count"]
    if sample_count <= decoded_sample_limit - NELLY_SAMPLES_PER_FRAME or sample_count > decoded_sample_limit:
        raise SWFError(f"compte d'échantillons Nellymoser incohérent pour le son {sound['character_id']}")

    sound_header = 0x60 | (NELLY_FLV_RATE_CODES[sample_rate] << 2) | 0x02
    flv = bytearray(b"FLV\x01\x04\x00\x00\x00\x09\x00\x00\x00\x00")
    for frame_index in range(frame_count):
        frame_start = frame_index * NELLY_FRAME_BYTES
        audio_data = bytes((sound_header,)) + encoded[
            frame_start:frame_start + NELLY_FRAME_BYTES
        ]
        timestamp = frame_index * NELLY_SAMPLES_PER_FRAME * 1000 // sample_rate
        flv.extend(
            bytes((8,))
            + len(audio_data).to_bytes(3, "big")
            + (timestamp & 0xFFFFFF).to_bytes(3, "big")
            + bytes(((timestamp >> 24) & 0xFF,))
            + b"\x00\x00\x00"
            + audio_data
            + (len(audio_data) + 11).to_bytes(4, "big")
        )
    return bytes(flv)


def decode_audio_with_ffmpeg(
    ffmpeg: str,
    input_format: str,
    encoded_data: bytes,
    sound: dict,
    codec_name: str,
) -> bytes:
    command = [
        ffmpeg,
        "-loglevel", "error",
        "-f", input_format,
        "-i", "pipe:0",
        "-f", "s16le",
        "-acodec", "pcm_s16le",
        "-ar", str(sound["sample_rate"]),
        "-ac", str(sound["channels"]),
        "pipe:1",
    ]
    try:
        decoded = subprocess.run(
            command,
            input=encoded_data,
            capture_output=True,
            check=False,
            timeout=120,
        )
    except subprocess.TimeoutExpired as exc:
        raise SWFError(
            f"décodage {codec_name} trop long pour le son {sound['character_id']}"
        ) from exc
    if decoded.returncode != 0:
        detail = decoded.stderr.decode("utf-8", errors="replace").strip()
        raise SWFError(
            f"échec du décodage {codec_name} pour le son {sound['character_id']}: "
            f"{detail[:160]}"
        )
    return decoded.stdout


def decode_audio_with_pyav(
    encoded_data: bytes, input_format: str, sound: dict, codec_name: str
) -> bytes:
    """Decode audio through PyAV when no usable ffmpeg executable is present."""
    try:
        import av
    except ImportError as exc:
        raise UnsupportedSoundFormat(f"{codec_name}DecoderUnavailable") from exc

    try:
        with av.open(io.BytesIO(encoded_data), mode="r", format=input_format) as container:
            if not container.streams.audio:
                raise SWFError(f"aucune piste {codec_name} dans le son {sound['character_id']}")
            stream = container.streams.audio[0]
            output_layout = "mono" if sound["channels"] == 1 else "stereo"
            resampler = av.AudioResampler(
                format="s16", layout=output_layout, rate=sound["sample_rate"]
            )
            pcm_frames = []
            for packet in container.demux(stream):
                for frame in packet.decode():
                    pcm_frames.extend(resampler.resample(frame))
            pcm_frames.extend(resampler.resample(None))
    except SWFError:
        raise
    except Exception as exc:
        raise SWFError(
            f"échec du décodage {codec_name} par PyAV pour le son "
            f"{sound['character_id']}: {exc}"
        ) from exc

    return b"".join(
        frame.to_ndarray().astype("<i2", copy=False).tobytes()
        for frame in pcm_frames
    )


def fit_mp3_pcm_to_sample_count(pcm_data: bytes, sound: dict) -> bytes:
    """Apply SWF MP3 seek samples and keep exactly the declared sound duration."""
    channels = sound["channels"]
    sample_width = channels * 2
    if channels not in (1, 2) or len(pcm_data) % sample_width:
        raise SWFError(f"PCM MP3 invalide pour le son {sound['character_id']}")
    seek = sound["mp3_seek_samples"]
    leading_silence = max(0, -seek)
    source_start = max(0, seek) * sample_width
    expected_size = sound["sample_count"] * sample_width
    available_size = max(0, len(pcm_data) - source_start)
    copy_size = min(expected_size - leading_silence * sample_width, available_size)
    if copy_size < 0:
        copy_size = 0
    result = bytearray(expected_size)
    result[leading_silence * sample_width:leading_silence * sample_width + copy_size] = (
        pcm_data[source_start:source_start + copy_size]
    )
    return bytes(result)


def convert_sound_to_wav(sound: dict, ffmpeg: str | None) -> bytes:
    sound_format = sound["format"]
    sample_rate = sound["sample_rate"]
    channels = sound["channels"]
    if sound_format == 2:
        if ffmpeg:
            decoded = decode_audio_with_ffmpeg(ffmpeg, "mp3", sound["data"], sound, "MP3")
        else:
            decoded = decode_audio_with_pyav(sound["data"], "mp3", sound, "MP3")
        decoded = fit_mp3_pcm_to_sample_count(decoded, sound)
        return pcm16_wav(decoded, sample_rate, channels)

    if sound_format == 6:
        if not ffmpeg:
            flv_data = wrap_nellymoser_in_flv(sound)
            decoded = decode_audio_with_pyav(flv_data, "flv", sound, "Nellymoser")
            expected_size = sound["sample_count"] * channels * 2
            if len(decoded) < expected_size:
                raise SWFError(
                    f"données Nellymoser tronquées pour le son {sound['character_id']}"
                )
            return pcm16_wav(decoded[:expected_size], sample_rate, channels)
        flv_data = wrap_nellymoser_in_flv(sound)
        decoded = decode_audio_with_ffmpeg(ffmpeg, "flv", flv_data, sound, "Nellymoser")
        expected_size = sound["sample_count"] * channels * 2
        if len(decoded) < expected_size:
            raise SWFError(
                f"données Nellymoser tronquées pour le son {sound['character_id']}"
            )
        return pcm16_wav(decoded[:expected_size], sample_rate, channels)

    if sound_format == 1:
        pcm_data = decode_swf_adpcm(sound)
        return pcm16_wav(pcm_data, sample_rate, channels)

    if sound_format not in (0, 3):
        raise UnsupportedSoundFormat(
            SOUND_FORMAT_NAMES.get(sound_format, f"unknown-format-{sound_format}")
        )
    expected_size = sound["sample_count"] * channels * sound["sample_width"]
    if len(sound["data"]) < expected_size:
        raise SWFError(f"données PCM tronquées pour le son {sound['character_id']}")
    pcm_data = sound["data"][:expected_size]
    if sound["sample_width"] == 1:
        samples = array.array("h", ((sample - 128) << 8 for sample in pcm_data))
        if sys.byteorder != "little":
            samples.byteswap()
        pcm_data = samples.tobytes()
    return pcm16_wav(pcm_data, sample_rate, channels)


def decode_swf_adpcm(sound: dict) -> bytes:
    data = sound["data"]
    channels = sound["channels"]
    expected_samples = sound["sample_count"]
    if channels not in (1, 2) or not data:
        raise SWFError("en-tête ADPCM SWF vide ou invalide")
    bit_length = len(data) * 8
    bit_position = 0

    def read_bits(count: int, signed: bool = False) -> int:
        nonlocal bit_position
        if count < 0 or bit_position + count > bit_length:
            raise SWFError("données ADPCM SWF tronquées")
        value = 0
        for _ in range(count):
            value = (value << 1) | ((data[bit_position >> 3] >> (7 - (bit_position & 7))) & 1)
            bit_position += 1
        if signed and value & (1 << (count - 1)):
            value -= 1 << count
        return value

    index_tables = (
        (-1, 2),
        (-1, -1, 2, 4),
        (-1, -1, -1, -1, 2, 4, 6, 8),
        (-1, -1, -1, -1, -1, -1, -1, -1, 1, 2, 4, 6, 8, 10, 13, 16),
    )
    step_table = (
        7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
        34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130,
        143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
        494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411,
        1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026,
        4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442,
        11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
        27086, 29794, 32767,
    )
    bits_per_code = read_bits(2) + 2
    index_table = index_tables[bits_per_code - 2]
    initial_header_bits = 22 * channels
    decoded = [[] for _ in range(channels)]
    while bit_position <= bit_length - initial_header_bits and len(decoded[0]) < expected_samples:
        predictor = [read_bits(16, signed=True) for _ in range(channels)]
        step_index = [read_bits(6) for _ in range(channels)]
        for channel in range(channels):
            decoded[channel].append(predictor[channel])
        for _ in range(4095):
            if bit_position > bit_length - bits_per_code * channels:
                break
            for channel in range(channels):
                code = read_bits(bits_per_code)
                sign_mask = 1 << (bits_per_code - 1)
                step = step_table[step_index[channel]]
                mask = 1 << (bits_per_code - 2)
                difference = 0
                while mask:
                    if code & mask:
                        difference += step
                    step >>= 1
                    mask >>= 1
                difference += step
                if code & sign_mask:
                    predictor[channel] -= difference
                else:
                    predictor[channel] += difference
                step_index[channel] = max(0, min(88,
                    step_index[channel] + index_table[code & (sign_mask - 1)]))
                predictor[channel] = max(-32768, min(32767, predictor[channel]))
                decoded[channel].append(predictor[channel])
            if len(decoded[0]) >= expected_samples:
                break
    if any(len(samples) < expected_samples for samples in decoded):
        raise SWFError(
            f"flux ADPCM trop court pour {expected_samples} échantillons par canal"
        )
    interleaved = array.array("h")
    for index in range(expected_samples):
        for channel in range(channels):
            interleaved.append(decoded[channel][index])
    if sys.byteorder != "little":
        interleaved.byteswap()
    return interleaved.tobytes()


def parse_tag_records(data: bytes) -> list[tuple[int, bytes]]:
    records = []
    offset = 0
    while offset + 2 <= len(data):
        record = struct.unpack_from("<H", data, offset)[0]
        offset += 2
        tag_code, tag_length = record >> 6, record & 0x3F
        if tag_length == 0x3F:
            if offset + 4 > len(data):
                raise SWFError("longueur de tag tronquée")
            tag_length = struct.unpack_from("<I", data, offset)[0]
            offset += 4
        end = offset + tag_length
        if end > len(data):
            raise SWFError(f"tag {tag_code} dépasse son bloc parent")
        payload = data[offset:end]
        offset = end
        records.append((tag_code, payload))
        if tag_code == 0:
            return records
    if offset != len(data):
        raise SWFError("en-tête de tag tronqué")
    return records


def parse_symbol_linkages(records: list[tuple[int, bytes]]) -> list[tuple[int, str]]:
    linkages: dict[str, int] = {}
    for tag_code, payload in records:
        if tag_code not in (56, 76):
            continue
        if len(payload) < 2:
            raise SWFError("table de symboles exportés tronquée")
        count = struct.unpack_from("<H", payload)[0]
        offset = 2
        for _ in range(count):
            if offset + 2 > len(payload):
                raise SWFError("identifiant de symbole exporté tronqué")
            character_id = struct.unpack_from("<H", payload, offset)[0]
            offset += 2
            name_end = payload.find(b"\0", offset)
            if name_end < 0 or name_end - offset > MAX_AVM1_STRING_BYTES:
                raise SWFError("nom de symbole exporté invalide")
            name = payload[offset:name_end].decode("utf-8", errors="replace")
            offset = name_end + 1
            if character_id and name:
                linkages[name] = character_id
        if offset != len(payload):
            raise SWFError("données superflues dans la table des symboles exportés")
    return sorted((character_id, name) for name, character_id in linkages.items())

def parse_import_assets(records: list[tuple[int, bytes]]) -> list[tuple[str, int, str]]:
    imports = []
    for tag_code, payload in records:
        if tag_code not in (57, 71):
            continue
        url_end = payload.find(b"\0")
        if url_end < 0 or url_end > 4096:
            raise SWFError(f"URL {TAG_NAMES[tag_code]} invalide")
        url = payload[:url_end].decode("utf-8", errors="strict")
        offset = url_end + 1
        if tag_code == 71:
            if payload[offset:offset + 2] != b"\x00\x01":
                raise SWFError("octets réservés ImportAssets2 invalides")
            offset += 2
        if offset + 2 > len(payload):
            raise SWFError(f"compte {TAG_NAMES[tag_code]} tronqué")
        count = struct.unpack_from("<H", payload, offset)[0]
        offset += 2
        for _ in range(count):
            if offset + 2 > len(payload):
                raise SWFError(f"identifiant importé {TAG_NAMES[tag_code]} tronqué")
            character_id = struct.unpack_from("<H", payload, offset)[0]
            offset += 2
            name_end = payload.find(b"\0", offset)
            if (not character_id or name_end < 0 or name_end - offset > 4096):
                raise SWFError(f"nom d'import {TAG_NAMES[tag_code]} invalide")
            name = payload[offset:name_end].decode("utf-8", errors="strict")
            if not name:
                raise SWFError(f"nom d'import {TAG_NAMES[tag_code]} vide")
            imports.append((url, character_id, name))
            offset = name_end + 1
        if offset != len(payload):
            raise SWFError(f"données superflues dans {TAG_NAMES[tag_code]}")
    return imports


def _resolve_import_assets(
    movie: dict,
    import_records: list[tuple[str, int, str]],
    source_path: Path,
    import_stack: tuple[Path, ...],
    font_dir: Path | None = None,
) -> None:
    if not import_records:
        return
    import_root = source_path.resolve().parent
    used_ids = set(movie["bitmap_assets"])
    used_ids.update(movie["sounds"])
    used_ids.update(movie["v14_data"]["graphics"])
    used_ids.update(movie["v14_data"]["edit_texts"])
    used_ids.update(movie["v14_data"]["buttons"])
    used_ids.update(
        sprite["character_id"] for sprite in movie["v14_data"]["sprite_defs"]
    )
    used_ids.update(symbol["character_id"] for symbol in movie["symbols"])
    used_ids.update(character_id for character_id, _ in movie["symbol_linkages"])
    bitmap_ids: dict[tuple[Path, int], int] = {}

    def allocate_character_id() -> int:
        for candidate in range(0xFFFF, 0, -1):
            if candidate not in used_ids:
                used_ids.add(candidate)
                return candidate
        raise SWFError("plus d'identifiants disponibles pour les imports SWF")

    def import_bitmap(external: dict, external_path: Path, bitmap_id: int) -> int:
        source_asset = external["bitmap_assets"].get(bitmap_id)
        if source_asset is None:
            raise SWFError(f"bitmap importé {bitmap_id} absent de {external_path.name}")
        cache_key = (external_path, bitmap_id)
        if cache_key not in bitmap_ids:
            local_bitmap_id = allocate_character_id()
            local_asset = dict(source_asset)
            local_asset["character_id"] = local_bitmap_id
            movie["bitmap_assets"][local_bitmap_id] = local_asset
            bitmap_ids[cache_key] = local_bitmap_id
        return bitmap_ids[cache_key]

    imported_character_kinds = {}

    for url, local_id, export_name in import_records:
        if local_id in used_ids:
            raise SWFError(f"identifiant ImportAssets {local_id} déjà défini")
        used_ids.add(local_id)
        parsed_url = urlsplit(url)
        if parsed_url.scheme or parsed_url.netloc or parsed_url.query or parsed_url.fragment:
            raise SWFError(f"ImportAssets réseau non pris en charge: {url}")
        relative_path = Path(unquote(parsed_url.path.replace("\\", "/")))
        if relative_path.is_absolute() or not relative_path.name:
            raise SWFError(f"chemin ImportAssets invalide: {url}")
        external_path = (import_root / relative_path).resolve()
        try:
            external_path.relative_to(import_root)
        except ValueError as exc:
            raise SWFError(f"ImportAssets sort du dossier source: {url}") from exc
        if external_path in import_stack:
            raise SWFError(f"cycle ImportAssets détecté: {url}")
        if not external_path.is_file():
            raise SWFError(f"SWF ImportAssets introuvable: {external_path}")
        external = parse_swf(
            external_path.read_bytes(),
            source_path=external_path,
            import_stack=import_stack,
            font_dir=font_dir,
        )
        external_id = next(
            (character_id for character_id, name in external["symbol_linkages"]
             if name == export_name),
            None,
        )
        if external_id is None:
            raise SWFError(f"symbole {export_name!r} absent de {external_path.name}")

        external_symbol = next(
            (symbol for symbol in external["symbols"]
             if symbol["character_id"] == external_id),
            None,
        )
        source_v14 = external.get("v14_data") or {}
        source_sprites = {
            sprite["character_id"]: sprite
            for sprite in source_v14.get("sprite_defs", [])
        }
        local_character_ids = {}

        def import_character(source_id: int, assigned_id: int | None = None) -> int:
            if source_id in local_character_ids:
                return local_character_ids[source_id]
            if source_id == 0:
                raise SWFError("ImportAssets ne peut pas importer la timeline racine")
            local_id = assigned_id if assigned_id is not None else allocate_character_id()
            local_character_ids[source_id] = local_id

            source_sound = external.get("sounds", {}).get(source_id)
            if source_sound is not None:
                imported_sound = dict(source_sound)
                imported_sound["character_id"] = local_id
                movie["sounds"][local_id] = imported_sound
                return local_id

            graphic = source_v14.get("graphics", {}).get(source_id)
            if graphic is not None:
                imported_character_kinds[local_id] = 3
                local_graphic = list(graphic)
                if local_graphic[5]:
                    local_graphic[7] = import_bitmap(
                        external, external_path, local_graphic[7]
                    )
                movie["v14_data"]["graphics"][local_id] = tuple(local_graphic)
                return local_id

            edit_text = source_v14.get("edit_texts", {}).get(source_id)
            if edit_text is not None:
                imported_character_kinds[local_id] = 4
                local_text = dict(edit_text)
                local_text["character_id"] = local_id
                movie["v14_data"]["edit_texts"][local_id] = local_text
                source_bitmap = external["bitmap_assets"].get(source_id)
                if source_bitmap is not None:
                    local_bitmap = dict(source_bitmap)
                    local_bitmap["character_id"] = local_id
                    movie["bitmap_assets"][local_id] = local_bitmap
                return local_id

            button = source_v14.get("buttons", {}).get(source_id)
            if button is not None:
                imported_character_kinds[local_id] = 2
                local_button = {
                    "records": [],
                    "actions": list(button.get("actions", [])),
                }
                for source_record in button.get("records", []):
                    record = dict(source_record)
                    record["character_id"] = import_character(record["character_id"])
                    local_button["records"].append(record)
                movie["v14_data"]["buttons"][local_id] = local_button
                return local_id

            sprite = source_sprites.get(source_id)
            if sprite is not None:
                imported_character_kinds[local_id] = 1
                local_sprite = dict(sprite)
                local_sprite["character_id"] = local_id
                local_frames = []
                for source_frame in sprite.get("frames", []):
                    frame = dict(source_frame)
                    if source_frame.get("sounds"):
                        remapped_sounds = []
                        for sound_entry in source_frame["sounds"]:
                            remapped_sound = list(sound_entry)
                            remapped_sound[0] = import_character(remapped_sound[0])
                            remapped_sounds.append(tuple(remapped_sound))
                        frame["sounds"] = remapped_sounds
                    frame["placements"] = []
                    for placement in source_frame.get("placements", []):
                        remapped = list(placement)
                        remapped[1] = import_character(remapped[1])
                        frame["placements"].append(tuple(remapped))
                    local_frames.append(frame)
                local_sprite["frames"] = local_frames
                movie["v14_data"]["sprite_defs"].append(local_sprite)
                return local_id

            source_bitmap = external.get("bitmap_assets", {}).get(source_id)
            if source_bitmap is not None:
                local_bitmap = dict(source_bitmap)
                local_bitmap["character_id"] = local_id
                movie["bitmap_assets"][local_id] = local_bitmap
                return local_id

            if source_id in external.get("font_glyph_codes", {}) or source_id in external.get("font_names", {}):
                if source_id in external.get("font_glyph_codes", {}):
                    movie.setdefault("font_glyph_codes", {})[local_id] = list(external["font_glyph_codes"][source_id])
                if source_id in external.get("font_names", {}):
                    movie.setdefault("font_names", {})[local_id] = external["font_names"][source_id]
                return local_id

            raise SWFError(
                f"symbole {export_name!r} non pris en charge dans {external_path.name}"
            )

        if external_symbol is not None:
            imported_character_kinds[local_id] = 1
            local_frames = []
            v14_frames = []
            for frame in external_symbol["frames"]:
                local_rectangles = []
                placements = []
                for depth, x, y, width, height, color, bitmap_id, bitmap_format in frame["rectangles"]:
                    local_bitmap_id = (
                        import_bitmap(external, external_path, bitmap_id)
                        if bitmap_id else 0
                    )
                    local_rectangles.append((
                        depth, x, y, width, height, color,
                        local_bitmap_id, bitmap_format if local_bitmap_id else 0,
                    ))
                    graphic_id = allocate_character_id()
                    movie["v14_data"]["graphics"][graphic_id] = (
                        0, width * 20, 0, height * 20, color,
                        int(bool(local_bitmap_id)),
                        bitmap_format if local_bitmap_id else 0,
                        local_bitmap_id,
                    )
                    placements.append((
                        depth, graphic_id, 3,
                        (1.0, 0.0, 0.0, 1.0, float(x), float(y)),
                        IDENTITY_COLOR_TRANSFORM, "", [], 0, 0,
                    ))
                local_frames.append({
                    "rectangles": local_rectangles,
                    "action_scripts": list(frame["action_scripts"]),
                })
                v14_frames.append({
                    "sounds": [],
                    "action_scripts": list(frame["action_scripts"]),
                    "placements": placements,
                })
            local_symbol = {
                "character_id": local_id,
                "frames": local_frames,
                "init_actions": list(external_symbol["init_actions"]),
            }
            movie["symbols"].append(local_symbol)
            movie["v14_data"]["sprite_defs"].append({
                "character_id": local_id,
                "labels": [],
                "init_actions": list(external_symbol["init_actions"]),
                "frames": v14_frames,
            })
            for sprite in movie["v14_data"]["sprite_defs"]:
                for frame in sprite["frames"]:
                    frame["placements"] = [
                        (*placement[:2], 1, *placement[3:])
                        if placement[1] == local_id else placement
                        for placement in frame["placements"]
                    ]
        else:
            import_character(external_id, local_id)
        if not any(name == export_name for _, name in movie["symbol_linkages"]):
            movie["symbol_linkages"].append((local_id, export_name))

    for sprite in movie["v14_data"]["sprite_defs"]:
        for frame in sprite["frames"]:
            frame["placements"] = [
                (
                    *placement[:2],
                    imported_character_kinds.get(placement[1], placement[2]),
                    *placement[3:],
                )
                for placement in frame["placements"]
            ]


def parse_avm1_action_block(
    payload: bytes,
    opcode_counts: collections.Counter,
    unsupported_opcodes: collections.Counter,
    require_action_end: bool = True,
    extra_branch_targets: set[int] | None = None,
) -> tuple[list[tuple[int, int]], bool]:
    actions = []
    offset = 0
    skipped = False
    terminated = False
    action_offsets = set()
    cfg_edges: dict[int, tuple[int | None, int | None]] = {}
    while offset < len(payload):
        action_offset = offset
        opcode = payload[offset]
        offset += 1
        if opcode == 0:
            action_offsets.add(action_offset)
            if any(payload[offset:]):
                # Recover concatenated SWF action segments separated by an
                # intermediate ActionEnd; the runtime treats that marker as
                # a no-op when executable records follow it.
                cfg_edges[action_offset] = (None, offset)
                continue
            cfg_edges[action_offset] = (None, None)
            terminated = True
            break
        if opcode >= 0x80:
            if offset + 2 > len(payload):
                raise SWFError("longueur d'ActionRecord tronquée")
            action_length = struct.unpack_from("<H", payload, offset)[0]
            offset += 2
            end = offset + action_length
            if end > len(payload):
                raise SWFError("ActionRecord dépasse le tag DoAction")
            action_data = payload[offset:end]
            offset = end
        else:
            action_data = b""

        opcode_counts[AVM1_ACTION_NAMES.get(opcode, f"0x{opcode:02X}")] += 1
        if opcode in AVM1_SUPPORTED_ACTIONS:
            if opcode in (0x81, 0x99, 0x9D):
                if len(action_data) != 2:
                    raise SWFError("taille invalide pour une action AVM1")
                operand = (
                    struct.unpack("<H", action_data)[0]
                    if opcode == 0x81
                    else 0
                )
                branch_target = None
                if opcode in (0x99, 0x9D):
                    branch_target = offset + struct.unpack("<h", action_data)[0]
            elif opcode in (0x8B, 0x8C):
                if not action_data.endswith(b"\0") or action_data.count(b"\0") != 1:
                    raise SWFError("taille invalide pour une action AVM1 à chaîne")
                operand = 0
            elif opcode == 0x9F:
                if len(action_data) not in (1, 3) or action_data[0] & ~0x03 or bool(action_data[0] & 0x02) != (len(action_data) == 3):
                    raise SWFError("taille ou indicateurs invalides pour ActionGotoFrame2")
                operand = 0
            elif opcode == 0x8A:
                if len(action_data) != 3:
                    raise SWFError("taille invalide pour ActionWaitForFrame")
                operand = 0
            elif opcode == 0x8D:
                if len(action_data) != 1:
                    raise SWFError("taille invalide pour ActionWaitForFrame2")
                operand = 0
            elif opcode == 0x8F:
                if len(action_data) < 8 or (action_data[0] & ~0x07):
                    raise SWFError("en-tête ActionTry AVM1 invalide")
                try_size, catch_size, finally_size = struct.unpack_from("<HHH", action_data, 1)
                if action_data[0] & 0x04:
                    if len(action_data) != 8:
                        raise SWFError("registre ActionTry AVM1 invalide")
                else:
                    name_bytes = action_data[7:]
                    if not name_bytes.endswith(b"\0") or name_bytes.count(b"\0") != 1:
                        raise SWFError("nom ActionTry AVM1 invalide")
                blocks_total = try_size + catch_size + finally_size
                if offset + blocks_total > len(payload):
                    raise SWFError("corps ActionTry AVM1 tronqué")
                try_targets: set[int] = set()
                if catch_size > 0:
                    try_targets.add(try_size + catch_size)
                if finally_size > 0 or catch_size > 0:
                    try_targets.add(try_size + catch_size + finally_size)
                catch_targets: set[int] = set()
                if finally_size > 0:
                    catch_targets.add(catch_size + finally_size)
                for bsize, btargets in (
                    (try_size, try_targets),
                    (catch_size, catch_targets),
                    (finally_size, None),
                ):
                    if bsize > 0:
                        _, sub_skipped = parse_avm1_action_block(
                            payload[offset:offset + bsize], opcode_counts, unsupported_opcodes,
                            require_action_end=False,
                            extra_branch_targets=btargets,
                        )
                        skipped |= sub_skipped
                        offset += bsize
                operand = 0
            elif opcode == 0x94:
                if len(action_data) != 2:
                    raise SWFError("en-tête ActionWith AVM1 invalide")
                code_size = struct.unpack("<H", action_data)[0]
                if offset + code_size > len(payload):
                    raise SWFError("corps ActionWith AVM1 tronqué")
                _, with_skipped = parse_avm1_action_block(
                    payload[offset:offset + code_size], opcode_counts, unsupported_opcodes,
                    require_action_end=False,
                )
                offset += code_size
                skipped |= with_skipped
                operand = 0
            elif opcode == 0x87:
                if len(action_data) != 1:
                    raise SWFError("taille invalide pour ActionStoreRegister")
                operand = action_data[0]
            elif opcode == 0x89:
                if len(action_data) != 1:
                    raise SWFError("taille invalide pour ActionStrictMode")
                operand = action_data[0]
            elif opcode == 0x83:
                if action_data.count(b"\0") != 2 or not action_data.endswith(b"\0"):
                    raise SWFError("chaînes invalides pour ActionGetURL")
                operand = 0
            elif opcode == 0x9A:
                if len(action_data) != 1 or action_data[0] & 0x3C:
                    raise SWFError("drapeaux invalides pour ActionGetURL2")
                operand = 0
            elif opcode in AVM1_TIMELINE_ACTIONS:
                if action_data:
                    raise SWFError("taille invalide pour une action de timeline AVM1")
                operand = 0
            elif opcode == 0x96:
                if not _validate_avm1_push(action_data):
                    unsupported_opcodes["PushValueType"] += 1
                    skipped = True
                    continue
                operand = 0
            elif opcode == 0x88:
                if not _validate_avm1_constant_pool(action_data):
                    unsupported_opcodes["ConstantPoolLimit"] += 1
                    skipped = True
                    continue
                operand = 0
            elif opcode in (0x8E, 0x9B):
                cursor = action_data.find(b"\0")
                if cursor < 0 or cursor + 3 > len(action_data):
                    raise SWFError("en-tête DefineFunction AVM1 tronqué")
                cursor += 1
                parameter_count = struct.unpack_from("<H", action_data, cursor)[0]
                cursor += 2
                if parameter_count > 256:
                    unsupported_opcodes["FunctionParameterLimit"] += 1
                    skipped = True
                    continue
                if opcode == 0x8E:
                    if cursor + 3 > len(action_data):
                        raise SWFError("en-tête DefineFunction2 AVM1 tronqué")
                    cursor += 3  # nombre de registres et indicateurs de préchargement
                for _ in range(parameter_count):
                    if opcode == 0x8E:
                        if cursor >= len(action_data):
                            raise SWFError("paramètre DefineFunction2 AVM1 tronqué")
                        cursor += 1  # registre du paramètre
                    end = action_data.find(b"\0", cursor)
                    if end < 0 or end - cursor > MAX_AVM1_STRING_BYTES:
                        raise SWFError("nom de paramètre AVM1 invalide")
                    cursor = end + 1
                if cursor + 2 > len(action_data):
                    raise SWFError("taille du corps de fonction AVM1 absente")
                code_size = struct.unpack_from("<H", action_data, cursor)[0]
                cursor += 2
                if cursor != len(action_data) or offset + code_size > len(payload):
                    raise SWFError(
                        "taille du corps DefineFunction AVM1 invalide "
                        f"(opcode=0x{opcode:02X}, corps={code_size}, "
                        f"début={cursor}, charge={len(action_data)}, "
                        f"restant={len(payload) - offset})"
                    )
                _, function_skipped = parse_avm1_action_block(
                    payload[offset:offset + code_size], opcode_counts, unsupported_opcodes,
                    require_action_end=False,
                )
                offset += code_size
                skipped |= function_skipped
                operand = 0
            else:
                if opcode not in AVM1_SIMPLE_ACTIONS or action_data:
                    raise SWFError(
                        f"taille invalide pour une action AVM1 "
                        f"(opcode=0x{opcode:02X}, données={len(action_data)})"
                    )
                operand = 0
            actions.append((opcode, operand))
            action_offsets.add(action_offset)
            if opcode == 0x99:
                cfg_edges[action_offset] = (branch_target, None)
            elif opcode == 0x9D:
                cfg_edges[action_offset] = (branch_target, offset)
            elif opcode in (0x3E, 0x2A):
                cfg_edges[action_offset] = (None, None)
            else:
                cfg_edges[action_offset] = (None, offset)
        else:
            unsupported_opcodes[
                AVM1_ACTION_NAMES.get(opcode, f"0x{opcode:02X}")
            ] += 1
            skipped = True

    if payload and not terminated and require_action_end:
        raise SWFError("bloc DoAction sans ActionEnd")
    if terminated and any(payload[offset:]):
        unsupported_opcodes["TrailingDataAfterActionEnd"] += 1
        skipped = True
    # Only skip blocks when an unconditional path from entry hits an invalid branch;
    # obfuscated SWFs place dead-code jumps behind conditional If (0x9D) guards,
    # and the runtime safely stops if a taken branch ever lands on an invalid offset.
    def _has_invalid_branch(follow_if: bool) -> bool:
        reachable_offsets = set()
        pending_offsets = [0] if 0 in cfg_edges else []
        while pending_offsets:
            cur = pending_offsets.pop()
            if cur in reachable_offsets or cur not in cfg_edges:
                continue
            reachable_offsets.add(cur)
            target_offset, next_offset = cfg_edges[cur]
            is_if = target_offset is not None and next_offset is not None
            if is_if and not follow_if:
                continue
            if target_offset is not None:
                if (
                    target_offset not in action_offsets
                    and not (not require_action_end and target_offset == len(payload))
                    and not (extra_branch_targets and target_offset in extra_branch_targets)
                ):
                    return True
                pending_offsets.append(target_offset)
            if next_offset is not None and next_offset in cfg_edges:
                pending_offsets.append(next_offset)
        return False

    if _has_invalid_branch(follow_if=False):
        unsupported_opcodes["InvalidBranchTarget"] += 1
        skipped = True
    elif _has_invalid_branch(follow_if=True):
        unsupported_opcodes["InvalidBranchTarget"] += 1
    return actions, skipped


def _read_place_full_matrix(
    tag_code: int, payload: bytes, swf_version: int
) -> tuple[float, float, float, float, int, int] | None:
    if tag_code == 4:
        return read_full_matrix_at(payload, 4)[0] if len(payload) > 4 else None
    if tag_code == 26:
        flags = payload[0]
        if not (flags & 0x04):
            return None
        offset = 3 + (2 if flags & 0x02 else 0)
        return read_full_matrix_at(payload, offset)[0]
    if tag_code == 70:
        flags1, flags2 = payload[0], payload[1]
        if not (flags1 & 0x04):
            return None
        offset = 4
        has_character = bool(flags1 & 0x02)
        has_image = bool(flags2 & 0x10)
        if bool(flags2 & 0x08) or (has_image and not has_character):
            offset = payload.find(b"\0", offset) + 1
        if has_character:
            offset += 2
        return read_full_matrix_at(payload, offset)[0]
    return None


def parse_swf(
    data: bytes,
    source_path: Path | None = None,
    import_stack: tuple[Path, ...] = (),
    font_dir: Path | None = None,
) -> dict:
    if font_dir is not None:
        font_dir = Path(font_dir)
    if source_path is not None:
        source_path = Path(source_path).resolve()
        if source_path in import_stack:
            raise SWFError(f"cycle ImportAssets détecté: {source_path}")
        import_stack = (*import_stack, source_path)
    version, body = decompress_swf(data)
    image_decoder = shutil.which("ffmpeg")
    stage_bounds, offset = read_rect(body)
    if offset + 4 > len(body):
        raise SWFError("en-tête de timeline incomplet")
    fps_raw, declared_frames = struct.unpack_from("<HH", body, offset)
    offset += 4
    fps = fps_raw / 256
    if fps <= 0:
        raise SWFError("fréquence SWF invalide")
    stage_width = max(1, round((stage_bounds[1] - stage_bounds[0]) / 20))
    stage_height = max(1, round((stage_bounds[3] - stage_bounds[2]) / 20))

    root_records = parse_tag_records(body[offset:])
    symbol_linkages = parse_symbol_linkages(root_records)
    shapes = {}
    morph_shapes = {}
    morph_defs = {}
    scale9_grids = {}
    deferred_shapes = []
    bitmap_assets = {}
    font_glyph_codes = {}
    font_names = {}
    csm_text_settings = {}
    edit_text_fields = {}
    sprites = {}
    buttons = {}
    button_sounds = {}
    sounds = {}
    video_streams = {}
    video_packets = collections.defaultdict(list)
    next_stream_sound_id = 0xFFFF

    def add_stream_sound(sound: dict) -> int:
        nonlocal next_stream_sound_id
        while next_stream_sound_id in sounds and next_stream_sound_id > 0:
            next_stream_sound_id -= 1
        if next_stream_sound_id <= 0:
            raise SWFError("plus d'identifiants disponibles pour les blocs audio SWF")
        sound_id = next_stream_sound_id
        next_stream_sound_id -= 1
        sound["character_id"] = sound_id
        sounds[sound_id] = sound
        return sound_id

    jpeg_tables = next((payload for code, payload in root_records if code == 8), b"")
    init_actions = collections.defaultdict(list)
    tag_counts = collections.Counter()
    unsupported = collections.Counter()
    approximations = collections.Counter()
    action_opcode_counts = collections.Counter()
    unsupported_action_opcodes = collections.Counter()
    action_scripts_skipped = 0
    rotated_objects = 0

    def collect_font_names(records: list[tuple[int, bytes]], depth: int = 0) -> None:
        if depth > MAX_SPRITE_DEPTH:
            raise SWFError("imbrication de sprites trop profonde")
        for tag_code, payload in records:
            if tag_code in (48, 75):
                font_id, font_name = parse_define_font2_name(payload, version)
                if font_name:
                    font_names[font_id] = font_name
            elif tag_code == 88:
                font_id, font_name = parse_define_font_name(payload, version)
                if font_name:
                    font_names[font_id] = font_name
            elif tag_code in (13, 62):
                font_id, font_name = parse_define_font_info_name(payload, version)
                if font_name:
                    font_names.setdefault(font_id, font_name)
            elif tag_code == 91:
                font_id, font_name = parse_define_font4_name(payload, version)
                if font_name:
                    font_names.setdefault(font_id, font_name)
            elif tag_code == 39:
                if len(payload) < 4:
                    raise SWFError("DefineSprite tronqué")
                collect_font_names(parse_tag_records(payload[4:]), depth + 1)

    def collect_definitions(records: list[tuple[int, bytes]], depth: int = 0) -> None:
        nonlocal rotated_objects, action_scripts_skipped
        if depth > MAX_SPRITE_DEPTH:
            raise SWFError("imbrication de sprites trop profonde")
        for tag_code, payload in records:
            tag_counts[tag_code] += 1
            if tag_code not in SUPPORTED_TAGS:
                unsupported[TAG_NAMES.get(tag_code, f"Tag {tag_code}")] += 1
            if tag_code == 78:
                if len(payload) < 3:
                    raise SWFError("DefineScalingGrid tronqué")
                scale9_character = struct.unpack_from("<H", payload)[0]
                scale9_grids[scale9_character], _ = read_rect(payload, 2)
            if tag_code in (2, 22, 32, 83):
                deferred_shapes.append((tag_code, payload))
            elif tag_code in (46, 84):
                character_id, bounds, end_bounds, color, end_color = parse_morph_shape_bounds(payload, tag_code)
                shapes[character_id] = (bounds, color, False, None)
                morph_shapes[character_id] = (bounds, end_bounds, color, end_color)
                mdef = parse_morph_shape_def(payload, tag_code)
                if mdef is not None:
                    morph_defs[character_id] = mdef
                    approximations["MorphShapesVectorRasterized"] += 1
                else:
                    approximations["MorphShapesRenderedAsSolidBounds"] += 1
            elif tag_code in (20, 36):
                bitmap = decode_lossless_bitmap(tag_code, payload)
                bitmap_assets[bitmap["character_id"]] = bitmap
            elif tag_code == 10:
                font_id, _ = parse_define_font(payload)
                font_glyph_codes.setdefault(font_id, [])
            elif tag_code in (48, 75):
                font_id, glyph_codes = parse_define_font2_codes(payload)
                font_glyph_codes[font_id] = glyph_codes
            elif tag_code in (13, 62):
                font_id, glyph_codes = parse_define_font_info_codes(payload, tag_code)
                if glyph_codes and not font_glyph_codes.get(font_id):
                    font_glyph_codes[font_id] = glyph_codes
            elif tag_code == 74:
                csm_setting = parse_csm_text_settings(payload)
                csm_text_settings[csm_setting["text_id"]] = csm_setting
            elif tag_code == 17:
                button_id, b_sounds = parse_define_button_sound(payload)
                button_sounds[button_id] = b_sounds
                if button_id in buttons:
                    buttons[button_id]["sounds"] = b_sounds
            elif tag_code in (11, 33):
                text_asset = rasterize_define_text(
                    payload, font_glyph_codes, define_text2=tag_code == 33,
                    font_names=font_names, font_dir=font_dir,
                )
                if text_asset:
                    bitmap_assets[text_asset["character_id"]] = text_asset
                    approximations["StaticTextRasterizedWithFont"] += 1
                    if text_asset["missing_glyphs"]:
                        unsupported["StaticTextUnmappedGlyphs"] += text_asset["missing_glyphs"]
            elif tag_code in (7, 34):
                if tag_code == 7:
                    button_id, records, conditional_actions = parse_define_button(payload)
                else:
                    button_id, records, conditional_actions = parse_define_button2(payload)
                decoded_actions = []
                for condition_flags, bytecode in conditional_actions:
                    _, skipped = parse_avm1_action_block(
                        bytecode, action_opcode_counts, unsupported_action_opcodes,
                        require_action_end=(tag_code == 7),
                    )
                    if skipped:
                        action_scripts_skipped += 1
                        unsupported["ActionScriptUnsupportedInstructions"] += 1
                    event_flags = 0
                    # BUTTONCONDACTION is a sequence of UB bit fields. SWF
                    # stores bits MSB-first within each byte, even though its
                    # UI16 values are little-endian. Keep these masks in the
                    # numeric form produced by unpack_from('<H').
                    for swf_flag, runtime_flag in (
                        (0x080, 0x00002000),  # idle -> over/down: press
                        (0x040, 0x00000800),  # out/down -> idle: release outside
                        (0x020, 0x00000100),  # out/down -> over/down: drag over
                        (0x010, 0x00004000),  # over/down -> out/down: drag out
                        (0x008, 0x00001000),  # over/down -> over/up: release
                        (0x004, 0x00002000),  # over/up -> over/down: press
                        (0x002, 0x00000200),  # over/up -> idle: roll out
                        (0x001, 0x00000400),  # idle -> over/up: roll over
                        (0x100, 0x00001000),  # over/down -> idle: release
                    ):
                        if condition_flags & swf_flag:
                            event_flags |= runtime_flag
                    key_code = (condition_flags >> 9) & 0x7F
                    if key_code:
                        event_flags |= 0x00020000  # CondKeyPress
                    else:
                        key_code = 0
                    if event_flags:
                        decoded_actions.append((event_flags, key_code, bytecode, not skipped))
                    else:
                        unsupported["ButtonActionConditionIgnored"] += 1
                approximations["ButtonConditionalActionsRetained"] += len(decoded_actions)
                buttons[button_id] = {
                    "records": records,
                    "actions": decoded_actions,
                    "sounds": button_sounds.get(button_id, {}),
                }
            elif tag_code == 21:
                if len(payload) < 4:
                    raise SWFError("DefineBitsJPEG2 tronqué")
                character_id = struct.unpack_from("<H", payload)[0]
                bitmap_assets[character_id] = make_swf_bitmap_asset(character_id, payload[2:])
            elif tag_code == 6:
                if len(payload) < 3:
                    raise SWFError("DefineBits tronqué")
                character_id = struct.unpack_from("<H", payload)[0]
                image_data = payload[2:]
                if jpeg_tables and jpeg_tables.endswith(b"\xff\xd9") and image_data.startswith(b"\xff\xd8"):
                    image_data = jpeg_tables[:-2] + image_data[2:]
                else:
                    image_data = jpeg_tables + image_data
                image_data = normalize_swf_jpeg(image_data)
                bitmap_assets[character_id] = make_jpeg_asset(character_id, image_data)
            elif tag_code in (35, 90):
                header_size = 8 if tag_code == 90 else 6
                if len(payload) < header_size:
                    raise SWFError(f"{TAG_NAMES[tag_code]} tronqué")
                character_id, alpha_offset = struct.unpack_from("<HI", payload)
                deblock = struct.unpack_from("<H", payload, 6)[0] if tag_code == 90 else 0
                image_end = header_size + alpha_offset
                if image_end > len(payload):
                    raise SWFError(f"décalage alpha {TAG_NAMES[tag_code]} hors limites")
                image_data = payload[header_size:image_end]
                base_asset = make_swf_bitmap_asset(character_id, image_data)
                width, height = base_asset["width"], base_asset["height"]
                if image_end < len(payload):
                    alpha_data = zlib.decompress(payload[image_end:])
                    if len(alpha_data) != width * height:
                        raise SWFError(f"canal alpha {TAG_NAMES[tag_code]} de taille incorrecte")
                    if base_asset["extension"] == "png":
                        decoded_rgba = decode_png_rgba(base_asset["data"])
                        if decoded_rgba is not None:
                            _, _, raw_bytes = decoded_rgba
                            rgba = bytearray(raw_bytes)
                        else:
                            try:
                                from PIL import Image
                                with Image.open(io.BytesIO(base_asset["data"])) as image:
                                    rgba = bytearray(image.convert("RGBA").tobytes())
                            except Exception as exc:
                                raise SWFError(f"canal alpha {TAG_NAMES[tag_code]} invalide: {exc}") from exc
                        resized_alpha = resize_alpha_plane(alpha_data, width, height,
                            base_asset["image_width"], base_asset["image_height"])
                        for index, alpha in enumerate(resized_alpha):
                            rgba[index * 4 + 3] = alpha
                        if tag_code == 90 and deblock:
                            apply_jpeg_deblocking(rgba, base_asset["image_width"], base_asset["image_height"], deblock)
                        base_asset["data"] = encode_rgba_png(
                            base_asset["image_width"], base_asset["image_height"], bytes(rgba))
                        bitmap_assets[character_id] = base_asset
                    else:
                        approximations["JPEG3AlphaIgnored"] += 1
                        bitmap_assets[character_id] = base_asset
                else:
                    if tag_code == 90 and deblock and base_asset["extension"] == "png":
                        decoded_rgba = decode_png_rgba(base_asset["data"])
                        if decoded_rgba is not None:
                            _, _, raw_bytes = decoded_rgba
                            rgba = bytearray(raw_bytes)
                            apply_jpeg_deblocking(rgba, base_asset["image_width"], base_asset["image_height"], deblock)
                            base_asset["data"] = encode_rgba_png(
                                base_asset["image_width"], base_asset["image_height"], bytes(rgba))
                    bitmap_assets[character_id] = base_asset
            elif tag_code == 37:
                text_field = rasterize_edit_text(
                    payload, version, font_names=font_names, font_dir=font_dir
                )
                if text_field:
                    edit_text_fields[text_field["character_id"]] = text_field
                    if text_field.get("image"):
                        bitmap_assets[text_field["character_id"]] = text_field
                        approximations["EditTextRasterizedWithSystemFont"] += 1
                        if text_field["initial_text"]:
                            approximations["EditTextInitialValuesRendered"] += 1
                    elif not text_field.get("variable"):
                        unsupported["EditTextWithoutInitialValue"] += 1
            elif tag_code == 14:
                sound = parse_define_sound(payload)
                sounds[sound["character_id"]] = sound
            elif tag_code == 60:
                if len(payload) < 10:
                    raise SWFError("DefineVideoStream tronqué")
                character_id, num_frames, width, height = struct.unpack_from("<HHHH", payload)
                codec_id = payload[9]
                if (character_id == 0 or num_frames == 0 or width == 0 or height == 0 or
                        width * height > MAX_BITMAP_PIXELS):
                    raise SWFError("DefineVideoStream invalide ou hors limites")
                if character_id in video_streams:
                    raise SWFError(f"DefineVideoStream {character_id} redéfini")
                video_streams[character_id] = {
                    "num_frames": num_frames,
                    "width": width,
                    "height": height,
                    "codec_id": codec_id,
                }
            elif tag_code == 61:
                if len(payload) < 4:
                    raise SWFError("VideoFrame tronquée")
                stream_id, frame_number = struct.unpack_from("<HH", payload)
                video_packets[stream_id].append((frame_number, payload[4:]))
            elif tag_code == 39:
                if len(payload) < 4:
                    raise SWFError("DefineSprite tronqué")
                character_id, declared_frames = struct.unpack_from("<HH", payload)
                nested_records = parse_tag_records(payload[4:])
                sprites[character_id] = {
                    "declared_frames": declared_frames,
                    "records": nested_records,
                }
                collect_definitions(nested_records, depth + 1)
            elif tag_code == 59:
                if len(payload) < 2:
                    raise SWFError("DoInitAction tronqué")
                character_id = struct.unpack_from("<H", payload)[0]
                bytecode = payload[2:]
                _, skipped = parse_avm1_action_block(
                    bytecode, action_opcode_counts, unsupported_action_opcodes
                )
                if skipped:
                    action_scripts_skipped += 1
                    unsupported["ActionScriptUnsupportedInstructions"] += 1
                init_actions[character_id].append((bytecode, not skipped))
            elif tag_code == 4:
                if len(payload) < 4:
                    raise SWFError("PlaceObject tronqué")
                matrix = read_matrix(payload, 4) if len(payload) > 4 else None
                rotated_objects += int(matrix is not None and matrix[4])
            elif tag_code == 26:
                _, _, matrix, color_transform, _, _, _, _ = parse_place_object2(payload, version)
                rotated_objects += int(matrix is not None and matrix[4])
            elif tag_code == 70:
                _, _, matrix, color_transform, _, flags1, flags2, _, _, _, _, _ = parse_place_object3(payload, version)
                rotated_objects += int(matrix is not None and matrix[4])
                for flag, feature in (
                    (0x10, "MorphRatio"),
                    (0x40, "ClipDepth"),
                ):
                    if flags1 & flag:
                        unsupported[feature] += 1
                for flag, feature in (
                    (0x04, "BitmapCaching"),
                    (0x08, "ClassBindings"),
                    (0x10, "EmbeddedImages"),
                    (0x20, "DisplayObjectVisibility"),
                    (0x40, "OpaqueBackground"),
                ):
                    if flags2 & flag:
                        unsupported[feature] += 1

    if font_dir is not None:
        if extract_embedded_fonts(root_records, version, font_dir):
            _font_family_index.cache_clear()
    collect_font_names(root_records)
    for font_id, font_name in list(font_names.items()):
        font_names[font_id] = _canonical_font_face(font_name, font_dir)
    collect_definitions(root_records)
    for scale9_character in list(scale9_grids):
        if scale9_character not in sprites and scale9_character not in buttons:
            unsupported["Scale9GridNonSpriteCharacter"] += 1
            del scale9_grids[scale9_character]
    bitmap_pil_images = {}
    if deferred_shapes or morph_defs:
        try:
            from PIL import Image
            for bmp_id, bmp_asset in bitmap_assets.items():
                if bmp_asset.get("asset_type") == "bitmap" and bmp_asset.get("data"):
                    try:
                        with Image.open(io.BytesIO(bmp_asset["data"])) as img:
                            bitmap_pil_images[bmp_id] = (
                                img.convert("RGBA"),
                                bmp_asset["width"],
                                bmp_asset["height"],
                            )
                    except Exception:
                        pass
        except ImportError:
            pass
    for tag_code, payload in deferred_shapes:
        character_id, bounds, color, gradient_approximated, bitmap_id, gradient = parse_shape(tag_code, payload)
        shape_asset = rasterize_full_shape(tag_code, payload, bounds, bitmap_pil_images)
        if shape_asset is not None:
            bitmap_assets[character_id] = shape_asset
            color = None
            bitmap_id = character_id
            approximations["SimpleVectorShapesRasterized"] += 1
        elif gradient is not None:
            bitmap_assets[character_id] = rasterize_gradient_fill(
                character_id, bounds, gradient
            )
            color = None
            bitmap_id = character_id
            approximations["GradientFillsRasterizedToBounds"] += 1
            approximations["GradientMatrixAndShapeClippingIgnored"] += 1
        elif color is not None and bitmap_id is None:
            shape_asset = rasterize_simple_shape(
                tag_code, payload, bounds, color
            )
            if shape_asset is not None:
                bitmap_assets[character_id] = shape_asset
                color = None
                bitmap_id = character_id
                approximations["SimpleVectorShapesRasterized"] += 1
        if shape_asset is None and color is None and bitmap_id is None:
            approximations["VectorShapesNotRendered"] += 1
        shapes[character_id] = (bounds, color, gradient_approximated, bitmap_id)
        if shape_asset is None:
            if gradient_approximated and gradient is None:
                approximations["GradientFillsSampledAsSolid"] += 1
            if bitmap_id is not None:
                approximations["BitmapFillsStretchedToShapeBounds"] += 1
    for character_id in init_actions:
        if character_id not in sprites:
            unsupported["DoInitActionForMissingSprite"] += len(init_actions[character_id])

    video_frame_assets = {}
    used_video_character_ids = (
        set(bitmap_assets) | set(shapes) | set(sprites) | set(buttons) |
        set(sounds) | set(video_streams)
    )
    next_video_character_id = 0xFFFF
    for stream_id, packets in video_packets.items():
        stream = video_streams.get(stream_id)
        if stream is None:
            unsupported["VideoFrameWithoutStream"] += len(packets)
            continue
        codec_id = stream["codec_id"]
        if codec_id not in (2, 3, 4, 5):
            unsupported[f"VideoCodec{codec_id}"] += len(packets)
            continue
        if image_decoder is None:
            unsupported["VideoDecoderUnavailable"] += len(packets)
            continue
        try:
            decoded_images = decode_swf_video_stream(
                image_decoder, codec_id, stream["width"], stream["height"],
                fps, packets,
            )
        except SWFError:
            unsupported["VideoDecodeFailed"] += len(packets)
            continue
        for (frame_number, _), image_data in zip(packets, decoded_images):
            while next_video_character_id in used_video_character_ids and next_video_character_id > 0:
                next_video_character_id -= 1
            if next_video_character_id <= 0:
                raise SWFError("plus d'identifiants disponibles pour les frames vidéo")
            character_id = next_video_character_id
            next_video_character_id -= 1
            used_video_character_ids.add(character_id)
            video_frame_assets[(stream_id, frame_number)] = character_id
            scale = min(1.0, MAX_TEXTURE_DIMENSION / stream["width"],
                        MAX_TEXTURE_DIMENSION / stream["height"])
            bitmap_assets[character_id] = {
                "character_id": character_id,
                "width": stream["width"],
                "height": stream["height"],
                "image_width": max(1, int(stream["width"] * scale)),
                "image_height": max(1, int(stream["height"] * scale)),
                "extension": "png",
                "data": image_data,
                "asset_type": "bitmap",
            }

    identity = (1.0, 1.0, 0, 0, False)
    full_identity = (1.0, 0.0, 0.0, 1.0, 0, 0)

    def build_timeline(
        records: list[tuple[int, bytes]],
        allow_background: bool = False,
        allow_actions: bool = False,
    ) -> list[dict]:
        nonlocal action_scripts_skipped
        placements = {}
        timeline = []
        background_color = 0x000000FF
        pending_sounds = []
        pending_action_scripts = []
        pending_labels = []
        stream_header = None
        stream_sound = None
        current_video_frames = {}
        for tag_code, payload in records:
            if tag_code == 43:
                if not payload:
                    raise SWFError("FrameLabel tronqué")
                label_end = payload.find(b"\0")
                if label_end < 0 or label_end > 4096:
                    raise SWFError("FrameLabel invalide")
                label = payload[:label_end].decode("utf-8", errors="replace")
                pending_labels.append(label)
            elif tag_code == 12:
                actions, skipped = parse_avm1_action_block(
                    payload, action_opcode_counts, unsupported_action_opcodes
                )
                if skipped:
                    action_scripts_skipped += 1
                    unsupported["ActionScriptUnsupportedInstructions"] += 1
                if allow_actions:
                    pending_action_scripts.append((payload, not skipped))
                else:
                    if not skipped:
                        action_scripts_skipped += 1
                    unsupported["NestedDoAction"] += 1
            elif tag_code == 4:
                if len(payload) < 4:
                    raise SWFError("PlaceObject tronqué")
                character_id, depth = struct.unpack_from("<HH", payload)
                matrix = read_matrix(payload, 4) if len(payload) > 4 else identity
                full_matrix = _read_place_full_matrix(tag_code, payload, version) or full_identity
                video_stream_id = character_id if character_id in video_streams else None
                placements[depth] = {
                    "character_id": current_video_frames.get(video_stream_id, character_id),
                    "video_stream_id": video_stream_id,
                    "name": "",
                    "matrix": matrix,
                    "full_matrix": full_matrix,
                    "color_transform": IDENTITY_COLOR_TRANSFORM,
                    "start_frame": len(timeline),
                }
            elif tag_code in (26, 70):
                if tag_code == 26:
                    depth, character_id, matrix, color_transform, morph_ratio, instance_name, clip_depth, clip_actions = parse_place_object2(payload, version)
                    filter_list, blend_mode = [], None
                    has_filter_list, has_blend_mode = False, False
                else:
                    (depth, character_id, matrix, color_transform, morph_ratio, _, flags2,
                     instance_name, clip_depth, clip_actions, filter_list, blend_mode) = parse_place_object3(payload, version)
                    has_filter_list, has_blend_mode = bool(flags2 & 0x01), bool(flags2 & 0x02)
                full_matrix = _read_place_full_matrix(tag_code, payload, version)
                decoded_clip_actions = []
                for event_flags, key_code, bytecode in clip_actions:
                    _, skipped = parse_avm1_action_block(
                        bytecode, action_opcode_counts, unsupported_action_opcodes,
                        require_action_end=False,
                    )
                    if skipped:
                        action_scripts_skipped += 1
                        unsupported["ActionScriptUnsupportedInstructions"] += 1
                    decoded_clip_actions.append((event_flags, key_code, bytecode, not skipped))
                previous = placements.get(depth)
                if character_id is None:
                    if previous is not None:
                        if matrix is not None:
                            previous["matrix"] = matrix
                        if full_matrix is not None:
                            previous["full_matrix"] = full_matrix
                        if color_transform is not None:
                            previous["color_transform"] = color_transform
                        if morph_ratio is not None:
                            previous["morph_ratio"] = morph_ratio
                        if instance_name is not None:
                            previous["name"] = instance_name
                        if decoded_clip_actions:
                            previous["clip_actions"] = decoded_clip_actions
                        if clip_depth is not None:
                            previous["clip_depth"] = clip_depth
                        if has_filter_list:
                            previous["filters"] = filter_list
                        if has_blend_mode:
                            previous["blend_mode"] = blend_mode
                else:
                    button_actions = buttons.get(character_id, {}).get("actions", [])
                    video_stream_id = (
                        character_id if character_id in video_streams else None
                    )
                    placements[depth] = {
                        "character_id": current_video_frames.get(video_stream_id, character_id),
                        "video_stream_id": video_stream_id,
                        "name": instance_name or (previous.get("name", "") if previous else ""),
                        "matrix": matrix or (previous["matrix"] if previous else identity),
                        "full_matrix": full_matrix or (previous.get("full_matrix", full_identity) if previous else full_identity),
                        "color_transform": (
                            color_transform
                            or (
                                previous["color_transform"]
                                if previous
                                else IDENTITY_COLOR_TRANSFORM
                            )
                        ),
                        "start_frame": len(timeline),
                        "clip_depth": clip_depth if clip_depth is not None else (previous.get("clip_depth") if previous else None),
                        "morph_ratio": morph_ratio if morph_ratio is not None else (previous.get("morph_ratio", 0) if previous else 0),
                        "filters": filter_list if has_filter_list else (previous.get("filters", []) if previous else []),
                        "blend_mode": blend_mode if has_blend_mode else (previous.get("blend_mode", 0) if previous else 0),
                        "clip_actions": decoded_clip_actions or button_actions or (previous.get("clip_actions", []) if previous else []),
                    }
            elif tag_code == 61:
                if len(payload) < 4:
                    raise SWFError("VideoFrame tronquée")
                video_stream_id, frame_number = struct.unpack_from("<HH", payload)
                character_id = video_frame_assets.get((video_stream_id, frame_number))
                if character_id is not None:
                    current_video_frames[video_stream_id] = character_id
                    for placement in placements.values():
                        if placement.get("video_stream_id") == video_stream_id:
                            placement["character_id"] = character_id
            elif tag_code in (5, 28):
                if len(payload) >= (4 if tag_code == 5 else 2):
                    depth = struct.unpack_from("<H", payload, 2 if tag_code == 5 else 0)[0]
                    placements.pop(depth, None)
            elif tag_code == 9:
                if len(payload) < 3:
                    raise SWFError("SetBackgroundColor tronqué")
                if allow_background:
                    red, green, blue = payload[:3]
                    background_color = (red << 24) | (green << 16) | (blue << 8) | 0xFF
                else:
                    unsupported["SpriteSetBackgroundColor"] += 1
            elif tag_code in (18, 45):
                if len(payload) < 4:
                    raise SWFError(f"{TAG_NAMES[tag_code]} tronqué")
                stream_flags = payload[1]
                sound_format = stream_flags >> 4
                rate_code = (stream_flags >> 2) & 3
                channels = 2 if stream_flags & 1 else 1
                sample_width = 2 if stream_flags & 2 else 1
                sample_count = struct.unpack_from("<H", payload, 2)[0]
                if sound_format == 2 and len(payload) < 6:
                    raise SWFError(f"{TAG_NAMES[tag_code]} MP3 tronqué")
                if sound_format == 4:
                    sample_rate = 16000
                    sound_format = 6
                elif sound_format == 5:
                    sample_rate = 8000
                    sound_format = 6
                else:
                    sample_rate = SOUND_SAMPLE_RATES[rate_code]
                stream_header = {
                    "format": sound_format,
                    "sample_rate": sample_rate,
                    "channels": channels,
                    "sample_width": sample_width,
                    "sample_count": sample_count,
                }
                stream_sound = None
            elif tag_code == 15:
                if len(payload) < 3:
                    raise SWFError("StartSound tronqué")
                sound_id = struct.unpack_from("<H", payload)[0]
                sound_flags, loops, options, _ = parse_sound_info(payload, 2)
                pending_sounds.append(
                    (sound_id, sound_flags, loops, options)
                    if options["in_point"] is not None or options["out_point"] is not None or options["envelope"]
                    else (sound_id, sound_flags, loops)
                )
            elif tag_code == 89:
                class_name, sound_flags, loops, options = parse_start_sound2(payload)
                sound_id = next(
                    (cid for cid, name in symbol_linkages if name == class_name and cid in sounds),
                    None,
                )
                if sound_id is not None:
                    pending_sounds.append(
                        (sound_id, sound_flags, loops, options)
                        if options["in_point"] is not None or options["out_point"] is not None or options["envelope"]
                        else (sound_id, sound_flags, loops)
                    )
                else:
                    unsupported["StartSound2UnresolvedClass"] += 1
            elif tag_code == 19:
                if stream_header is None:
                    unsupported["SoundStreamBlockWithoutHeader"] += 1
                    continue
                block_data = payload
                block_samples = stream_header["sample_count"]
                seek_samples = 0
                if stream_header["format"] == 2:
                    if len(payload) < 4:
                        raise SWFError("SoundStreamBlock MP3 tronqué")
                    block_samples, seek_samples = struct.unpack_from("<Hh", payload)
                    block_data = payload[4:]
                # MP3 stream blocks with a zero sample count and no payload
                # represent silence. They do not make the audio unsupported.
                if block_samples <= 0 and not block_data:
                    continue
                if not block_data or block_samples <= 0:
                    unsupported["EmptySoundStreamBlock"] += 1
                    continue
                if stream_sound is None:
                    stream_sound = dict(stream_header)
                    stream_sound.update({
                        "sample_count": 0,
                        "mp3_seek_samples": seek_samples,
                        "data": bytearray(),
                    })
                    sound_id = add_stream_sound(stream_sound)
                    pending_sounds.append((sound_id, 0, 1))
                if stream_sound["sample_count"] + block_samples > 0xFFFFFFFF:
                    raise SWFError("flux audio SWF trop long")
                stream_sound["sample_count"] += block_samples
                stream_sound["data"].extend(block_data)
            elif tag_code == 1:
                if len(placements) > MAX_OBJECTS_PER_FRAME:
                    raise SWFError(f"plus de {MAX_OBJECTS_PER_FRAME} objets sur une frame")
                timeline.append({
                    "placements": {
                        depth: dict(placement)
                        for depth, placement in placements.items()
                    },
                    "background": background_color,
                    "sounds": pending_sounds,
                    "action_scripts": pending_action_scripts,
                    "labels": pending_labels,
                })
                pending_sounds = []
                pending_action_scripts = []
                pending_labels = []
        return timeline or [{
            "placements": {},
            "background": background_color,
            "sounds": [],
            "action_scripts": [],
            "labels": [],
        }]

    sprite_timelines = {
        character_id: build_timeline(sprite["records"], allow_actions=True)
        for character_id, sprite in sprites.items()
    }
    for character_id, sprite in sprites.items():
        if sprite["declared_frames"] and len(sprite_timelines[character_id]) < sprite["declared_frames"]:
            sprite_timelines[character_id].extend(
                [{}] * (sprite["declared_frames"] - len(sprite_timelines[character_id]))
            )
    for button_id, button in buttons.items():
        up_records = [r for r in button["records"] if r["state_mask"] & 0x01]
        if not up_records:
            up_records = [r for r in button["records"] if r["state_mask"] & 0x06]
        if not up_records:
            up_records = [r for r in button["records"] if r["state_mask"] & 0x08]
        placements = {}
        for record in up_records:
            placements[record["depth"]] = {
                "character_id": record["character_id"],
                "name": "",
                "matrix": record["matrix"],
                "full_matrix": record["full_matrix"],
                "color_transform": record["color_transform"],
                "start_frame": 0,
                "clip_actions": button["actions"],
            }
        if button_id not in sprite_timelines:
            sprite_timelines[button_id] = [{
                "placements": placements,
                "background": 0x000000FF,
                "sounds": [],
                "action_scripts": [],
                "labels": [],
            }]
        approximations["ButtonUpStateRendered"] += len(placements)

    root_timeline = build_timeline(
        root_records, allow_background=True, allow_actions=True
    )
    if len(root_timeline) > 100000:
        raise SWFError("le film dépasse 100000 frames")
    root_executable_commands = 0
    for frame in root_timeline:
        for script_index, (bytecode, executable) in enumerate(frame["action_scripts"]):
            if not executable:
                continue
            actions, _ = parse_avm1_action_block(
                bytecode, collections.Counter(), collections.Counter()
            )
            if any(
                opcode == 0x81 and operand >= len(root_timeline)
                for opcode, operand in actions
            ):
                frame["action_scripts"][script_index] = (bytecode, False)
                action_scripts_skipped += 1
                unsupported["GotoFrameOutsideRootTimeline"] += 1
                unsupported_action_opcodes["GotoFrameOutsideRootTimeline"] += 1
            else:
                root_executable_commands += len(actions)

    def compose(
        parent: tuple[float, float, int, int, bool],
        local: tuple[float, float, int, int, bool],
    ) -> tuple[float, float, float, float, bool]:
        parent_x, parent_y, parent_tx, parent_ty, parent_rotated = parent
        local_x, local_y, local_tx, local_ty, local_rotated = local
        return (
            parent_x * local_x,
            parent_y * local_y,
            parent_x * local_tx + parent_tx,
            parent_y * local_ty + parent_ty,
            parent_rotated or local_rotated,
        )

    clip_contexts = [{
        "id": 0, "parent_id": 0, "character_id": 0, "depth": 0,
        "frame_count": len(root_timeline),
    }]
    context_ids = {(): 0}
    nested_action_scripts = []
    active_contexts = []
    active_clip_data = []
    rectangle_contexts = []
    initialized_contexts = set()
    init_action_scripts_preserved = 0
    occupied_character_ids = set(bitmap_assets) | set(shapes) | set(sprites) | set(buttons)
    next_clipped_bitmap_id = max(occupied_character_ids, default=0) + 1
    color_matrix_bitmap_cache = {}
    group_filter_cache = {}
    next_temp_group_id = -1

    def color_matrix_rgba(color: int, matrix: tuple[float, ...]) -> int:
        channels = color.to_bytes(4, "big")
        result = []
        for row in range(4):
            value = sum(channels[col] * matrix[row * 5 + col] for col in range(4))
            value += matrix[row * 5 + 4]
            result.append(max(0, min(255, round(value))))
        return int.from_bytes(bytes(result), "big")

    def color_matrix_bitmap(bitmap_id: int, matrix: tuple[float, ...]) -> int:
        nonlocal next_clipped_bitmap_id
        key = (bitmap_id, matrix)
        if key in color_matrix_bitmap_cache:
            return color_matrix_bitmap_cache[key]
        asset = bitmap_assets.get(bitmap_id)
        if asset is None:
            approximations["ColorMatrixFilterMissingBitmap"] += 1
            return bitmap_id
        try:
            from PIL import Image
            with Image.open(io.BytesIO(asset["data"])) as source:
                image = source.convert("RGBA")
                transformed = []
                pixel_iter = image.get_flattened_data() if hasattr(image, "get_flattened_data") else image.getdata()
                for red, green, blue, alpha in pixel_iter:
                    channels = (red, green, blue, alpha)
                    output_pixel = []
                    for row in range(4):
                        value = sum(channels[col] * matrix[row * 5 + col] for col in range(4))
                        value += matrix[row * 5 + 4]
                        output_pixel.append(max(0, min(255, round(value))))
                    transformed.append(tuple(output_pixel))
                image.putdata(transformed)
                data = encode_rgba_png(image.width, image.height, image.tobytes())
                width, height = image.width, image.height
        except Exception:
            approximations["ColorMatrixFilterFailed"] += 1
            return bitmap_id
        while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
            next_clipped_bitmap_id += 1
        if next_clipped_bitmap_id > 0xFFFF:
            approximations["ColorMatrixFilterIdLimit"] += 1
            return bitmap_id
        filtered_id = next_clipped_bitmap_id
        occupied_character_ids.add(filtered_id)
        next_clipped_bitmap_id += 1
        filtered_asset = dict(asset)
        filtered_asset.update({
            "character_id": filtered_id, "width": width, "height": height,
            "image_width": width, "image_height": height,
            "extension": "png", "data": data,
        })
        bitmap_assets[filtered_id] = filtered_asset
        color_matrix_bitmap_cache[key] = filtered_id
        return filtered_id

    blur_bitmap_cache = {}
    convolution_bitmap_cache = {}

    def blur_output_item(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        item_index: int,
        blur_x: float,
        blur_y: float,
    ) -> None:
        nonlocal next_clipped_bitmap_id
        depth, x, y, width, height, color, bitmap_id, _bitmap_format = output[item_index]
        radius_x = max(0.0, min(64.0, blur_x / 2.0))
        radius_y = max(0.0, min(64.0, blur_y / 2.0))
        pad_x, pad_y = math.ceil(radius_x * 2), math.ceil(radius_y * 2)
        if radius_x == 0.0 and radius_y == 0.0:
            return
        key = (bitmap_id, color, width, height, radius_x, radius_y)
        cached_id = blur_bitmap_cache.get(key)
        if cached_id is not None:
            output[item_index] = (
                depth, x - pad_x, y - pad_y, width + pad_x * 2,
                height + pad_y * 2, color, cached_id, 1,
            )
            return
        try:
            from PIL import Image, ImageFilter
            if bitmap_id:
                source_asset = bitmap_assets.get(bitmap_id)
                if source_asset is None:
                    approximations["BlurFilterMissingBitmap"] += 1
                    return
                with Image.open(io.BytesIO(source_asset["data"])) as source:
                    layer = source.convert("RGBA").resize((width, height), Image.Resampling.BILINEAR)
            else:
                red, green, blue, _alpha = color.to_bytes(4, "big")
                layer = Image.new("RGBA", (width, height), (red, green, blue, 255))
            canvas = Image.new("RGBA", (width + pad_x * 2, height + pad_y * 2), (0, 0, 0, 0))
            canvas.alpha_composite(layer, (pad_x, pad_y))
            canvas = canvas.filter(ImageFilter.GaussianBlur((radius_x, radius_y)))
            data = encode_rgba_png(canvas.width, canvas.height, canvas.tobytes())
        except Exception:
            approximations["BlurFilterFailed"] += 1
            return
        while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
            next_clipped_bitmap_id += 1
        if next_clipped_bitmap_id > 0xFFFF:
            approximations["BlurFilterIdLimit"] += 1
            return
        filtered_id = next_clipped_bitmap_id
        occupied_character_ids.add(filtered_id)
        next_clipped_bitmap_id += 1
        bitmap_assets[filtered_id] = {
            "character_id": filtered_id,
            "width": canvas.width,
            "height": canvas.height,
            "image_width": canvas.width,
            "image_height": canvas.height,
            "extension": "png",
            "data": data,
            "asset_type": "bitmap",
        }
        blur_bitmap_cache[key] = filtered_id
        output[item_index] = (
            depth, x - pad_x, y - pad_y, canvas.width, canvas.height,
            color if bitmap_id else (0xFFFFFF00 | (color & 0xFF)), filtered_id, 1,
        )

    def glow_output_item(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        item_index: int,
        values: tuple[float, ...],
    ) -> None:
        nonlocal next_clipped_bitmap_id
        depth, x, y, width, height, color, bitmap_id, _bitmap_format = output[item_index]
        red, green, blue, glow_alpha, blur_x, blur_y, strength, flags = values
        radius_x = max(0.0, min(64.0, blur_x / 2.0))
        radius_y = max(0.0, min(64.0, blur_y / 2.0))
        pad_x, pad_y = math.ceil(radius_x * 2), math.ceil(radius_y * 2)
        key = ("glow", bitmap_id, color, width, height, values)
        cached_id = blur_bitmap_cache.get(key)
        if cached_id is not None:
            output[item_index] = (
                depth, x - pad_x, y - pad_y, width + pad_x * 2,
                height + pad_y * 2, color, cached_id, 1,
            )
            return
        try:
            from PIL import Image, ImageFilter
            if bitmap_id:
                source_asset = bitmap_assets.get(bitmap_id)
                if source_asset is None:
                    approximations["GlowFilterMissingBitmap"] += 1
                    return
                with Image.open(io.BytesIO(source_asset["data"])) as source:
                    layer = source.convert("RGBA").resize((width, height), Image.Resampling.BILINEAR)
            else:
                source_rgba = color.to_bytes(4, "big")
                layer = Image.new("RGBA", (width, height), (*source_rgba[:3], 255))
            canvas = Image.new("RGBA", (width + pad_x * 2, height + pad_y * 2), (0, 0, 0, 0))
            canvas.alpha_composite(layer, (pad_x, pad_y))
            alpha_mask = Image.new("L", canvas.size, 0)
            alpha_mask.paste(layer.getchannel("A"), (pad_x, pad_y))
            alpha_mask = alpha_mask.filter(ImageFilter.GaussianBlur((radius_x, radius_y)))
            if int(flags) & 0x80:
                inner_mask = Image.new("L", canvas.size, 0)
                inner_mask.paste(layer.getchannel("A"), (pad_x, pad_y))
                alpha_mask = Image.eval(alpha_mask, lambda value: max(0, 255 - value))
                alpha_mask = Image.frombytes("L", canvas.size, bytes(
                    min(a, b) for a, b in zip(alpha_mask.tobytes(), inner_mask.tobytes())
                ))
            factor = max(0.0, min(16.0, strength)) * max(0.0, min(255.0, glow_alpha)) / 255.0
            alpha_mask = alpha_mask.point(lambda value: max(0, min(255, round(value * factor))))
            glow = Image.new("RGBA", canvas.size, (
                max(0, min(255, round(red))), max(0, min(255, round(green))),
                max(0, min(255, round(blue))), 0,
            ))
            glow.putalpha(alpha_mask)
            if not (int(flags) & 0x40):
                glow.alpha_composite(canvas)
            data = encode_rgba_png(glow.width, glow.height, glow.tobytes())
        except Exception:
            approximations["GlowFilterFailed"] += 1
            return
        while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
            next_clipped_bitmap_id += 1
        if next_clipped_bitmap_id > 0xFFFF:
            approximations["GlowFilterIdLimit"] += 1
            return
        filtered_id = next_clipped_bitmap_id
        occupied_character_ids.add(filtered_id)
        next_clipped_bitmap_id += 1
        bitmap_assets[filtered_id] = {
            "character_id": filtered_id, "width": glow.width, "height": glow.height,
            "image_width": glow.width, "image_height": glow.height,
            "extension": "png", "data": data, "asset_type": "bitmap",
        }
        blur_bitmap_cache[key] = filtered_id
        output[item_index] = (
            depth, x - pad_x, y - pad_y, glow.width, glow.height,
            color if bitmap_id else (0xFFFFFF00 | (color & 0xFF)), filtered_id, 1,
        )

    def drop_shadow_output_item(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        item_index: int,
        values: tuple[float, ...],
    ) -> None:
        nonlocal next_clipped_bitmap_id
        depth, x, y, width, height, color, bitmap_id, _bitmap_format = output[item_index]
        red, green, blue, shadow_alpha, blur_x, blur_y, angle, distance, strength, flags = values
        radius_x = max(0.0, min(64.0, blur_x / 2.0))
        radius_y = max(0.0, min(64.0, blur_y / 2.0))
        dx = max(-128.0, min(128.0, math.cos(angle) * distance))
        dy = max(-128.0, min(128.0, math.sin(angle) * distance))
        pad_x = math.ceil(radius_x * 2 + abs(dx))
        pad_y = math.ceil(radius_y * 2 + abs(dy))
        key = ("shadow", bitmap_id, color, width, height, values)
        cached_id = blur_bitmap_cache.get(key)
        if cached_id is not None:
            output[item_index] = (
                depth, x - pad_x, y - pad_y, width + pad_x * 2,
                height + pad_y * 2, color, cached_id, 1,
            )
            return
        try:
            from PIL import Image, ImageFilter
            if bitmap_id:
                source_asset = bitmap_assets.get(bitmap_id)
                if source_asset is None:
                    approximations["DropShadowFilterMissingBitmap"] += 1
                    return
                with Image.open(io.BytesIO(source_asset["data"])) as source:
                    layer = source.convert("RGBA").resize((width, height), Image.Resampling.BILINEAR)
            else:
                source_rgba = color.to_bytes(4, "big")
                layer = Image.new("RGBA", (width, height), (*source_rgba[:3], 255))
            canvas = Image.new("RGBA", (width + pad_x * 2, height + pad_y * 2), (0, 0, 0, 0))
            canvas.alpha_composite(layer, (pad_x, pad_y))
            shadow_mask = Image.new("L", canvas.size, 0)
            shadow_mask.paste(layer.getchannel("A"), (pad_x, pad_y))
            shadow_mask = shadow_mask.filter(ImageFilter.GaussianBlur((radius_x, radius_y)))
            shadow_mask = shadow_mask.transform(
                canvas.size, Image.Transform.AFFINE,
                (1, 0, -dx, 0, 1, -dy), resample=Image.Resampling.BICUBIC,
            )
            if int(flags) & 0x80:
                source_mask = Image.new("L", canvas.size, 0)
                source_mask.paste(layer.getchannel("A"), (pad_x, pad_y))
                shadow_mask = Image.frombytes("L", canvas.size, bytes(
                    (src * (255 - shadow)) // 255
                    for src, shadow in zip(source_mask.tobytes(), shadow_mask.tobytes())
                ))
            factor = max(0.0, min(16.0, strength)) * max(0.0, min(255.0, shadow_alpha)) / 255.0
            shadow_mask = shadow_mask.point(lambda value: max(0, min(255, round(value * factor))))
            shadow = Image.new("RGBA", canvas.size, (
                max(0, min(255, round(red))), max(0, min(255, round(green))),
                max(0, min(255, round(blue))), 0,
            ))
            shadow.putalpha(shadow_mask)
            if not (int(flags) & 0x40):
                shadow.alpha_composite(canvas)
            data = encode_rgba_png(shadow.width, shadow.height, shadow.tobytes())
        except Exception:
            approximations["DropShadowFilterFailed"] += 1
            return
        while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
            next_clipped_bitmap_id += 1
        if next_clipped_bitmap_id > 0xFFFF:
            approximations["DropShadowFilterIdLimit"] += 1
            return
        filtered_id = next_clipped_bitmap_id
        occupied_character_ids.add(filtered_id)
        next_clipped_bitmap_id += 1
        bitmap_assets[filtered_id] = {
            "character_id": filtered_id, "width": shadow.width, "height": shadow.height,
            "image_width": shadow.width, "image_height": shadow.height,
            "extension": "png", "data": data, "asset_type": "bitmap",
        }
        blur_bitmap_cache[key] = filtered_id
        output[item_index] = (
            depth, x - pad_x, y - pad_y, shadow.width, shadow.height,
            color if bitmap_id else (0xFFFFFF00 | (color & 0xFF)), filtered_id, 1,
        )

    def bevel_output_item(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        item_index: int,
        values: tuple[float, ...],
    ) -> None:
        nonlocal next_clipped_bitmap_id
        depth, x, y, width, height, color, bitmap_id, _bitmap_format = output[item_index]
        shadow_color, highlight_color, blur_x, blur_y, angle, distance, strength, flags = values
        radius_x = max(0.0, min(64.0, blur_x / 2.0))
        radius_y = max(0.0, min(64.0, blur_y / 2.0))
        dx = max(-128.0, min(128.0, math.cos(angle) * distance))
        dy = max(-128.0, min(128.0, math.sin(angle) * distance))
        pad_x = math.ceil(radius_x * 2 + abs(dx))
        pad_y = math.ceil(radius_y * 2 + abs(dy))
        key = ("bevel", bitmap_id, color, width, height, values)
        cached_id = blur_bitmap_cache.get(key)
        if cached_id is not None:
            output[item_index] = (
                depth, x - pad_x, y - pad_y, width + pad_x * 2,
                height + pad_y * 2, color, cached_id, 1,
            )
            return
        try:
            from PIL import Image, ImageFilter
            if bitmap_id:
                source_asset = bitmap_assets.get(bitmap_id)
                if source_asset is None:
                    approximations["BevelFilterMissingBitmap"] += 1
                    return
                with Image.open(io.BytesIO(source_asset["data"])) as source:
                    source_layer = source.convert("RGBA").resize((width, height), Image.Resampling.BILINEAR)
            else:
                source_layer = Image.new("RGBA", (width, height), tuple(color.to_bytes(4, "big")))
            canvas_size = (width + pad_x * 2, height + pad_y * 2)
            source_canvas = Image.new("RGBA", canvas_size, (0, 0, 0, 0))
            source_canvas.alpha_composite(source_layer, (pad_x, pad_y))
            source_alpha = source_canvas.getchannel("A")
            blurred = source_alpha.filter(ImageFilter.GaussianBlur((radius_x, radius_y)))
            shifted_shadow = blurred.transform(
                canvas_size, Image.Transform.AFFINE,
                (1, 0, -dx, 0, 1, -dy), resample=Image.Resampling.BICUBIC,
            )
            shifted_highlight = blurred.transform(
                canvas_size, Image.Transform.AFFINE,
                (1, 0, dx, 0, 1, dy), resample=Image.Resampling.BICUBIC,
            )
            inner = bool(int(flags) & 0x80)
            knockout = bool(int(flags) & 0x40)
            on_top = bool(int(flags) & 0x10)
            def effect_alpha(mask):
                outside_or_inside = Image.frombytes("L", canvas_size, bytes(
                    (src * edge) // 255
                    for src, edge in zip(
                        mask.tobytes(),
                        source_alpha.tobytes() if inner else
                        bytes(255 - value for value in source_alpha.tobytes()),
                    )
                ))
                return outside_or_inside.point(lambda value: max(0, min(
                    255, round(value * max(0.0, min(16.0, strength)))
                )))
            shadow_alpha = effect_alpha(shifted_shadow)
            highlight_alpha = effect_alpha(shifted_highlight)
            shadow_layer = Image.new("RGBA", canvas_size, tuple(int(v) for v in shadow_color[:3]) + (0,))
            highlight_layer = Image.new("RGBA", canvas_size, tuple(int(v) for v in highlight_color[:3]) + (0,))
            shadow_layer.putalpha(shadow_alpha.point(lambda value: value * int(shadow_color[3]) // 255))
            highlight_layer.putalpha(highlight_alpha.point(lambda value: value * int(highlight_color[3]) // 255))
            bevel = Image.new("RGBA", canvas_size, (0, 0, 0, 0))
            bevel.alpha_composite(shadow_layer)
            bevel.alpha_composite(highlight_layer)
            if knockout:
                result = bevel
            elif on_top:
                result = source_canvas
                result.alpha_composite(bevel)
            else:
                result = bevel
                result.alpha_composite(source_canvas)
            data = encode_rgba_png(result.width, result.height, result.tobytes())
        except Exception:
            approximations["BevelFilterFailed"] += 1
            return
        while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
            next_clipped_bitmap_id += 1
        if next_clipped_bitmap_id > 0xFFFF:
            approximations["BevelFilterIdLimit"] += 1
            return
        filtered_id = next_clipped_bitmap_id
        occupied_character_ids.add(filtered_id)
        next_clipped_bitmap_id += 1
        bitmap_assets[filtered_id] = {
            "character_id": filtered_id, "width": width + pad_x * 2,
            "height": height + pad_y * 2, "image_width": width + pad_x * 2,
            "image_height": height + pad_y * 2, "extension": "png",
            "data": data, "asset_type": "bitmap",
        }
        blur_bitmap_cache[key] = filtered_id
        output[item_index] = (
            depth, x - pad_x, y - pad_y, width + pad_x * 2, height + pad_y * 2,
            color if bitmap_id else 0xFFFFFFFF, filtered_id, 1,
        )
        approximations["BevelFilterApplied"] += 1

    def gradient_filter_output_item(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        item_index: int,
        values: tuple,
        bevel: bool,
    ) -> None:
        nonlocal next_clipped_bitmap_id
        depth, x, y, width, height, color, bitmap_id, _bitmap_format = output[item_index]
        colors, ratios, blur_x, blur_y, angle, distance, strength, flags = values
        if not colors or len(colors) != len(ratios):
            approximations["GradientFilterInvalidStops"] += 1
            return
        radius_x = max(0.0, min(64.0, blur_x / 2.0))
        radius_y = max(0.0, min(64.0, blur_y / 2.0))
        dx = max(-128.0, min(128.0, math.cos(angle) * distance))
        dy = max(-128.0, min(128.0, math.sin(angle) * distance))
        pad_x = math.ceil(radius_x * 2 + abs(dx))
        pad_y = math.ceil(radius_y * 2 + abs(dy))
        key = ("gradient-bevel" if bevel else "gradient-glow", bitmap_id, color,
               width, height, values)
        cached_id = blur_bitmap_cache.get(key)
        if cached_id is not None:
            output[item_index] = (
                depth, x - pad_x, y - pad_y, width + pad_x * 2,
                height + pad_y * 2, color, cached_id, 1,
            )
            return
        try:
            from PIL import Image, ImageFilter
            if bitmap_id:
                source_asset = bitmap_assets.get(bitmap_id)
                if source_asset is None:
                    approximations["GradientFilterMissingBitmap"] += 1
                    return
                with Image.open(io.BytesIO(source_asset["data"])) as source:
                    source_layer = source.convert("RGBA").resize((width, height), Image.Resampling.BILINEAR)
            else:
                source_layer = Image.new("RGBA", (width, height), tuple(color.to_bytes(4, "big")))
            canvas_size = (width + pad_x * 2, height + pad_y * 2)
            source_canvas = Image.new("RGBA", canvas_size, (0, 0, 0, 0))
            source_canvas.alpha_composite(source_layer, (pad_x, pad_y))
            source_alpha = source_canvas.getchannel("A")
            blurred = source_alpha.filter(ImageFilter.GaussianBlur((radius_x, radius_y)))
            offsets = [(dx, dy), (-dx, -dy)] if bevel else [(dx, dy)]
            inner = bool(int(flags) & 0x80)
            knockout = bool(int(flags) & 0x40)
            on_top = bool(int(flags) & 0x10)
            sorted_stops = sorted(zip(ratios, colors), key=lambda stop: stop[0])
            effect_layers = []
            for offset_x, offset_y in offsets:
                shifted = blurred.transform(
                    canvas_size, Image.Transform.AFFINE,
                    (1, 0, -offset_x, 0, 1, -offset_y),
                    resample=Image.Resampling.BICUBIC,
                )
                edge_bytes = source_alpha.tobytes() if inner else bytes(
                    255 - value for value in source_alpha.tobytes()
                )
                strength_mask = bytes(
                    max(0, min(255, round(value * edge / 255 * max(0.0, min(16.0, strength)))))
                    for value, edge in zip(shifted.tobytes(), edge_bytes)
                )
                layer_pixels = bytearray(canvas_size[0] * canvas_size[1] * 4)
                for pixel_index, mask_value in enumerate(strength_mask):
                    if mask_value == 0:
                        continue
                    ratio = mask_value
                    before_ratio, before_color = sorted_stops[0]
                    after_ratio, after_color = sorted_stops[-1]
                    for stop_index in range(1, len(sorted_stops)):
                        if ratio <= sorted_stops[stop_index][0]:
                            before_ratio, before_color = sorted_stops[stop_index - 1]
                            after_ratio, after_color = sorted_stops[stop_index]
                            break
                    t = 0.0 if after_ratio == before_ratio else (
                        (ratio - before_ratio) / (after_ratio - before_ratio)
                    )
                    base = pixel_index * 4
                    for channel in range(3):
                        layer_pixels[base + channel] = round(
                            before_color[channel] +
                            (after_color[channel] - before_color[channel]) * t
                        )
                    layer_pixels[base + 3] = round(
                        (before_color[3] + (after_color[3] - before_color[3]) * t)
                        * mask_value / 255
                    )
                effect = Image.frombytes("RGBA", canvas_size, bytes(layer_pixels))
                effect_layers.append(effect)
            effect_canvas = Image.new("RGBA", canvas_size, (0, 0, 0, 0))
            for effect in effect_layers:
                effect_canvas.alpha_composite(effect)
            if knockout:
                result = effect_canvas
            elif on_top:
                result = source_canvas
                result.alpha_composite(effect_canvas)
            else:
                result = effect_canvas
                result.alpha_composite(source_canvas)
            data = encode_rgba_png(result.width, result.height, result.tobytes())
        except Exception:
            approximations["GradientFilterFailed"] += 1
            return
        while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
            next_clipped_bitmap_id += 1
        if next_clipped_bitmap_id > 0xFFFF:
            approximations["GradientFilterIdLimit"] += 1
            return
        filtered_id = next_clipped_bitmap_id
        occupied_character_ids.add(filtered_id)
        next_clipped_bitmap_id += 1
        bitmap_assets[filtered_id] = {
            "character_id": filtered_id, "width": result.width,
            "height": result.height, "image_width": result.width,
            "image_height": result.height, "extension": "png",
            "data": data, "asset_type": "bitmap",
        }
        blur_bitmap_cache[key] = filtered_id
        output[item_index] = (
            depth, x - pad_x, y - pad_y, result.width, result.height,
            color if bitmap_id else 0xFFFFFFFF, filtered_id, 1,
        )
        approximations["GradientBevelFilterApplied" if bevel else "GradientGlowFilterApplied"] += 1

    def convolution_output_item(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        item_index: int,
        values: tuple,
    ) -> None:
        nonlocal next_clipped_bitmap_id
        depth, x, y, width, height, color, bitmap_id, _bitmap_format = output[item_index]
        matrix_x, matrix_y, divisor, bias, kernel, default_color, flags = values
        if width < 1 or height < 1 or width * height > MAX_BITMAP_PIXELS:
            approximations["ConvolutionFilterBitmapLimit"] += 1
            return
        if matrix_x < 1 or matrix_y < 1 or matrix_x * matrix_y > 225:
            approximations["ConvolutionFilterMatrixLimit"] += 1
            return
        divisor = divisor if abs(divisor) > 1e-12 else 1.0
        key = (bitmap_id, color, width, height, values)
        cached_id = convolution_bitmap_cache.get(key)
        if cached_id is not None:
            output[item_index] = (depth, x, y, width, height, color, cached_id, 1)
            return
        try:
            from PIL import Image
            if bitmap_id:
                source_asset = bitmap_assets.get(bitmap_id)
                if source_asset is None:
                    approximations["ConvolutionFilterMissingBitmap"] += 1
                    return
                with Image.open(io.BytesIO(source_asset["data"])) as source:
                    image = source.convert("RGBA").resize((width, height), Image.Resampling.BILINEAR)
            else:
                rgba = color.to_bytes(4, "big")
                image = Image.new("RGBA", (width, height), tuple(rgba))
            src = image.load()
            result = Image.new("RGBA", image.size)
            dst = result.load()
            cx, cy = matrix_x // 2, matrix_y // 2
            clamp_edges = bool(flags & 0x02)
            preserve_alpha = bool(flags & 0x01)
            for py in range(height):
                for px in range(width):
                    sums = [0.0, 0.0, 0.0, 0.0]
                    for ky in range(matrix_y):
                        sy = py + ky - cy
                        for kx in range(matrix_x):
                            sx = px + kx - cx
                            if clamp_edges:
                                sx = max(0, min(width - 1, sx))
                                sy = max(0, min(height - 1, sy))
                                sample = src[sx, sy]
                            elif 0 <= sx < width and 0 <= sy < height:
                                sample = src[sx, sy]
                            else:
                                sample = default_color
                            weight = kernel[ky * matrix_x + kx]
                            for channel in range(4):
                                sums[channel] += sample[channel] * weight
                    pixel = [max(0, min(255, round(value / divisor + bias))) for value in sums]
                    if preserve_alpha:
                        pixel[3] = src[px, py][3]
                    dst[px, py] = tuple(pixel)
            while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
                next_clipped_bitmap_id += 1
            if next_clipped_bitmap_id > 0xFFFF:
                approximations["ConvolutionFilterIdLimit"] += 1
                return
            filtered_id = next_clipped_bitmap_id
            occupied_character_ids.add(filtered_id)
            next_clipped_bitmap_id += 1
            bitmap_assets[filtered_id] = {
                "character_id": filtered_id, "width": width, "height": height,
                "image_width": width, "image_height": height,
                "extension": "png", "data": encode_rgba_png(width, height, result.tobytes()),
                "asset_type": "bitmap",
            }
            convolution_bitmap_cache[key] = filtered_id
            output[item_index] = (
                depth, x, y, width, height, color if bitmap_id else 0xFFFFFFFF, filtered_id, 1,
            )
            approximations["ConvolutionFilterApplied"] += 1
        except Exception:
            approximations["ConvolutionFilterFailed"] += 1

    def apply_placement_filters(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        start: int,
        filters: list[tuple[int, tuple[float, ...]]],
        scale: tuple[float, float] = (1.0, 1.0),
    ) -> None:
        for filter_id, matrix in filters:
            if filter_id in (0, 1, 2, 3, 4, 7):
                sx, sy = abs(scale[0]), abs(scale[1])
                values = list(matrix)
                if filter_id == 0:
                    values[4] *= sx
                    values[5] *= sy
                    dx = math.cos(values[6]) * values[7] * sx
                    dy = math.sin(values[6]) * values[7] * sy
                    values[7] = math.hypot(dx, dy)
                    values[6] = math.atan2(dy, dx) if values[7] else 0.0
                elif filter_id == 1:
                    values[0] *= sx
                    values[1] *= sy
                elif filter_id == 2:
                    values[4] *= sx
                    values[5] *= sy
                elif filter_id == 3:
                    values[2] *= sx
                    values[3] *= sy
                    dx = math.cos(values[4]) * values[5] * sx
                    dy = math.sin(values[4]) * values[5] * sy
                    values[5] = math.hypot(dx, dy)
                    values[4] = math.atan2(dy, dx) if values[5] else 0.0
                else:
                    values[2] *= sx
                    values[3] *= sy
                    dx = math.cos(values[4]) * values[5] * sx
                    dy = math.sin(values[4]) * values[5] * sy
                    values[5] = math.hypot(dx, dy)
                    values[4] = math.atan2(dy, dx) if values[5] else 0.0
                matrix = tuple(values)
            if filter_id == 0:
                for item_index in range(start, len(output)):
                    drop_shadow_output_item(output, item_index, matrix)
                continue
            if filter_id == 1:
                blur_x, blur_y = matrix
                for item_index in range(start, len(output)):
                    blur_output_item(output, item_index, blur_x, blur_y)
                continue
            if filter_id == 2:
                for item_index in range(start, len(output)):
                    glow_output_item(output, item_index, matrix)
                continue
            if filter_id == 3:
                for item_index in range(start, len(output)):
                    bevel_output_item(output, item_index, matrix)
                continue
            if filter_id in (4, 7):
                for item_index in range(start, len(output)):
                    gradient_filter_output_item(output, item_index, matrix, filter_id == 7)
                continue
            if filter_id == 5:
                for item_index in range(start, len(output)):
                    convolution_output_item(output, item_index, matrix)
                continue
            if filter_id != 6:
                unsupported[f"PlaceObject3Filter{filter_id}"] += 1
                continue
            for item_index in range(start, len(output)):
                depth, x, y, width, height, color, bitmap_id, bitmap_format = output[item_index]
                if bitmap_id:
                    bitmap_id = color_matrix_bitmap(bitmap_id, matrix)
                    bitmap_format = 1
                else:
                    color = color_matrix_rgba(color, matrix)
                output[item_index] = (depth, x, y, width, height, color, bitmap_id, bitmap_format)

    def clip_bitmap_asset(bitmap_id: int, rect: tuple[float, float, float, float]) -> int:
        nonlocal next_clipped_bitmap_id
        asset = bitmap_assets.get(bitmap_id)
        if asset is None:
            return bitmap_id
        try:
            from PIL import Image
            with Image.open(io.BytesIO(asset["data"])) as source:
                image = source.convert("RGBA")
                left, top, right, bottom = rect
                source_left = max(0, min(image.width - 1, math.floor(left * image.width)))
                source_top = max(0, min(image.height - 1, math.floor(top * image.height)))
                source_right = max(source_left + 1, min(image.width, math.ceil(right * image.width)))
                source_bottom = max(source_top + 1, min(image.height, math.ceil(bottom * image.height)))
                cropped = image.crop((source_left, source_top, source_right, source_bottom))
                data = encode_rgba_png(cropped.width, cropped.height, cropped.tobytes())
        except Exception as exc:
            approximations["ClipDepthBitmapCropFailed"] += 1
            return bitmap_id
        while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
            next_clipped_bitmap_id += 1
        if next_clipped_bitmap_id > 0xFFFF:
            approximations["ClipDepthBitmapIdLimit"] += 1
            return bitmap_id
        clipped_id = next_clipped_bitmap_id
        occupied_character_ids.add(clipped_id)
        next_clipped_bitmap_id += 1
        cloned = dict(asset)
        cloned.update({
            "character_id": clipped_id,
            "width": cropped.width,
            "height": cropped.height,
            "image_width": cropped.width,
            "image_height": cropped.height,
            "extension": "png",
            "data": data,
        })
        bitmap_assets[clipped_id] = cloned
        return clipped_id

    def clip_output_items(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        start: int,
        clip_rect: tuple[int, int, int, int],
    ) -> None:
        clip_left, clip_top, clip_right, clip_bottom = clip_rect
        for item_index in range(start, len(output)):
            depth, x, y, width, height, color, bitmap_id, bitmap_format = output[item_index]
            left, top = max(x, clip_left), max(y, clip_top)
            right, bottom = min(x + width, clip_right), min(y + height, clip_bottom)
            if right <= left or bottom <= top:
                output[item_index] = (depth, x, y, width, height, color & 0xFFFFFF00,
                                      bitmap_id, bitmap_format)
                continue
            if bitmap_id:
                fractions = ((left - x) / width, (top - y) / height,
                             (right - x) / width, (bottom - y) / height)
                bitmap_id = clip_bitmap_asset(bitmap_id, fractions)
                bitmap_format = 1
            output[item_index] = (depth, left, top, right - left, bottom - top,
                                  color, bitmap_id, bitmap_format)

    def apply_shape_mask(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        start: int,
        mask_character: int,
        mask_rect: tuple[float, float, float, float],
    ) -> None:
        """Apply a rasterized ClipDepth silhouette to flattened item alpha."""
        nonlocal next_clipped_bitmap_id
        mask_asset = bitmap_assets.get(mask_character)
        if mask_asset is None:
            return
        try:
            from PIL import Image, ImageChops
            with Image.open(io.BytesIO(mask_asset["data"])) as source:
                mask_alpha = source.convert("RGBA").getchannel("A")
            mask_left, mask_top, mask_right, mask_bottom = mask_rect
            mask_width, mask_height = mask_right - mask_left, mask_bottom - mask_top
            if mask_width <= 0 or mask_height <= 0:
                return
            for item_index in range(start, len(output)):
                depth, x, y, width, height, color, bitmap_id, _bitmap_format = output[item_index]
                if width <= 0 or height <= 0:
                    continue
                asset = bitmap_assets.get(bitmap_id) if bitmap_id else None
                if asset:
                    with Image.open(io.BytesIO(asset["data"])) as source:
                        target = source.convert("RGBA")
                else:
                    target = Image.new(
                        "RGBA", (max(1, min(MAX_TEXTURE_DIMENSION, width)),
                                 max(1, min(MAX_TEXTURE_DIMENSION, height))),
                        (255, 255, 255, 255),
                    )
                target_w, target_h = target.size
                sx = (width / target_w) * mask_alpha.width / mask_width
                sy = (height / target_h) * mask_alpha.height / mask_height
                ox = (x - mask_left) * mask_alpha.width / mask_width - sx * 0.5
                oy = (y - mask_top) * mask_alpha.height / mask_height - sy * 0.5
                sampled_mask = mask_alpha.transform(
                    (target_w, target_h), Image.Transform.AFFINE,
                    (sx, 0, ox, 0, sy, oy), resample=Image.Resampling.BILINEAR,
                )
                target.putalpha(ImageChops.multiply(target.getchannel("A"), sampled_mask))
                while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
                    next_clipped_bitmap_id += 1
                if next_clipped_bitmap_id > 0xFFFF:
                    approximations["ClipDepthBitmapIdLimit"] += 1
                    continue
                clipped_id = next_clipped_bitmap_id
                occupied_character_ids.add(clipped_id)
                next_clipped_bitmap_id += 1
                bitmap_assets[clipped_id] = {
                    "character_id": clipped_id, "width": target_w, "height": target_h,
                    "image_width": target_w, "image_height": target_h,
                    "extension": "png", "data": encode_rgba_png(target_w, target_h, target.tobytes()),
                    "asset_type": "bitmap",
                }
                output[item_index] = (depth, x, y, width, height, color, clipped_id, 1)
                approximations["ClipDepthSilhouetteApplied"] += 1
        except Exception:
            approximations["ClipDepthSilhouetteFailed"] += 1

    scale9_bitmap_cache = {}

    def apply_scale9(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        item_index: int,
        grid_character_id: int,
        graphic_character_id: int,
        scale_x: float,
        scale_y: float,
        source_bounds_override: tuple[int, int, int, int] | None = None,
    ) -> None:
        """Nine-slice a single bitmap-backed child of a DefineScalingGrid sprite."""
        nonlocal next_clipped_bitmap_id
        grid = scale9_grids.get(grid_character_id)
        if grid is None:
            return
        depth, x, y, width, height, color, bitmap_id, _bitmap_format = output[item_index]
        asset = bitmap_assets.get(bitmap_id) if bitmap_id else None
        if asset is None:
            return
        cache_key = (bitmap_id, width, height, grid, source_bounds_override,
                     round(abs(scale_x), 5), round(abs(scale_y), 5))
        cached_id = scale9_bitmap_cache.get(cache_key)
        if cached_id is not None:
            output[item_index] = (depth, x, y, width, height, color, cached_id, 1)
            return
        try:
            from PIL import Image
            with Image.open(io.BytesIO(asset["data"])) as source:
                source_image = source.convert("RGBA")
            source_width, source_height = source_image.size
            source_bounds = source_bounds_override or shapes.get(graphic_character_id, (
                (0, source_width * 20, 0, source_height * 20),
            ))[0]
            bx0, bx1, by0, by1 = source_bounds
            gx0, gx1, gy0, gy1 = grid
            if bx1 <= bx0 or by1 <= by0:
                return
            src_x1 = max(0, min(source_width, round((gx0 - bx0) * source_width / (bx1 - bx0))))
            src_x2 = max(src_x1, min(source_width, round((gx1 - bx0) * source_width / (bx1 - bx0))))
            src_y1 = max(0, min(source_height, round((gy0 - by0) * source_height / (by1 - by0))))
            src_y2 = max(src_y1, min(source_height, round((gy1 - by0) * source_height / (by1 - by0))))
            if src_x1 == 0 or src_x2 == source_width or src_y1 == 0 or src_y2 == source_height:
                return
            target_width = max(1, min(MAX_TEXTURE_DIMENSION, width))
            target_height = max(1, min(MAX_TEXTURE_DIMENSION, height))
            tex_scale_x, tex_scale_y = target_width / width, target_height / height
            dst_x1 = round((gx0 - bx0) * abs(scale_x) / 20 * tex_scale_x)
            dst_x2 = target_width - round((bx1 - gx1) * abs(scale_x) / 20 * tex_scale_x)
            dst_y1 = round((gy0 - by0) * abs(scale_y) / 20 * tex_scale_y)
            dst_y2 = target_height - round((by1 - gy1) * abs(scale_y) / 20 * tex_scale_y)
            dst_x1 = max(0, min(target_width, dst_x1))
            dst_x2 = max(dst_x1, min(target_width, dst_x2))
            dst_y1 = max(0, min(target_height, dst_y1))
            dst_y2 = max(dst_y1, min(target_height, dst_y2))
            source_x = (0, src_x1, src_x2, source_width)
            source_y = (0, src_y1, src_y2, source_height)
            target_x = (0, dst_x1, dst_x2, target_width)
            target_y = (0, dst_y1, dst_y2, target_height)
            nine_slice = Image.new("RGBA", (target_width, target_height), (0, 0, 0, 0))
            for row in range(3):
                for column in range(3):
                    src_box = (source_x[column], source_y[row], source_x[column + 1], source_y[row + 1])
                    dst_box = (target_x[column], target_y[row], target_x[column + 1], target_y[row + 1])
                    dw, dh = dst_box[2] - dst_box[0], dst_box[3] - dst_box[1]
                    if src_box[2] <= src_box[0] or src_box[3] <= src_box[1] or dw <= 0 or dh <= 0:
                        continue
                    patch = source_image.crop(src_box).resize((dw, dh), Image.Resampling.BILINEAR)
                    nine_slice.alpha_composite(patch, dst_box[:2])
            while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
                next_clipped_bitmap_id += 1
            if next_clipped_bitmap_id > 0xFFFF:
                approximations["Scale9BitmapIdLimit"] += 1
                return
            scaled_id = next_clipped_bitmap_id
            occupied_character_ids.add(scaled_id)
            next_clipped_bitmap_id += 1
            bitmap_assets[scaled_id] = {
                "character_id": scaled_id, "width": target_width, "height": target_height,
                "image_width": target_width, "image_height": target_height,
                "extension": "png", "data": encode_rgba_png(target_width, target_height, nine_slice.tobytes()),
                "asset_type": "bitmap",
            }
            scale9_bitmap_cache[cache_key] = scaled_id
            output[item_index] = (depth, x, y, width, height, color, scaled_id, 1)
            approximations["Scale9BitmapPlacements"] += 1
        except Exception:
            approximations["Scale9BitmapFailed"] += 1

    def bake_blend_mode(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        contexts: list[int],
        frame_start: int,
        source_start: int,
        blend_mode: int,
        background_color: int,
        context_id: int,
    ) -> bool:
        """Bake a blend mode when all contributing flattened items share one clip context."""
        nonlocal next_clipped_bitmap_id
        if source_start >= len(output) or len(contexts) != len(output):
            return False
        if any(contexts[index] != context_id for index in range(frame_start, len(output))):
            return False
        items = output[frame_start:]
        left = min(item[1] for item in items)
        top = min(item[2] for item in items)
        right = max(item[1] + item[3] for item in items)
        bottom = max(item[2] + item[4] for item in items)
        width, height = right - left, bottom - top
        if width <= 0 or height <= 0 or width * height > MAX_BITMAP_PIXELS:
            approximations["BlendModeBitmapLimit"] += 1
            return False
        try:
            from PIL import Image, ImageChops
            background = Image.new("RGBA", (width, height), tuple(background_color.to_bytes(4, "big")))
            backdrop = Image.new("RGBA", (width, height), (0, 0, 0, 0))
            backdrop.alpha_composite(background)
            sources = []
            for item_index in range(frame_start, len(output)):
                depth, x, y, item_w, item_h, color, bitmap_id, _bitmap_format = output[item_index]
                asset = bitmap_assets.get(bitmap_id) if bitmap_id else None
                if asset:
                    with Image.open(io.BytesIO(asset["data"])) as source:
                        layer = source.convert("RGBA").resize((item_w, item_h), Image.Resampling.BILINEAR)
                    rgba = tuple(color.to_bytes(4, "big"))
                    modulation = Image.new("RGBA", layer.size, rgba)
                    layer = ImageChops.multiply(layer, modulation)
                else:
                    layer = Image.new("RGBA", (item_w, item_h), tuple(color.to_bytes(4, "big")))
                layer_position = (x - left, y - top)
                if item_index < source_start:
                    backdrop.alpha_composite(layer, layer_position)
                else:
                    sources.append((depth, layer, layer_position))
            base = backdrop.load()
            blended = Image.new("RGBA", (width, height), (0, 0, 0, 0))
            for _depth, source_layer, (offset_x, offset_y) in sources:
                source_pixels = source_layer.load()
                for sy in range(source_layer.height):
                    dy = offset_y + sy
                    for sx in range(source_layer.width):
                        dx = offset_x + sx
                        sr, sg, sb, sa8 = source_pixels[sx, sy]
                        if sa8 == 0:
                            continue
                        br, bg, bb, ba8 = base[dx, dy]
                        sa, ba = sa8 / 255.0, ba8 / 255.0
                        oa = sa + ba * (1.0 - sa)
                        if blend_mode == 11:
                            oa = ba * sa
                            rgb = (br, bg, bb)
                        elif blend_mode == 12:
                            oa = ba * (1.0 - sa)
                            rgb = (br, bg, bb)
                        else:
                            src_channels = (sr / 255.0, sg / 255.0, sb / 255.0)
                            base_channels = (br / 255.0, bg / 255.0, bb / 255.0)
                            output_channels = []
                            for cs, cb in zip(src_channels, base_channels):
                                if blend_mode == 3:  # Multiply
                                    blend = cs * cb
                                elif blend_mode == 4:  # Screen
                                    blend = cs + cb - cs * cb
                                elif blend_mode == 5:  # Lighten
                                    blend = max(cs, cb)
                                elif blend_mode == 6:  # Darken
                                    blend = min(cs, cb)
                                elif blend_mode == 7:  # Difference
                                    blend = abs(cb - cs)
                                elif blend_mode == 8:  # Add
                                    blend = min(1.0, cs + cb)
                                elif blend_mode == 9:  # Subtract
                                    blend = max(0.0, cb - cs)
                                elif blend_mode == 10:  # Invert
                                    blend = 1.0 - cb
                                elif blend_mode == 13:  # Overlay
                                    blend = 2 * cb * cs if cb <= 0.5 else 1 - 2 * (1 - cb) * (1 - cs)
                                elif blend_mode == 14:  # Hardlight
                                    blend = 2 * cb * cs if cs <= 0.5 else 1 - 2 * (1 - cb) * (1 - cs)
                                else:
                                    blend = cs
                                premul = (1 - sa) * cb * ba + (1 - ba) * cs * sa + sa * ba * blend
                                output_channels.append(0.0 if oa == 0 else premul / oa)
                            rgb = tuple(max(0, min(255, round(value * 255))) for value in output_channels)
                        alpha = max(0, min(255, round(oa * 255)))
                        if blend_mode in (11, 12):
                            base[dx, dy] = (rgb[0], rgb[1], rgb[2], alpha)
                        else:
                            blended.putpixel((dx, dy), (rgb[0], rgb[1], rgb[2], alpha))
                backdrop = Image.alpha_composite(backdrop, blended)
                base = backdrop.load()
                blended = Image.new("RGBA", (width, height), (0, 0, 0, 0))
            asset_data = encode_rgba_png(width, height, backdrop.tobytes())
        except Exception:
            approximations["BlendModeFailed"] += 1
            return False
        while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
            next_clipped_bitmap_id += 1
        if next_clipped_bitmap_id > 0xFFFF:
            approximations["BlendModeIdLimit"] += 1
            return False
        bitmap_id = next_clipped_bitmap_id
        occupied_character_ids.add(bitmap_id)
        next_clipped_bitmap_id += 1
        bitmap_assets[bitmap_id] = {
            "character_id": bitmap_id, "width": width, "height": height,
            "image_width": width, "image_height": height,
            "extension": "png", "data": asset_data, "asset_type": "bitmap",
        }
        depth = max(item[0] for item in items)
        output[frame_start:] = [(depth, left, top, width, height, 0xFFFFFFFF, bitmap_id, 1)]
        contexts[frame_start:] = [context_id]
        approximations[f"BlendMode{blend_mode}Baked"] += 1
        return True

    def bake_group_filters(
        output: list[tuple[int, int, int, int, int, int, int, int]],
        contexts: list[int],
        start: int,
        context_id: int,
        filters: list[tuple[int, tuple[float, ...]]],
        scale: tuple[float, float],
    ) -> bool:
        """Rasterize a clip's single-context children, then apply its filter chain."""
        nonlocal next_clipped_bitmap_id, next_temp_group_id
        if not filters or start >= len(output) or len(contexts) != len(output):
            return False
        if any(contexts[index] != context_id for index in range(start, len(output))):
            return False
        items = output[start:]
        left = min(item[1] for item in items)
        top = min(item[2] for item in items)
        right = max(item[1] + item[3] for item in items)
        bottom = max(item[2] + item[4] for item in items)
        width, height = right - left, bottom - top
        if width <= 0 or height <= 0 or width * height > MAX_BITMAP_PIXELS:
            approximations["GroupFilterBitmapLimit"] += 1
            return False
        cache_key = (
            tuple((x - left, y - top, iw, ih, col, bid, bfmt)
                  for _d, x, y, iw, ih, col, bid, bfmt in items),
            tuple(filters),
            scale,
        )
        cached = group_filter_cache.get(cache_key)
        if cached is not None:
            offset_x, offset_y, out_w, out_h, out_color, out_id, out_format = cached
            final_depth = max(item[0] for item in items)
            output[start:] = [(
                final_depth, left + offset_x, top + offset_y, out_w, out_h,
                out_color, out_id, out_format,
            )]
            contexts[start:] = [context_id]
            approximations["GroupFiltersBaked"] += len(filters)
            return True
        source_id = next_temp_group_id
        next_temp_group_id -= 1
        try:
            from PIL import Image, ImageChops
            group = Image.new("RGBA", (width, height), (0, 0, 0, 0))
            for item in items:
                _depth, x, y, item_w, item_h, color, bitmap_id, _bitmap_format = item
                asset = bitmap_assets.get(bitmap_id) if bitmap_id else None
                if asset:
                    with Image.open(io.BytesIO(asset["data"])) as source:
                        layer = source.convert("RGBA").resize((item_w, item_h), Image.Resampling.BILINEAR)
                    modulation = Image.new("RGBA", layer.size, tuple(color.to_bytes(4, "big")))
                    layer = ImageChops.multiply(layer, modulation)
                else:
                    layer = Image.new("RGBA", (item_w, item_h), tuple(color.to_bytes(4, "big")))
                group.alpha_composite(layer, (x - left, y - top))
            source_data = encode_rgba_png(width, height, group.tobytes())
            bitmap_assets[source_id] = {
                "character_id": source_id, "width": width, "height": height,
                "image_width": width, "image_height": height,
                "extension": "png", "data": source_data,
                "asset_type": "bitmap",
            }
            filtered = [(0, 0, 0, width, height, 0xFFFFFFFF, source_id, 1)]
            apply_placement_filters(filtered, 0, filters, scale)
            _depth, offset_x, offset_y, out_w, out_h, out_color, out_id, out_format = filtered[0]
            if not out_id:
                return False
            if out_id == source_id:
                while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
                    next_clipped_bitmap_id += 1
                if next_clipped_bitmap_id > 0xFFFF:
                    approximations["GroupFilterIdLimit"] += 1
                    return False
                real_id = next_clipped_bitmap_id
                occupied_character_ids.add(real_id)
                next_clipped_bitmap_id += 1
                bitmap_assets[real_id] = {
                    "character_id": real_id, "width": width, "height": height,
                    "image_width": width, "image_height": height,
                    "extension": "png", "data": source_data,
                    "asset_type": "bitmap",
                }
                out_id = real_id
            elif out_id < 0:
                return False
            group_filter_cache[cache_key] = (
                offset_x, offset_y, out_w, out_h, out_color, out_id, out_format,
            )
            final_depth = max(item[0] for item in items)
            output[start:] = [(
                final_depth, left + offset_x, top + offset_y, out_w, out_h,
                out_color, out_id, out_format,
            )]
            contexts[start:] = [context_id]
            approximations["GroupFiltersBaked"] += len(filters)
            return True
        except Exception:
            approximations["GroupFilterFailed"] += 1
            return False
        finally:
            bitmap_assets.pop(source_id, None)

    def intern_clip_context(
        path: tuple[tuple[int, int, int, str], ...],
        parent_id: int,
        character_id: int,
        depth: int,
        frame_count: int,
        instance_name: str,
        clip_actions: list[tuple[int, int, bytes, bool]],
    ) -> int:
        context_id = context_ids.get(path)
        if context_id is not None:
            return context_id
        if len(clip_contexts) >= 0xFFFF:
            raise SWFError("plus de 65535 instances de clips distinctes")
        context_id = len(clip_contexts)
        context_ids[path] = context_id
        clip_contexts.append({
            "id": context_id,
            "parent_id": parent_id,
            "character_id": character_id,
            "depth": depth,
            "name": instance_name,
            "clip_actions": clip_actions,
            "frame_count": max(1, min(0xFFFF, frame_count)),
            "labels": [
                (frame_index, label)
                for frame_index, frame in enumerate(sprite_timelines[character_id])
                for label in frame.get("labels", [])
            ],
        })
        return context_id

    def render_timeline_frame(
        timeline: list[dict],
        frame_index: int,
        parent_matrix: tuple[float, float, int, int, bool],
        parent_color_transform: ColorTransform,
        active_sprites: frozenset[int],
        output: list[tuple[int, int, int, int, int, int, int, int]],
        sound_output: list[tuple[int, int, int]],
        context_id: int,
        context_path: tuple[tuple[int, int, int, str], ...],
        nested_action_output: list[tuple[int, int, bytes, bool, int, int]],
        active_context_output: list[int],
        active_clip_output: list[tuple[int, float, float, float, float, float, float, float, float, int]],
        rectangle_context_output: list[int],
        context_local_matrix: tuple[float, float, int, int, bool] | None = None,
        context_parent_matrix: tuple[float, float, int, int, bool] | None = None,
        standalone: bool = False,
    ) -> None:
        nonlocal init_action_scripts_preserved
        frame = timeline[frame_index % len(timeline)]
        frame_output_start = len(output)
        sound_output.extend(frame.get("sounds", []))
        clip_masks = []
        for mask_depth, mask_placement in frame.get("placements", {}).items():
            clip_depth = mask_placement.get("clip_depth")
            mask_character = mask_placement["character_id"]
            if not clip_depth or clip_depth <= mask_depth:
                continue
            mask_local_matrix = mask_placement["matrix"]
            mask_bitmap_id = 0
            if mask_character in shapes:
                bounds = shapes[mask_character][0]
                if mask_character in bitmap_assets:
                    mask_bitmap_id = mask_character
            elif mask_character in bitmap_assets:
                bitmap = bitmap_assets[mask_character]
                bounds = (0, bitmap["width"] * 20, 0, bitmap["height"] * 20)
                mask_bitmap_id = mask_character
            elif mask_character in sprite_timelines:
                mask_timeline = sprite_timelines[mask_character]
                if len(mask_timeline) == 1:
                    mask_placements = mask_timeline[0].get("placements", {})
                    if len(mask_placements) == 1:
                        mask_child = next(iter(mask_placements.values()))
                        mask_child_character = mask_child["character_id"]
                        if (
                            not mask_child.get("clip_depth")
                            and (
                                mask_child_character in shapes
                                or mask_child_character in bitmap_assets
                            )
                        ):
                            if mask_child_character in shapes:
                                bounds = shapes[mask_child_character][0]
                            else:
                                bitmap = bitmap_assets[mask_child_character]
                                bounds = (0, bitmap["width"] * 20, 0, bitmap["height"] * 20)
                            mask_local_matrix = compose(
                                mask_local_matrix, mask_child["matrix"]
                            )
                            if mask_child_character in bitmap_assets:
                                mask_bitmap_id = mask_child_character
                        else:
                            approximations["ClipDepthUnsupportedMaskCharacter"] += 1
                            continue
                    else:
                        approximations["ClipDepthUnsupportedMaskCharacter"] += 1
                        continue
                else:
                    approximations["ClipDepthUnsupportedMaskCharacter"] += 1
                    continue
            else:
                approximations["ClipDepthUnsupportedMaskCharacter"] += 1
                continue
            mask_matrix = compose(parent_matrix, mask_local_matrix)
            x_min, x_max, y_min, y_max = bounds
            x1 = x_min * mask_matrix[0] + mask_matrix[2]
            x2 = x_max * mask_matrix[0] + mask_matrix[2]
            y1 = y_min * mask_matrix[1] + mask_matrix[3]
            y2 = y_max * mask_matrix[1] + mask_matrix[3]
            clip_rect = (
                math.floor(min(x1, x2) / 20), math.floor(min(y1, y2) / 20),
                math.ceil(max(x1, x2) / 20), math.ceil(max(y1, y2) / 20),
            )
            mask_rect = (min(x1, x2) / 20, min(y1, y2) / 20,
                         max(x1, x2) / 20, max(y1, y2) / 20)
            clip_masks.append((mask_depth, clip_depth, clip_rect,
                               mask_bitmap_id, mask_rect))
        if context_id:
            active_context_output.append(context_id)
            local_matrix = context_local_matrix or identity
            parent_world = context_parent_matrix or identity
            active_clip_output.append((
                context_id,
                parent_matrix[2] / 20.0,
                parent_matrix[3] / 20.0,
                local_matrix[2] / 20.0,
                local_matrix[3] / 20.0,
                local_matrix[0] * 100.0,
                local_matrix[1] * 100.0,
                parent_world[0] * 100.0,
                parent_world[1] * 100.0,
                frame_index % len(timeline),
            ))
            if context_id not in initialized_contexts:
                initialized_contexts.add(context_id)
                character_id = clip_contexts[context_id]["character_id"]
                init_scripts = init_actions.get(character_id, [])
                init_action_scripts_preserved += len(init_scripts)
                nested_action_output.extend(
                    (context_id, 0, bytecode, executable, 0, 0)
                    for bytecode, executable in init_scripts
                )
            nested_action_output.extend(
                (context_id, frame_index % len(timeline), bytecode, executable, 0, 0)
                for bytecode, executable in frame.get("action_scripts", [])
            )
        for depth, placement in sorted(frame.get("placements", {}).items()):
            if placement.get("clip_depth"):
                continue
            item_start = len(output)
            character_id = placement["character_id"]
            matrix = compose(parent_matrix, placement["matrix"])
            filter_context_id = context_id
            color_transform = compose_color_transforms(
                parent_color_transform,
                placement["color_transform"],
            )
            if character_id in shapes:
                bounds, color, _gradient_approximated, bitmap_id = shapes[character_id]
                if character_id in morph_shapes:
                    start_bounds, end_bounds, start_color, end_color = morph_shapes[character_id]
                    ratio = max(0, min(65535, placement.get("morph_ratio", 0)))
                    bounds = tuple(round(a + (b - a) * ratio / 65535) for a, b in zip(start_bounds, end_bounds))
                    color = tuple(
                        round(a + (b - a) * ratio / 65535)
                        for a, b in zip(start_color.to_bytes(4, "big"), end_color.to_bytes(4, "big"))
                    )
                    color = int.from_bytes(bytes(color), "big")
                if color is None:
                    bitmap = bitmap_assets.get(bitmap_id) if bitmap_id is not None else None
                    if bitmap is None:
                        # Keep the shape visible when an external or malformed
                        # bitmap fill cannot be decoded; preserve its bounds.
                        approximations["MissingBitmapFillDrawnAsNeutralShape"] += 1
                        color = apply_color_transform(0x808080FF, color_transform)
                        rendered_bitmap_id = 0
                        bitmap_format = 0
                    else:
                        color = apply_color_transform(0xFFFFFFFF, color_transform)
                        rendered_bitmap_id = bitmap_id
                        bitmap_format = 1 if bitmap["extension"] == "png" else 0
                else:
                    color = apply_color_transform(color, color_transform)
                    rendered_bitmap_id = 0
                    bitmap_format = 0
                x_min, x_max, y_min, y_max = bounds
                x1 = x_min * matrix[0] + matrix[2]
                x2 = x_max * matrix[0] + matrix[2]
                y1 = y_min * matrix[1] + matrix[3]
                y2 = y_max * matrix[1] + matrix[3]
                x = math.floor(min(x1, x2) / 20)
                y = math.floor(min(y1, y2) / 20)
                width = max(1, math.ceil(abs(x2 - x1) / 20))
                height = max(1, math.ceil(abs(y2 - y1) / 20))
                output.append((depth, x, y, width, height, color,
                               rendered_bitmap_id, bitmap_format))
                rectangle_context_output.append(context_id)
            elif character_id in bitmap_assets:
                bitmap = bitmap_assets[character_id]
                x1 = matrix[2]
                y1 = matrix[3]
                x2 = x1 + bitmap["width"] * 20 * matrix[0]
                y2 = y1 + bitmap["height"] * 20 * matrix[1]
                x = math.floor(min(x1, x2) / 20)
                y = math.floor(min(y1, y2) / 20)
                width = max(1, math.ceil(abs(x2 - x1) / 20))
                height = max(1, math.ceil(abs(y2 - y1) / 20))
                color = apply_color_transform(0xFFFFFFFF, color_transform)
                output.append((depth, x, y, width, height, color, character_id,
                               1 if bitmap["extension"] == "png" else 0))
                rectangle_context_output.append(context_id)
            elif character_id in sprite_timelines:
                if character_id in active_sprites:
                    unsupported["CyclicSpriteReference"] += 1
                    continue
                child = sprite_timelines[character_id]
                child_frame = (frame_index - placement["start_frame"]) % len(child)
                instance_name = placement.get("name", "")
                child_path = context_path + ((depth, character_id, placement["start_frame"], instance_name),)
                child_context = 0 if standalone else intern_clip_context(
                    child_path, context_id, character_id, depth, len(child), instance_name,
                    placement.get("clip_actions", []),
                )
                filter_context_id = child_context
                render_timeline_frame(
                    child,
                    child_frame,
                    matrix,
                    color_transform,
                    active_sprites | {character_id},
                    output,
                    sound_output,
                    child_context,
                    child_path,
                    nested_action_output,
                    active_context_output,
                    active_clip_output,
                    rectangle_context_output,
                    placement["matrix"],
                    parent_matrix,
                    standalone,
                )
                # DefineScalingGrid belongs to a sprite/button. The bounded
                # raster path can preserve it when that symbol is exactly one
                # non-rotated bitmap-backed child; composite symbols need a
                # group texture and are left unchanged.
                if character_id in scale9_grids:
                    child_placements = child[child_frame].get("placements", {}).values()
                    if len(child[child_frame].get("placements", {})) == 1 and len(output) == item_start + 1:
                        child_placement = next(iter(child_placements))
                        graphic_character_id = child_placement["character_id"]
                        local_matrix = child_placement["matrix"]
                        local_bounds = None
                        if graphic_character_id in shapes:
                            local_bounds = shapes[graphic_character_id][0]
                        elif graphic_character_id in bitmap_assets:
                            bitmap = bitmap_assets[graphic_character_id]
                            local_bounds = (0, bitmap["width"] * 20, 0, bitmap["height"] * 20)
                        if local_bounds is not None and not local_matrix[4] and not parent_matrix[4]:
                            bx0, bx1, by0, by1 = local_bounds
                            lsx, lsy, ltx, lty = local_matrix[:4]
                            transformed_bounds = (
                                min(bx0 * lsx, bx1 * lsx) + ltx,
                                max(bx0 * lsx, bx1 * lsx) + ltx,
                                min(by0 * lsy, by1 * lsy) + lty,
                                max(by0 * lsy, by1 * lsy) + lty,
                            )
                            apply_scale9(
                                output, item_start, character_id,
                                graphic_character_id, parent_matrix[0], parent_matrix[1],
                                transformed_bounds,
                            )
                        else:
                            unsupported["Scale9GridUnsupportedTransform"] += 1
                    else:
                        unsupported["Scale9GridComplexGroup"] += 1
            elif character_id in edit_text_fields:
                # Dynamic/empty DefineEditText fields have no static bitmap in
                # the flattened preview, but are still defined characters.
                pass
            else:
                unsupported["UndefinedCharacter"] += 1
            placement_filters = placement.get("filters", [])
            if character_id in sprite_timelines and placement_filters:
                if not bake_group_filters(
                    output, rectangle_context_output, item_start,
                    filter_context_id, placement_filters,
                    (matrix[0], matrix[1]),
                ):
                    unsupported["FlattenedGroupFilter"] += len(placement_filters)
            else:
                apply_placement_filters(
                    output, item_start, placement_filters,
                    (matrix[0], matrix[1]),
                )
            blend_mode = placement.get("blend_mode", 0)
            for mask_depth, clip_depth, clip_rect, mask_bitmap_id, mask_rect in clip_masks:
                if mask_depth < depth <= clip_depth:
                    clip_output_items(output, item_start, clip_rect)
                    if mask_bitmap_id:
                        apply_shape_mask(output, item_start, mask_bitmap_id, mask_rect)
                    else:
                        approximations["ClipDepthRectangularApproximation"] += 1
            if blend_mode not in (None, 0, 1):
                if blend_mode == 2:
                    # BlendMode.LAYER composites children into an isolated layer
                    # with normal alpha blending; in the flattened output this is
                    # equivalent to normal compositing.
                    approximations["BlendMode2LayerAsNormal"] += 1
                elif blend_mode in range(3, 15):
                    baked = bake_blend_mode(
                        output, rectangle_context_output, frame_output_start,
                        item_start, blend_mode,
                        frame.get("background", 0x000000FF) if context_id == 0 else 0x00000000,
                        context_id,
                    )
                    if not baked:
                        unsupported[f"BlendMode{blend_mode}"] += 1
                else:
                    unsupported[f"BlendMode{blend_mode}"] += 1
            if len(output) > MAX_OBJECTS_PER_FRAME:
                raise SWFError(f"plus de {MAX_OBJECTS_PER_FRAME} objets affichés sur une frame")

    symbols = []
    linked_characters = sorted({
        character_id for character_id, _name in symbol_linkages
        if character_id in sprite_timelines
    })
    for character_id in linked_characters:
        symbol_frames = []
        for symbol_frame_index in range(len(sprite_timelines[character_id])):
            symbol_rectangles = []
            symbol_rect_contexts = []
            render_timeline_frame(
                sprite_timelines[character_id], symbol_frame_index, identity,
                IDENTITY_COLOR_TRANSFORM, frozenset({character_id}),
                symbol_rectangles, [], 0, (), [], [], [], symbol_rect_contexts,
                standalone=True,
            )
            symbol_frames.append({
                "rectangles": symbol_rectangles,
                "action_scripts": sprite_timelines[character_id][symbol_frame_index].get(
                    "action_scripts", []
                ),
            })
        symbols.append({
            "character_id": character_id,
            "frames": symbol_frames,
            "init_actions": init_actions.get(character_id, []),
        })

    frames = []
    frame_sounds = []
    for frame_index in range(len(root_timeline)):
        frame_objects = []
        sounds_for_frame = []
        nested_scripts_for_frame = []
        active_contexts_for_frame = []
        active_clip_data_for_frame = []
        rectangle_contexts_for_frame = []
        render_timeline_frame(
            root_timeline,
            frame_index,
            identity,
            IDENTITY_COLOR_TRANSFORM,
            frozenset(),
            frame_objects,
            sounds_for_frame,
            0,
            (),
            nested_scripts_for_frame,
            active_contexts_for_frame,
            active_clip_data_for_frame,
            rectangle_contexts_for_frame,
        )
        frames.append(frame_objects)
        frame_sounds.append(sounds_for_frame)
        nested_action_scripts.append(nested_scripts_for_frame)
        active_contexts.append(active_contexts_for_frame)
        active_clip_data.append(active_clip_data_for_frame)
        rectangle_contexts.append(rectangle_contexts_for_frame)

    v14_graphics = {}
    for cid, (bounds, color, _grad_approx, bmp_id) in shapes.items():
        if color is None:
            bmp = bitmap_assets.get(bmp_id) if bmp_id is not None else None
            if bmp is None:
                v14_graphics[cid] = (*bounds, 0x808080FF, 0, 0, 0)
            else:
                v14_graphics[cid] = (*bounds, 0xFFFFFFFF, 1, 1 if bmp["extension"] == "png" else 0, bmp_id)
        else:
            v14_graphics[cid] = (*bounds, color, 0, 0, 0)
    for cid, bmp in bitmap_assets.items():
        if cid in v14_graphics or cid in edit_text_fields:
            continue
        bnds = bmp.get("bounds") or (0, bmp["width"] * 20, 0, bmp["height"] * 20)
        v14_graphics[cid] = (*bnds, 0xFFFFFFFF, 1, 1 if bmp["extension"] == "png" else 0, cid)

    def _placement_kind(cid: int) -> int:
        if cid in sprites:
            return 1
        if cid in buttons:
            return 2
        if cid in edit_text_fields:
            return 4
        return 3

    morph_graphic_cache = {}

    def _morph_graphic_id(character_id: int, ratio: int) -> int:
        nonlocal next_clipped_bitmap_id
        if character_id not in morph_shapes:
            return character_id
        ratio = max(0, min(65535, ratio))
        key = (character_id, ratio)
        if key in morph_graphic_cache:
            return morph_graphic_cache[key]
        source = v14_graphics.get(character_id)
        if source is None:
            return character_id
        start_bounds, end_bounds, start_color, end_color = morph_shapes[character_id]
        bounds = tuple(round(a + (b - a) * ratio / 65535)
                       for a, b in zip(start_bounds, end_bounds))
        color_bytes = tuple(round(a + (b - a) * ratio / 65535)
                            for a, b in zip(start_color.to_bytes(4, "big"),
                                            end_color.to_bytes(4, "big")))
        color = int.from_bytes(bytes(color_bytes), "big")
        while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
            next_clipped_bitmap_id += 1
        if next_clipped_bitmap_id > 0xFFFF:
            approximations["InteractiveMorphGraphicIdLimit"] += 1
            return character_id
        variant_id = next_clipped_bitmap_id
        occupied_character_ids.add(variant_id)
        next_clipped_bitmap_id += 1
        mdef = morph_defs.get(character_id)
        if mdef is not None:
            rasterized = rasterize_morph_shape(mdef, ratio, bitmap_pil_images)
            if rasterized is not None:
                rasterized["character_id"] = variant_id
                bitmap_assets[variant_id] = rasterized
                v14_graphics[variant_id] = (*bounds, color, 1, 1, variant_id)
                morph_graphic_cache[key] = variant_id
                approximations["InteractiveMorphVectorVariants"] += 1
                return variant_id
        v14_graphics[variant_id] = (*bounds, color, *source[5:])
        morph_graphic_cache[key] = variant_id
        approximations["InteractiveMorphBoundsColorVariants"] += 1
        return variant_id

    v14_sprite_defs = []
    for cid in [0] + sorted(sprites.keys()):
        tl = root_timeline if cid == 0 else sprite_timelines[cid]
        labels = []
        v14_frames = []
        for fidx, fr in enumerate(tl):
            for lbl in fr.get("labels", []):
                labels.append((fidx, lbl))
            pls = []
            for depth, pl in sorted(fr.get("placements", {}).items()):
                ch_id = pl["character_id"]
                kind = _placement_kind(ch_id)
                ch_id = _morph_graphic_id(ch_id, pl.get("morph_ratio", 0))
                fm = pl.get("full_matrix", full_identity)
                cx = pl.get("color_transform", IDENTITY_COLOR_TRANSFORM)
                raw_bm = int(pl.get("blend_mode", 0) or 0)
                f3d_bm = (raw_bm - 1) if 2 <= raw_bm <= 14 else 0
                pls.append((
                    depth, ch_id, kind,
                    (fm[0], fm[1], fm[2], fm[3], fm[4] / 20.0, fm[5] / 20.0),
                    cx, pl.get("name", ""), pl.get("clip_actions", []),
                    pl.get("clip_depth") or 0, f3d_bm,
                ))
            v14_frames.append({
                "sounds": fr.get("sounds", []),
                "action_scripts": fr.get("action_scripts", []),
                "placements": pls,
            })
        v14_sprite_defs.append({
            "character_id": cid,
            "labels": labels,
            "init_actions": [] if cid == 0 else init_actions.get(cid, []),
            "frames": v14_frames,
        })

    # The interactive F3DT tree is what the runtime normally draws. Bake the
    # filters we support into a per-placement bitmap graphic and redirect that
    # placement, instead of only filtering the legacy flattened preview.
    v14_filter_cache = {}
    for sprite_def in v14_sprite_defs:
        source_timeline = root_timeline if sprite_def["character_id"] == 0 else sprite_timelines[sprite_def["character_id"]]
        for frame_index, sprite_frame in enumerate(sprite_def["frames"]):
            for placement in sprite_frame["placements"]:
                depth, character_id, kind, matrix, cx, name, clip_actions, clip_depth, blend_mode_val = placement
                original_placement = source_timeline[frame_index].get("placements", {}).get(depth, {})
                filters = original_placement.get("filters", [])
                # Sprite-level and button-level filters need group compositing;
                # leave those explicitly unsupported for now.
                source_graphic = v14_graphics.get(character_id)
                supported = [f for f in filters if f[0] in (0, 1, 2, 3, 4, 5, 6, 7)]
                if not source_graphic or not supported:
                    if supported:
                        unsupported["InteractiveGroupFilter"] += len(supported)
                    continue
                cache_key = (character_id, tuple(supported))
                filtered_character_id = v14_filter_cache.get(cache_key)
                if filtered_character_id is None:
                    x_min, x_max, y_min, y_max, solid, is_bitmap, bitmap_format, bitmap_id = source_graphic
                    width = max(1, math.ceil((x_max - x_min) / 20))
                    height = max(1, math.ceil((y_max - y_min) / 20))
                    source_bitmap_id = bitmap_id if is_bitmap else 0
                    if is_bitmap and source_bitmap_id not in bitmap_assets:
                        approximations["InteractiveFilterMissingBitmap"] += 1
                        continue
                    render_item = [(depth, 0, 0, width, height, solid, source_bitmap_id,
                                    bitmap_format if source_bitmap_id else 0)]
                    apply_placement_filters(render_item, 0, supported)
                    _d, px, py, out_width, out_height, out_color, out_bitmap_id, out_format = render_item[0]
                    while next_clipped_bitmap_id <= 0xFFFF and next_clipped_bitmap_id in occupied_character_ids:
                        next_clipped_bitmap_id += 1
                    if next_clipped_bitmap_id > 0xFFFF:
                        approximations["InteractiveFilterIdLimit"] += 1
                        continue
                    filtered_character_id = next_clipped_bitmap_id
                    occupied_character_ids.add(filtered_character_id)
                    next_clipped_bitmap_id += 1
                    if not out_bitmap_id:
                        # A color-matrix-only result can stay a solid graphic;
                        # clone it so other unfiltered placements are unchanged.
                        filtered_graphic = (x_min, x_max, y_min, y_max, out_color, 0, 0, 0)
                    else:
                        source_asset = bitmap_assets[out_bitmap_id]
                        filtered_asset = dict(source_asset)
                        filtered_asset["character_id"] = filtered_character_id
                        bitmap_assets[filtered_character_id] = filtered_asset
                        pad_x = max(0, -px)
                        pad_y = max(0, -py)
                        filtered_graphic = (
                            x_min - pad_x * 20,
                            x_min - pad_x * 20 + out_width * 20,
                            y_min - pad_y * 20,
                            y_min - pad_y * 20 + out_height * 20,
                            out_color, 1, 1 if out_format else 0, filtered_character_id,
                        )
                    v14_graphics[filtered_character_id] = filtered_graphic
                    v14_filter_cache[cache_key] = filtered_character_id
                if filtered_character_id != character_id:
                    sprite_frame["placements"][sprite_frame["placements"].index(placement)] = (
                        depth, filtered_character_id, kind, matrix, cx, name, clip_actions, clip_depth, blend_mode_val
                    )
                    approximations["InteractivePlacementFiltersBaked"] += len(supported)

    movie = {
        "version": version,
        "width": stage_width,
        "height": stage_height,
        "fps_raw": max(1, fps_raw),
        "fps": fps,
        "declared_frames": declared_frames,
        "frames": frames,
        "backgrounds": [frame["background"] for frame in root_timeline],
        "frame_sounds": frame_sounds,
        "action_scripts": [frame["action_scripts"] for frame in root_timeline],
        "nested_action_scripts": nested_action_scripts,
        "clip_contexts": clip_contexts,
        "symbol_linkages": symbol_linkages,
        "symbols": symbols,
        "active_contexts": active_contexts,
        "active_clip_data": active_clip_data,
        "rectangle_contexts": rectangle_contexts,
        "frame_labels": [frame["labels"] for frame in root_timeline],
        "sounds": sounds,
        "bitmap_assets": bitmap_assets,
        "edit_text_fields": edit_text_fields,
        "v14_data": {
            "graphics": v14_graphics,
            "edit_texts": edit_text_fields,
            "buttons": buttons,
            "sprite_defs": v14_sprite_defs,
        },
        "audio_assets_written": 0,
        "audio_unsupported": collections.Counter(),
        "tag_counts": tag_counts,
        "unsupported": unsupported,
        "approximations": approximations,
        "rotated_objects": rotated_objects,
        "script_tags": sum(tag_counts[code] for code in (12, 59, 72, 82)),
        "action_opcode_counts": action_opcode_counts,
        "unsupported_action_opcodes": unsupported_action_opcodes,
        "action_scripts_skipped": action_scripts_skipped,
        "root_action_scripts_preserved": sum(
            len(frame["action_scripts"]) for frame in root_timeline
        ),
        "nested_action_scripts_preserved": sum(
            len(scripts) for scripts in nested_action_scripts
        ),
        "init_action_scripts_preserved": init_action_scripts_preserved,
        "root_executable_commands": root_executable_commands,
    }
    imports = parse_import_assets(root_records)
    if source_path is None:
        if imports:
            movie["unsupported"]["ImportAssetsUnresolved"] += len(imports)
    else:
        _resolve_import_assets(movie, imports, source_path, import_stack, font_dir)
    text_characters = set()
    for asset in movie["bitmap_assets"].values():
        if asset.get("asset_type") == "text":
            text_characters.update(asset.get("initial_text", ""))
    for field in movie["edit_text_fields"].values():
        text_characters.update(field.get("initial_text", ""))
    for script_list in movie["action_scripts"]:
        for script in script_list:
            payload_bytes = script[0] if isinstance(script, tuple) else script
            if isinstance(payload_bytes, (bytes, bytearray)):
                text_characters.update(payload_bytes.decode("utf-8", errors="ignore"))
    for script_list in movie["nested_action_scripts"]:
        for script in script_list:
            payload_bytes = script[0] if isinstance(script, tuple) else script
            if isinstance(payload_bytes, (bytes, bytearray)):
                text_characters.update(payload_bytes.decode("utf-8", errors="ignore"))
    movie["font_characters"] = "".join(sorted(text_characters))
    return movie


def _fit_wav_to_3ds_limit(wav_data: bytes, ffmpeg: str | None, max_bytes: int = 6 * 1024 * 1024) -> bytes:
    if len(wav_data) <= max_bytes:
        return wav_data
    if ffmpeg:
        try:
            proc = subprocess.run(
                [ffmpeg, "-hide_banner", "-loglevel", "error", "-f", "wav", "-i", "pipe:0",
                 "-ac", "1", "-ar", "22050", "-f", "s16le", "pipe:1"],
                input=wav_data, capture_output=True, timeout=60,
            )
            if proc.returncode == 0 and proc.stdout:
                downsampled = pcm16_wav(proc.stdout, 22050, 1)
                if len(downsampled) <= max_bytes:
                    return downsampled
                # If still > 6 MiB, use 11025 Hz mono
                proc2 = subprocess.run(
                    [ffmpeg, "-hide_banner", "-loglevel", "error", "-f", "wav", "-i", "pipe:0",
                     "-ac", "1", "-ar", "11025", "-f", "s16le", "pipe:1"],
                    input=wav_data, capture_output=True, timeout=60,
                )
                if proc2.returncode == 0 and proc2.stdout:
                    return pcm16_wav(proc2.stdout, 11025, 1)
                return downsampled
        except (OSError, subprocess.SubprocessError):
            pass
    # Pure-Python fallback: stereo -> mono and 2x/4x decimation
    try:
        with wave.open(io.BytesIO(wav_data), "rb") as w:
            ch = w.getnchannels()
            sw = w.getsampwidth()
            sr = w.getframerate()
            raw = w.readframes(w.getnframes())
        if sw == 2 and ch in (1, 2):
            samples = array.array("h")
            samples.frombytes(raw)
            if ch == 2:
                mono = array.array("h", ((samples[i] + samples[i + 1]) >> 1 for i in range(0, len(samples) - 1, 2)))
            else:
                mono = samples
            # Decimate by 2 until <= max_bytes or sample_rate <= 11025
            while (len(mono) * 2 + 44) > max_bytes and sr >= 22050:
                mono = array.array("h", (mono[i] for i in range(0, len(mono), 2)))
                sr //= 2
            return pcm16_wav(mono.tobytes(), sr, 1)
    except Exception:
        pass
    return wav_data


def _apply_sound_event_options(wav_data: bytes, sound: dict, options: dict) -> bytes | None:
    try:
        with wave.open(io.BytesIO(wav_data), "rb") as wav:
            channels = wav.getnchannels()
            sample_width = wav.getsampwidth()
            sample_rate = wav.getframerate()
            raw = wav.readframes(wav.getnframes())
    except (wave.Error, EOFError) as exc:
        raise SWFError(f"WAV invalide pour l'événement son {sound['character_id']}") from exc
    if channels not in (1, 2) or sample_width != 2 or sample_rate <= 0:
        raise SWFError(f"format WAV non pris en charge pour le son {sound['character_id']}")

    samples = array.array("h")
    samples.frombytes(raw)
    if sys.byteorder != "little":
        samples.byteswap()
    frame_count = len(samples) // channels
    source_rate = sound["sample_rate"]
    start = 0 if options["in_point"] is None else (
        options["in_point"] * sample_rate // source_rate
    )
    end = frame_count if options["out_point"] is None else (
        options["out_point"] * sample_rate // source_rate
    )
    start = min(frame_count, start)
    end = min(frame_count, end)
    if end <= start:
        return None

    envelope = options["envelope"]
    if envelope:
        points = [(0, 32768, 32768)]
        points.extend(
            (position * sample_rate // source_rate,
             min(level_l, 32768), min(level_r, 32768))
            for position, level_l, level_r in envelope
        )
        points.append((frame_count, 32768, 32768))
        points.sort(key=lambda point: point[0])
        compact_points = []
        for point in points:
            if compact_points and compact_points[-1][0] == point[0]:
                compact_points[-1] = point
            else:
                compact_points.append(point)

        point_index = 0
        for sample_index in range(start, end):
            while (point_index + 1 < len(compact_points) and
                   sample_index > compact_points[point_index + 1][0]):
                point_index += 1
            left = compact_points[point_index]
            right = compact_points[min(point_index + 1, len(compact_points) - 1)]
            span = right[0] - left[0]
            ratio = 0.0 if span <= 0 else (sample_index - left[0]) / span
            left_gain = (left[1] + (right[1] - left[1]) * ratio) / 32768.0
            right_gain = (left[2] + (right[2] - left[2]) * ratio) / 32768.0
            for channel in range(channels):
                gain = left_gain if channel == 0 else right_gain
                if channels == 1:
                    gain = (left_gain + right_gain) * 0.5
                index = sample_index * channels + channel
                samples[index] = max(
                    -32768, min(32767, round(samples[index] * gain))
                )

    cropped = samples[start * channels:end * channels]
    if sys.byteorder != "little":
        cropped.byteswap()
    return pcm16_wav(cropped.tobytes(), sample_rate, channels)


def export_audio_assets(movie: dict, output_dir: Path, enabled: bool = True) -> None:
    ffmpeg = shutil.which("ffmpeg") if enabled else None
    if ffmpeg:
        try:
            probe = subprocess.run(
                [ffmpeg, "-version"], capture_output=True, timeout=5
            )
            if probe.returncode != 0:
                ffmpeg = None
        except (OSError, subprocess.SubprocessError):
            ffmpeg = None
    sounds_dir = output_dir / "sounds"
    exported = set()
    unsupported = collections.Counter()
    for sound_id, sound in movie["sounds"].items():
        if not enabled:
            unsupported["AudioExportDisabled"] += 1
            continue
        try:
            wav_data = _fit_wav_to_3ds_limit(convert_sound_to_wav(sound, ffmpeg), ffmpeg)
        except UnsupportedSoundFormat as exc:
            unsupported[str(exc)] += 1
            continue
        except SWFError as exc:
            unsupported[f"AudioDecodeError:{exc}"] += 1
            continue
        sounds_dir.mkdir(parents=True, exist_ok=True)
        (sounds_dir / f"{sound_id}.wav").write_bytes(wav_data)
        exported.add(sound_id)

    missing_references = 0
    unavailable_references = 0
    event_lists = [movie["frame_sounds"]]
    sprite_defs = movie.get("v14_data", {}).get("sprite_defs", [])
    event_lists.extend(
        [[frame.get("sounds", []) for frame in sprite.get("frames", [])]
         for sprite in sprite_defs]
    )
    for event_frames in event_lists:
        for events in event_frames:
            for event in events:
                sound_id = event[0]
                if sound_id not in movie["sounds"]:
                    missing_references += 1
                elif sound_id not in exported:
                    unavailable_references += 1
    if missing_references:
        unsupported["UndefinedSoundReferences"] += missing_references
    if unavailable_references:
        unsupported["UnavailableSoundReferences"] += unavailable_references

    next_variant_id = 0xFFFF
    variant_cache = {}

    def prepare_events(events: list[tuple]) -> list[tuple[int, int, int]]:
        nonlocal next_variant_id
        prepared = []
        for event in events:
            sound_id, flags, loops = event[:3]
            if sound_id not in exported:
                continue
            if len(event) == 3:
                prepared.append((sound_id, flags, loops))
                continue
            options = event[3]
            cache_key = (
                sound_id, options["in_point"], options["out_point"],
                tuple(options["envelope"]),
            )
            variant_id = variant_cache.get(cache_key)
            if variant_id is None:
                source_sound = movie["sounds"][sound_id]
                source_wav = (sounds_dir / f"{sound_id}.wav").read_bytes()
                variant_wav = _apply_sound_event_options(
                    source_wav, source_sound, options
                )
                if variant_wav is None:
                    unsupported["EmptySoundEventRange"] += 1
                    continue
                while next_variant_id in movie["sounds"] or next_variant_id in exported:
                    next_variant_id -= 1
                if next_variant_id <= 0:
                    raise SWFError("plus d'identifiants disponibles pour les enveloppes audio")
                variant_id = next_variant_id
                next_variant_id -= 1
                (sounds_dir / f"{variant_id}.wav").write_bytes(variant_wav)
                exported.add(variant_id)
                variant_cache[cache_key] = variant_id
            prepared.append((variant_id, flags, loops))
        return prepared

    movie["frame_sounds"] = [
        prepare_events(events) for events in movie["frame_sounds"]
    ]
    for sprite in sprite_defs:
        for frame in sprite.get("frames", []):
            frame["sounds"] = prepare_events(frame.get("sounds", []))
    movie["audio_assets_written"] = len(exported)
    movie["audio_unsupported"] = unsupported


def encode_timeline(movie: dict) -> bytes:
    width, height = movie["width"], movie["height"]
    if width > 65535 or height > 65535 or len(movie["frames"]) > 0xFFFFFFFF:
        raise SWFError("dimensions ou nombre de frames hors limites du format F3D")
    backgrounds = movie.get("backgrounds", [0x000000FF] * len(movie["frames"]))
    frame_sounds = movie.get("frame_sounds", [[] for _ in movie["frames"]])
    frame_action_scripts = movie.get(
        "action_scripts", [[] for _ in movie["frames"]]
    )
    frame_labels = movie.get("frame_labels", [[] for _ in movie["frames"]])
    nested_action_scripts = movie.get(
        "nested_action_scripts", [[] for _ in movie["frames"]]
    )
    clip_contexts = movie.get("clip_contexts", [{
        "id": 0, "parent_id": 0, "character_id": 0,
        "depth": 0, "frame_count": len(movie["frames"]),
    }])
    active_contexts = movie.get(
        "active_contexts", [[] for _ in movie["frames"]]
    )
    active_clip_data = movie.get(
        "active_clip_data", [[] for _ in movie["frames"]]
    )
    rectangle_contexts = movie.get(
        "rectangle_contexts", [[0] * len(frame) for frame in movie["frames"]]
    )
    if (
        len(backgrounds) != len(movie["frames"])
        or len(frame_sounds) != len(movie["frames"])
        or len(frame_action_scripts) != len(movie["frames"])
        or len(frame_labels) != len(movie["frames"])
        or len(nested_action_scripts) != len(movie["frames"])
        or len(active_contexts) != len(movie["frames"])
        or len(active_clip_data) != len(movie["frames"])
        or len(rectangle_contexts) != len(movie["frames"])
        or not clip_contexts
        or len(clip_contexts) > 0xFFFF
    ):
        raise SWFError("métadonnées de frames incohérentes avec la timeline")
    v14 = movie.get("v14_data") or {}
    v14_sprite_defs = v14.get("sprite_defs", [])
    has_v14_root_tree = any(
        sprite.get("character_id") == 0 and sprite.get("frames")
        for sprite in v14_sprite_defs
    )
    output = bytearray(struct.pack(
        "<4sHHHHHI",
        MAGIC,
        FORMAT_VERSION,
        width,
        height,
        movie["fps_raw"],
        256,
        len(movie["frames"]),
    ))
    swf_version = movie.get("version", 10)
    if not isinstance(swf_version, int) or not 1 <= swf_version <= 255:
        raise SWFError("version SWF hors limites")
    output.append(swf_version)
    output.extend(struct.pack("<H", len(clip_contexts)))
    for expected_id, context in enumerate(clip_contexts):
        context_id = context.get("id", expected_id)
        parent_id = context.get("parent_id", 0)
        character_id = context.get("character_id", 0)
        depth = context.get("depth", 0)
        frame_count = context.get("frame_count", 1)
        if (
            context_id != expected_id
            or not 0 <= parent_id < len(clip_contexts)
            or not all(0 <= value <= 0xFFFF for value in (character_id, depth))
            or not 1 <= frame_count <= 0xFFFFFFFF
            or frame_count == 0
        ):
            raise SWFError("métadonnées de clip hors limites")
        output.extend(struct.pack("<HHHI", parent_id, character_id, depth, frame_count))
        labels = context.get("labels", [])
        if len(labels) > 0xFFFF:
            raise SWFError("trop de labels dans un contexte MovieClip")
        output.extend(struct.pack("<H", len(labels)))
        for label_frame, label in labels:
            encoded_label = label.encode("utf-8")
            if not 0 <= label_frame < frame_count or len(encoded_label) > 4096:
                raise SWFError("label de contexte MovieClip hors limites")
            output.extend(struct.pack("<IH", label_frame, len(encoded_label)))
            output.extend(encoded_label)
        encoded_name = context.get("name", "").encode("utf-8")
        if len(encoded_name) > 4096:
            raise SWFError("nom d'instance MovieClip trop long")
        output.extend(struct.pack("<H", len(encoded_name)))
        output.extend(encoded_name)
        clip_actions = context.get("clip_actions", [])
        if len(clip_actions) > 0xFFFF:
            raise SWFError("trop d'actions événementielles sur un MovieClip")
        output.extend(struct.pack("<H", len(clip_actions)))
        for event_flags, key_code, bytecode, executable in clip_actions:
            if (len(bytecode) > MAX_ACTION_SCRIPT_BYTES or
                not 0 <= event_flags <= 0xFFFFFFFF or not 0 <= key_code <= 0xFF or
                not isinstance(executable, bool)):
                raise SWFError("ClipAction MovieClip hors limites")
            output.extend(struct.pack("<BIBI", int(executable), event_flags, key_code, len(bytecode)))
            output.extend(bytecode)
    symbol_linkages = movie.get("symbol_linkages", [])
    if len(symbol_linkages) > 0xFFFF:
        raise SWFError("trop de noms de liaison dans le SWF")
    output.extend(struct.pack("<H", len(symbol_linkages)))
    for character_id, linkage_name in symbol_linkages:
        encoded_linkage = linkage_name.encode("utf-8")
        if not 0 < character_id <= 0xFFFF or not 0 < len(encoded_linkage) <= 4096:
            raise SWFError("nom de liaison SWF hors limites")
        output.extend(struct.pack("<HH", character_id, len(encoded_linkage)))
        output.extend(encoded_linkage)
    symbols = movie.get("symbols", [])
    if len(symbols) > 0xFFFF:
        raise SWFError("trop de symboles autonomes dans le SWF")
    symbol_data_start = len(output)
    output.extend(struct.pack("<H", len(symbols)))
    for symbol in symbols:
        character_id = symbol.get("character_id", 0)
        symbol_frames = symbol.get("frames", [])
        if not 0 < character_id <= 0xFFFF or not 0 < len(symbol_frames) <= 0xFFFF:
            raise SWFError("définition de symbole hors limites")
        output.extend(struct.pack("<HH", character_id, len(symbol_frames)))
        init_scripts = symbol.get("init_actions", [])
        if len(init_scripts) > 0xFFFF:
            raise SWFError("trop d'actions d'initialisation sur un symbole")
        output.extend(struct.pack("<H", len(init_scripts)))
        for bytecode, executable in init_scripts:
            if not isinstance(bytecode, bytes) or len(bytecode) > MAX_ACTION_SCRIPT_BYTES:
                raise SWFError("DoInitAction de symbole hors limites")
            output.extend(struct.pack("<BI", int(executable), len(bytecode)))
            output.extend(bytecode)
            if len(output) - symbol_data_start > MAX_SYMBOL_DATA_BYTES:
                raise SWFError("données de symboles dépassent 32 MiB")
        for symbol_frame in symbol_frames:
            rectangles = symbol_frame.get("rectangles", [])
            action_scripts = symbol_frame.get("action_scripts", [])
            if len(rectangles) > MAX_OBJECTS_PER_FRAME or len(action_scripts) > MAX_ACTION_SCRIPTS_PER_FRAME:
                raise SWFError("trop d'objets dans une frame de symbole")
            output.extend(struct.pack("<H", len(rectangles)))
            for depth, x, y, object_width, object_height, color, bitmap_id, bitmap_format in rectangles:
                if (not 0 <= depth <= 0xFFFF or not 0 <= bitmap_id <= 0xFFFF or
                    (bitmap_id and bitmap_format not in (0, 1)) or
                    (not bitmap_id and bitmap_format != 0) or
                    object_width <= 0 or object_height <= 0):
                    raise SWFError("objet de symbole hors limites")
                output.extend(struct.pack(
                    "<HiiiiIHBBH", depth, x, y, object_width, object_height,
                    color, 0, int(bitmap_id != 0), bitmap_format, bitmap_id,
                ))
                if len(output) - symbol_data_start > MAX_SYMBOL_DATA_BYTES:
                    raise SWFError("données de symboles dépassent 32 MiB")
            output.extend(struct.pack("<H", len(action_scripts)))
            for bytecode, executable in action_scripts:
                if not isinstance(bytecode, bytes) or len(bytecode) > MAX_ACTION_SCRIPT_BYTES:
                    raise SWFError("DoAction de symbole hors limites")
                output.extend(struct.pack("<BI", int(executable), len(bytecode)))
                output.extend(bytecode)
                if len(output) - symbol_data_start > MAX_SYMBOL_DATA_BYTES:
                    raise SWFError("données de symboles dépassent 32 MiB")
        if len(output) - symbol_data_start > MAX_SYMBOL_DATA_BYTES:
            raise SWFError("données de symboles dépassent 32 MiB")
    for frame_index, (frame, background, sound_ids, action_scripts, labels, nested_scripts) in enumerate(zip(
        movie["frames"], backgrounds, frame_sounds, frame_action_scripts, frame_labels,
        nested_action_scripts,
    )):
        serialized_scripts = [
            (0, 0, bytecode, executable, 0, 0)
            for bytecode, executable in action_scripts
        ] + list(nested_scripts)
        if (
            len(sound_ids) > MAX_OBJECTS_PER_FRAME
            or len(frame) > MAX_OBJECTS_PER_FRAME
            or len(serialized_scripts) > MAX_ACTION_SCRIPTS_PER_FRAME
        ):
            raise SWFError("trop d'objets, de sons ou d'actions sur une frame")
        if any(len(sound_event) != 3 for sound_event in sound_ids):
            raise SWFError("export_audio_assets doit traiter les options StartSound")
        output.extend(struct.pack("<I", background))
        output.extend(struct.pack("<H", len(sound_ids)))
        for sound_id, sound_flags, loops in sound_ids:
            if not 0 <= sound_id <= 0xFFFF:
                raise SWFError("identifiant de son hors limites")
            if not 0 <= sound_flags <= 0xFF or not 1 <= loops <= 0xFFFF:
                raise SWFError("paramètres de lecture du son hors limites")
            output.extend(struct.pack("<HBH", sound_id, sound_flags, loops))
        output.extend(struct.pack("<H", len(serialized_scripts)))
        for context_id, context_frame, bytecode, executable, event_flags, key_code in serialized_scripts:
            if (
                not isinstance(bytecode, bytes)
                or len(bytecode) > MAX_ACTION_SCRIPT_BYTES
                or not isinstance(executable, bool)
                or not 0 <= context_id < len(clip_contexts)
                or not 0 <= context_frame <= 0xFFFF
                or not 0 <= event_flags <= 0xFFFFFFFF
                or not 0 <= key_code <= 0xFF
            ):
                raise SWFError("bloc DoAction hors limites")
            output.extend(struct.pack("<BHHI", int(executable), context_id, context_frame, len(bytecode)))
            output.extend(bytecode)
        if len(labels) > 255:
            raise SWFError("trop de labels sur une frame")
        output.extend(struct.pack("<H", len(labels)))
        for label in labels:
            encoded_label = label.encode("utf-8")
            if len(encoded_label) > 4096:
                raise SWFError("FrameLabel dépasse 4096 octets")
            output.extend(struct.pack("<H", len(encoded_label)))
            output.extend(encoded_label)
        frame_contexts = active_contexts[frame_index]
        frame_clip_data = active_clip_data[frame_index]
        if len(frame_contexts) > 0xFFFF or any(
            not 0 < context_id < len(clip_contexts) for context_id in frame_contexts
        ) or len(frame_clip_data) != len(frame_contexts):
            raise SWFError("contextes actifs hors limites")
        output.extend(struct.pack("<H", len(frame_contexts)))
        for context_id, clip_transform in zip(frame_contexts, frame_clip_data):
            if clip_transform[0] != context_id or not all(
                math.isfinite(value) and abs(value) <= 10000000
                for value in clip_transform[1:]
            ):
                raise SWFError("transformation MovieClip invalide")
            if len(clip_transform) != 10 or not 0 <= clip_transform[9] < clip_contexts[context_id].get("frame_count", 1):
                raise SWFError("frame MovieClip active invalide")
            output.extend(struct.pack("<H8fI", context_id, *clip_transform[1:9], clip_transform[9]))
        frame_rect_contexts = rectangle_contexts[frame_index]
        if len(frame_rect_contexts) != len(frame) or any(
            not 0 <= context_id < len(clip_contexts) for context_id in frame_rect_contexts
        ):
            raise SWFError("contexte de rectangle invalide")
        for depth, x, y, object_width, object_height, color, bitmap_id, bitmap_format in frame:
            if (not 0 <= bitmap_id <= 0xFFFF or bitmap_id and bitmap_format not in (0, 1) or
                not bitmap_id and bitmap_format != 0):
                raise SWFError("référence de bitmap hors limites")
        output.extend(struct.pack("<H", 0 if has_v14_root_tree else len(frame)))
        if not has_v14_root_tree:
            for (depth, x, y, object_width, object_height, color, bitmap_id, bitmap_format), context_id in zip(
                frame, frame_rect_contexts
            ):
                output.extend(struct.pack(
                    "<HiiiiIHBBH", depth, x, y, object_width, object_height,
                    color, context_id, int(bitmap_id != 0), bitmap_format, bitmap_id
                ))
    # F3DT v14+ extended section: graphics, edit_texts, buttons, full sprite_defs
    v14_graphics = v14.get("graphics", {})
    v14_edit_texts = v14.get("edit_texts", {})
    v14_buttons = v14.get("buttons", {})

    output.extend(struct.pack("<I", len(v14_graphics)))
    for cid, (x_min, x_max, y_min, y_max, solid_color, is_bmp, bmp_fmt, bmp_id) in sorted(v14_graphics.items()):
        output.extend(struct.pack(
            "<HiiiiIBBH", cid, x_min, x_max, y_min, y_max,
            solid_color, is_bmp, bmp_fmt, bmp_id,
        ))

    output.extend(struct.pack("<H", len(v14_edit_texts)))
    for cid, et in sorted(v14_edit_texts.items()):
        x_min, x_max, y_min, y_max = et.get("bounds", (0, et["width"] * 20, 0, et["height"] * 20))
        font_h = float(et.get("font_height", 14.0))
        col = int(et.get("color_rgba", 0x000000FF))
        align = int(et.get("align", 0))
        flags = (
            (1 if et.get("has_border") else 0)
            | (2 if et.get("multiline") else 0)
            | (4 if et.get("word_wrap") else 0)
            | (8 if et.get("no_select") else 0)
            | (16 if et.get("read_only") else 0)
            | (32 if et.get("password") else 0)
        )
        var_bytes = (et.get("variable") or "").encode("utf-8")[:4096]
        init_bytes = (et.get("initial_text") or "").encode("utf-8")[:4096]
        font_bytes = (et.get("font_face") or "Arial").encode("utf-8")
        if len(font_bytes) > 256:
            raise SWFError("nom de police DefineEditText trop long")
        output.extend(struct.pack(
            "<HiiiifIBBH", cid, x_min, x_max, y_min, y_max,
            font_h, col, align, flags, len(var_bytes),
        ))
        output.extend(var_bytes)
        output.extend(struct.pack("<H", len(init_bytes)))
        output.extend(init_bytes)
        output.extend(struct.pack("<fH", float(et.get("leading", 0.0)), len(font_bytes)))
        output.extend(font_bytes)

    output.extend(struct.pack("<H", len(v14_buttons)))
    for bid, btn in sorted(v14_buttons.items()):
        recs = btn.get("records", [])
        acts = btn.get("actions", [])
        output.extend(struct.pack("<HH", bid, len(recs)))
        for rec in recs:
            fm = rec.get("full_matrix", (1.0, 0.0, 0.0, 1.0, 0, 0))
            cx_m, cx_a = rec.get("color_transform", IDENTITY_COLOR_TRANSFORM)
            output.extend(struct.pack(
                "<BHH6f8h",
                rec["state_mask"] & 0x0F,
                rec["character_id"],
                rec["depth"],
                fm[0], fm[1], fm[2], fm[3], fm[4] / 20.0, fm[5] / 20.0,
                *cx_m, *cx_a,
            ))
        output.extend(struct.pack("<H", len(acts)))
        for ev_flags, kc, bc, exe in acts:
            output.extend(struct.pack("<BIBI", int(exe), ev_flags, kc, len(bc)))
            output.extend(bc)

    output.extend(struct.pack("<H", len(v14_sprite_defs)))
    for sdef in v14_sprite_defs:
        sframes = sdef.get("frames", [])
        slabels = sdef.get("labels", [])
        sinit = sdef.get("init_actions", [])
        output.extend(struct.pack("<HHHH", sdef["character_id"], len(sframes), len(slabels), len(sinit)))
        for lframe, lname in slabels:
            lb = lname.encode("utf-8")[:4096]
            output.extend(struct.pack("<IH", lframe, len(lb)))
            output.extend(lb)
        for bc, exe in sinit:
            output.extend(struct.pack("<BI", int(exe), len(bc)))
            output.extend(bc)
        for sfr in sframes:
            ssnds = sfr.get("sounds", [])
            sacts = sfr.get("action_scripts", [])
            spls = sfr.get("placements", [])
            output.extend(struct.pack("<H", len(ssnds)))
            for sid, sflags, sloops in ssnds:
                output.extend(struct.pack("<HBH", sid, sflags, sloops))
            output.extend(struct.pack("<H", len(sacts)))
            for bc, exe in sacts:
                output.extend(struct.pack("<BI", int(exe), len(bc)))
                output.extend(bc)
            output.extend(struct.pack("<H", len(spls)))
            for depth, ch_id, kind, fm, (cx_m, cx_a), nm, cas, clip_depth, blend_mode_val in spls:
                nmb = nm.encode("utf-8")[:4096]
                output.extend(struct.pack(
                    "<HHB6f8hH",
                    depth, ch_id, kind,
                    fm[0], fm[1], fm[2], fm[3], fm[4], fm[5],
                    *cx_m, *cx_a,
                    len(nmb),
                ))
                output.extend(nmb)
                output.extend(struct.pack("<HB", clip_depth, blend_mode_val))
                output.extend(struct.pack("<H", len(cas)))
                for ev_flags, kc, bc, exe in cas:
                    output.extend(struct.pack("<BIBI", int(exe), ev_flags, kc, len(bc)))
                    output.extend(bc)
    return bytes(output)


def write_report(movie: dict, swf_path: Path, output_dir: Path) -> None:
    report = {
        "source": swf_path.name,
        "swf_version": movie["version"],
        "stage": {"width": movie["width"], "height": movie["height"]},
        "frame_rate": round(movie["fps"], 3),
        "frames_in_header": movie["declared_frames"],
        "root_frames_converted": len(movie["frames"]),
        "simple_rectangles": sum(1 for frame in movie["frames"] for item in frame if item[6] == 0),
        "bitmap_render_instances": sum(1 for frame in movie["frames"] for item in frame if item[6] != 0),
        "background_colors_by_frame": [
            f"#{(color >> 24) & 0xFF:02X}{(color >> 16) & 0xFF:02X}"
            f"{(color >> 8) & 0xFF:02X}"
            for color in movie["backgrounds"]
        ],
        "approximation": (
            "Closed contours of simple single-solid-fill DefineShape/2/3 shapes "
            "are rasterized to textures; unsupported or degenerate geometry falls back "
            "to shape bounds. Linear/radial gradients are rasterized from color "
            "stops over shape bounds; "
            "bitmap fills are stretched over shape bounds without their fill matrix or clip; RGB "
            "CXFORMWITHALPHA multiplier and additive terms are applied; "
            "supported nested sprite timelines are flattened for each root frame. "
            "Flattened ClipDepth items use rasterized mask alpha when available; "
            "otherwise clipping falls back to axis-aligned bounds, and interactive "
            "runtime masks still use bounds. Morph ratios interpolate only flattened "
            "bounds and a single solid color; neither feature is preserved for "
            "interactive runtime rendering. Supported PlaceObject3 "
            "blur, glow, drop-shadow, convolution and color-matrix filters are baked into "
            "distinct bitmap graphics for direct shape placements in the interactive "
            "tree and for flattened primitives. Interactive filters are baked in "
            "local space before placement transforms; flattened radii and shadow "
            "offsets are adjusted for x/y scale. "
            "Group/button effects and blend modes are not composited."
        ),
        "unsupported_features": dict(sorted(movie["unsupported"].items())),
        "approximations": dict(sorted(movie["approximations"].items())),
        "sound_formats": dict(sorted(collections.Counter(
            SOUND_FORMAT_NAMES.get(sound["format"], f"unknown-format-{sound['format']}")
            for sound in movie["sounds"].values()
        ).items())),
        "sound_definitions": len(movie["sounds"]),
        "bitmap_definitions": sum(
            asset.get("asset_type") == "bitmap" for asset in movie["bitmap_assets"].values()
        ),
        "bitmap_assets_exported": sum(
            movie["bitmap_assets"].get(character_id, {}).get("asset_type") == "bitmap"
            for character_id in movie.get("bitmap_assets_used", set())
        ),
        "bitmap_render_instances": sum(
            1 for frame in movie["frames"] for item in frame
            if item[6] and movie["bitmap_assets"].get(item[6], {}).get("asset_type") == "bitmap"
        ),
        "text_render_instances": sum(
            1 for frame in movie["frames"] for item in frame
            if item[6] and movie["bitmap_assets"].get(item[6], {}).get("asset_type") == "text"
        ),
        "edit_text_fields": len(movie.get("edit_text_fields", {})),
        "edit_text_initial_values": sum(
            bool(field.get("initial_text")) for field in movie.get("edit_text_fields", {}).values()
        ),
        "edit_text_assets_exported": sum(
            movie["bitmap_assets"].get(character_id, {}).get("asset_type") == "text"
            for character_id in movie.get("bitmap_assets_used", set())
        ),
        "audio_assets_written": movie["audio_assets_written"],
        "audio_unsupported": dict(sorted(movie["audio_unsupported"].items())),
        "actionscript_tags_detected": movie["script_tags"],
        "avm1_doaction_opcodes_detected": dict(
            sorted(movie["action_opcode_counts"].items())
        ),
        "avm1_doaction_unsupported_features": dict(
            sorted(movie["unsupported_action_opcodes"].items())
        ),
        "action_scripts_skipped": movie["action_scripts_skipped"],
        "root_avm1_action_scripts_preserved": movie["root_action_scripts_preserved"],
        "nested_avm1_action_scripts_preserved": movie["nested_action_scripts_preserved"],
        "avm1_init_action_scripts_preserved": movie["init_action_scripts_preserved"],
        "movieclip_contexts": len(movie["clip_contexts"]),
        "symbol_linkages": len(movie.get("symbol_linkages", [])),
        "autonomous_linked_symbols": len(movie.get("symbols", [])),
        "named_movieclip_contexts": sum(
            bool(context.get("name")) for context in movie["clip_contexts"]
        ),
        "max_active_movieclips_per_frame": max(
            (len(contexts) for contexts in movie.get("active_contexts", [])),
            default=0,
        ),
        "root_avm1_timeline_commands_executable": movie["root_executable_commands"],
        "rotated_instances_ignored": movie["rotated_objects"],
        "tag_counts": {
            TAG_NAMES.get(code, f"Tag {code}"): count
            for code, count in sorted(movie["tag_counts"].items())
        },
        "nested_swf_packages": movie.get("nested_swf_packages", []),
    }
    if "avm2_export" in movie:
        report["avm2_export"] = movie["avm2_export"]
    if movie["script_tags"]:
        report["warning"] = (
            "Root/nested DoAction and per-instance DoInitAction bytecode is retained in F3DT with per-instance clip contexts. Basic MovieClip ClipActions are retained once per context and dispatch load, enter-frame and pointer press/release/move events. Root and nested frame labels, GotoLabel, GotoFrame2, SetTarget and SetTarget2 are supported. The runtime executes "
            "a limited root-timeline AVM1 subset (timeline controls, stack, "
            "registers, variables, object/array literals, basic functions and "
            "property access, arithmetic, comparisons and branches); blocks with unsupported "
            "instructions are skipped and invalid branch targets stop only their script. Basic MovieClip properties "
            "and transforms apply to flattened visuals, and named active sprite lookup is available. Child goto/stop selects a converted frame when it appears in the root movie; otherwise the current visual is retained. Exported sprite symbols include independent flattened frames and DoAction/DoInitAction bytecode for attachMovie; duplicateMovieClip creates an independent dynamic instance, and RemoveSprite/removeMovieClip, depth changes and rendering updates are supported. Nested content inside an attached symbol is flattened without separate instance state. "
            + ("AVM2/AS3 bytecode is exported to avm2.bin for the AVM2 runtime." if "avm2_export" in movie else "AS3 scripts are not executed.")
        )
    (output_dir / "conversion-report.json").write_text(
        json.dumps(report, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )


def collect_bitmap_assets_used(movie: dict) -> set[int]:
    used = {
        item[6] for frame in movie["frames"] for item in frame if item[6] != 0
    }
    used.update(
        graphic[7] for graphic in movie.get("v14_data", {}).get("graphics", {}).values()
        if graphic[5] and graphic[7]
    )
    return used


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("swf", type=Path, help="fichier SWF source")
    parser.add_argument("output_dir", type=Path, help="dossier ROMFS de destination")
    parser.add_argument(
        "--font-dir",
        type=Path,
        default=None,
        help="dossier contenant les polices TTF/OTF dont le nom correspond à leur famille SWF",
    )
    parser.add_argument(
        "--skip-audio-export",
        action="store_true",
        help="ne pas décoder les sons (analyse rapide des tags uniquement)",
    )
    parser.add_argument(
        "--no-nested-export",
        action="store_true",
        help="ne pas exporter récursivement les SWF embarqués (usage interne)",
    )
    args = parser.parse_args()
    try:
        movie = parse_swf(
            args.swf.read_bytes(),
            source_path=args.swf,
            font_dir=args.font_dir or args.output_dir / "fonts",
        )
        args.output_dir.mkdir(parents=True, exist_ok=True)
        movie["bitmap_assets_used"] = collect_bitmap_assets_used(movie)
        images_dir = args.output_dir / "images"
        seen_bitmap_hashes: dict[tuple[str, str], int] = {}
        bitmap_aliases: list[tuple[int, int]] = []
        dedup_saved_bytes = 0
        for character_id in sorted(movie["bitmap_assets_used"]):
            bitmap = movie["bitmap_assets"][character_id]
            images_dir.mkdir(parents=True, exist_ok=True)
            ext = bitmap["extension"]
            data = bitmap["data"]
            key = (ext, hashlib.sha256(data).hexdigest())
            if key in seen_bitmap_hashes:
                bitmap_aliases.append((character_id, seen_bitmap_hashes[key]))
                dedup_saved_bytes += len(data)
            else:
                seen_bitmap_hashes[key] = character_id
                (images_dir / f"{character_id}.{ext}").write_bytes(data)
        if bitmap_aliases:
            images_dir.mkdir(parents=True, exist_ok=True)
            alias_lines = [f"{alias_id}\t{canon_id}\n" for alias_id, canon_id in bitmap_aliases]
            (images_dir / "aliases.tsv").write_text("".join(alias_lines), encoding="utf-8")
            movie["bitmap_deduplicated_count"] = len(bitmap_aliases)
            movie["bitmap_deduplicated_bytes"] = dedup_saved_bytes
        export_audio_assets(movie, args.output_dir, enabled=not args.skip_audio_export)
        (args.output_dir / "timeline.bin").write_bytes(encode_timeline(movie))
        write_font_whitelist(
            movie["font_characters"], args.output_dir / "font-whitelist.txt"
        )
        # Export AVM2 bytecode and recursively convert embedded SWFs so Loader.loadBytes
        # can hand them to the host runtime as ordinary preconverted movies.
        avm2_pkg = None
        if (movie["tag_counts"].get(72, 0) > 0 or movie["tag_counts"].get(82, 0) > 0 or
                (not args.no_nested_export and movie["tag_counts"].get(87, 0) > 0)):
            try:
                from tools.abc_inspect import extract_avm2_from_swf, write_f3d2
            except ImportError:
                from abc_inspect import extract_avm2_from_swf, write_f3d2
            avm2_pkg = extract_avm2_from_swf(args.swf)
        if movie["tag_counts"].get(72, 0) > 0 or movie["tag_counts"].get(82, 0) > 0:
            assert avm2_pkg is not None
            avm2_size = write_f3d2(avm2_pkg, args.output_dir / "avm2.bin")
            movie["avm2_export"] = {
                "file": "avm2.bin",
                "bytes": avm2_size,
                "abc_blocks": len(avm2_pkg.abc_blocks),
                "symbol_classes": len(avm2_pkg.symbol_classes),
                "binary_data": len(avm2_pkg.binary_data),
            }
        nested_packages = []
        if avm2_pkg is not None and not args.no_nested_export:
            for binary in avm2_pkg.binary_data:
                raw_swf = binary.data
                if len(raw_swf) < 8 or raw_swf[:3] not in (b"FWS", b"CWS", b"ZWS"):
                    continue
                fingerprint = 0xCBF29CE484222325
                for byte in raw_swf:
                    fingerprint ^= byte
                    fingerprint = (fingerprint * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
                nested_id = f"{fingerprint:016x}"
                nested_romfs = args.output_dir / "nested" / nested_id / "romfs"
                nested_timeline = nested_romfs / "timeline.bin"
                record = {
                    "character_id": binary.character_id,
                    "hash_fnv1a64": nested_id,
                    "bytes": len(raw_swf),
                    "path": f"nested/{nested_id}/romfs/timeline.bin",
                    "conversion": "ok",
                }
                if not nested_timeline.is_file():
                    try:
                        with tempfile.TemporaryDirectory(
                            prefix="flash3ds-nested-", dir=str(args.output_dir)
                        ) as temp_dir:
                            nested_source = Path(temp_dir) / "embedded.swf"
                            nested_source.write_bytes(raw_swf)
                            nested_romfs.mkdir(parents=True, exist_ok=True)
                            command = [
                                sys.executable,
                                str(Path(__file__).resolve()),
                                str(nested_source),
                                str(nested_romfs),
                                "--skip-audio-export",
                                "--no-nested-export",
                            ]
                            result = subprocess.run(
                                command,
                                cwd=str(Path(__file__).resolve().parents[1]),
                                capture_output=True,
                                text=True,
                                check=False,
                            )
                            if result.returncode != 0 or not nested_timeline.is_file():
                                record["conversion"] = "failed"
                                record["error"] = (result.stderr or result.stdout)[-1200:]
                    except (OSError, subprocess.SubprocessError) as nested_exc:
                        record["conversion"] = "failed"
                        record["error"] = str(nested_exc)
                # Mark an embedded SWF as recoverable game content only when its
                # ABC linkage table actually contains level symbols. This keeps
                # offline Loader.load from mistaking API libraries such as
                # Mochi's core.swf for the game itself.
                if record["conversion"] == "ok":
                    try:
                        with tempfile.TemporaryDirectory(
                            prefix="flash3ds-nested-role-", dir=str(args.output_dir)
                        ) as temp_dir:
                            nested_source = Path(temp_dir) / "embedded.swf"
                            nested_source.write_bytes(raw_swf)
                            nested_avm2 = extract_avm2_from_swf(nested_source)
                        has_game_levels = any(
                            re.fullmatch(r"GameLevel\d+", name.rsplit(".", 1)[-1])
                            for _, name in nested_avm2.symbol_classes
                        )
                        if has_game_levels:
                            (nested_romfs / "game-content.flag").write_text(
                                "F3D2_GAME\n1\n", encoding="ascii"
                            )
                            record["role"] = "game_content"
                    except (OSError, SWFError, ValueError, struct.error) as role_exc:
                        record["role_error"] = str(role_exc)
                nested_packages.append(record)
        movie["nested_swf_packages"] = nested_packages
        write_report(movie, args.swf, args.output_dir)
    except (
        OSError,
        SWFError,
        struct.error,
        zlib.error,
        lzma.LZMAError,
        subprocess.SubprocessError,
    ) as exc:
        print(f"Erreur de conversion SWF : {exc}", file=sys.stderr)
        return 1

    print(
        f"Converti : {len(movie['frames'])} frames, "
        f"{sum(1 for frame in movie['frames'] for item in frame if item[6] == 0)} formes rectangles, "
        f"{sum(1 for frame in movie['frames'] for item in frame if item[6] != 0)} rendus bitmap/texte."
    )
    if movie["script_tags"] or movie["unsupported"]:
        print(f"Limites de conversion : {args.output_dir / 'conversion-report.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
