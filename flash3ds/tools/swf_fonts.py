"""Extract embedded DefineFont2/DefineFont3 glyphs from SWF files into TTF fonts."""

from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
import re
import struct
import zlib


@dataclass
class ExtractedGlyph:
    codepoint: int
    contours: list[list[tuple[int, int, bool]]]  # (x, y, on_curve) in TTF Y-up units
    advance: int


@dataclass
class ExtractedFont:
    font_id: int
    name: str
    units_per_em: int
    ascent: int
    descent: int
    leading: int
    bold: bool
    italic: bool
    has_layout: bool
    glyphs: dict[int, ExtractedGlyph]


class _FontBitReader:
    __slots__ = ("data", "bit_pos", "limit_bits")

    def __init__(self, data: bytes, start_byte: int = 0, end_byte: int | None = None):
        self.data = data
        self.bit_pos = start_byte * 8
        self.limit_bits = (len(data) if end_byte is None else end_byte) * 8

    def read(self, count: int) -> int:
        if count == 0:
            return 0
        if count < 0 or self.bit_pos + count > self.limit_bits:
            raise ValueError("Unexpected end of SWF glyph bit stream")
        value = 0
        pos = self.bit_pos
        data = self.data
        for _ in range(count):
            value = (value << 1) | ((data[pos >> 3] >> (7 - (pos & 7))) & 1)
            pos += 1
        self.bit_pos = pos
        return value

    def signed(self, count: int) -> int:
        if count == 0:
            return 0
        value = self.read(count)
        if value & (1 << (count - 1)):
            value -= 1 << count
        return value


def _parse_font_shape(
    data: bytes, start: int, end: int, scale_div: int
) -> list[list[tuple[int, int, bool]]]:
    """Parse a DefineFont2/3 glyph SHAPE into TTF Y-up contours."""
    if start >= end:
        return []
    reader = _FontBitReader(data, start, end)
    num_fill_bits = reader.read(4)
    num_line_bits = reader.read(4)

    cur_x = 0
    cur_y = 0
    fill0 = 0
    fill1 = 0
    segments: list[tuple[tuple[int, int], tuple[int, int] | None, tuple[int, int]]] = []

    def scale(val: int) -> int:
        if scale_div == 1:
            return val
        return round(val / scale_div)

    while True:
        type_flag = reader.read(1)
        if type_flag == 0:
            flags = reader.read(5)
            if flags == 0:
                break
            if flags & 0x01:  # StateMoveTo
                move_bits = reader.read(5)
                cur_x = reader.signed(move_bits)
                cur_y = reader.signed(move_bits)
            if flags & 0x02:  # StateFillStyle0
                fill0 = reader.read(num_fill_bits)
            if flags & 0x04:  # StateFillStyle1
                fill1 = reader.read(num_fill_bits)
            if flags & 0x08:  # StateLineStyle
                reader.read(num_line_bits)
            if flags & 0x10:  # StateNewStyles (rare in fonts)
                break
        else:
            straight = reader.read(1)
            num_bits = reader.read(4) + 2
            if straight:
                general = reader.read(1)
                if general:
                    dx = reader.signed(num_bits)
                    dy = reader.signed(num_bits)
                else:
                    vert = reader.read(1)
                    if vert:
                        dx = 0
                        dy = reader.signed(num_bits)
                    else:
                        dx = reader.signed(num_bits)
                        dy = 0
                next_x = cur_x + dx
                next_y = cur_y + dy
                ctrl = None
            else:
                cdx = reader.signed(num_bits)
                cdy = reader.signed(num_bits)
                adx = reader.signed(num_bits)
                ady = reader.signed(num_bits)
                cx = cur_x + cdx
                cy = cur_y + cdy
                next_x = cx + adx
                next_y = cy + ady
                ctrl = (scale(cx), -scale(cy))

            p0 = (scale(cur_x), -scale(cur_y))
            p1 = (scale(next_x), -scale(next_y))
            if p0 != p1 or ctrl is not None:
                # Normalize so interior is on the right in Y-down (fill1 != 0).
                if fill1 == 0 and fill0 != 0:
                    segments.append((p1, ctrl, p0))
                else:
                    segments.append((p0, ctrl, p1))
            cur_x = next_x
            cur_y = next_y

    if not segments:
        return []

    # Chain segments into closed contours.
    # Reversing each Y-flipped contour restores TrueType CW outer / CCW hole winding.
    by_start: dict[tuple[int, int], list[int]] = {}
    for idx, (p0, _, _) in enumerate(segments):
        by_start.setdefault(p0, []).append(idx)

    used = [False] * len(segments)
    contours: list[list[tuple[int, int, bool]]] = []

    for start_idx in range(len(segments)):
        if used[start_idx]:
            continue
        chain: list[tuple[tuple[int, int], tuple[int, int] | None, tuple[int, int]]] = []
        idx = start_idx
        while idx is not None and not used[idx]:
            used[idx] = True
            seg = segments[idx]
            chain.append(seg)
            next_candidates = by_start.get(seg[2])
            nxt = None
            if next_candidates:
                for cand in next_candidates:
                    if not used[cand]:
                        nxt = cand
                        break
            idx = nxt

        # Reverse contour so Y-up winding matches TrueType (CW outer, CCW holes).
        pts: list[tuple[int, int, bool]] = []
        for p0, ctrl, p1 in reversed(chain):
            pts.append((p1[0], p1[1], True))
            if ctrl is not None:
                pts.append((ctrl[0], ctrl[1], False))
        if len(pts) >= 3:
            contours.append(pts)

    return contours


def parse_define_font2_or_3(
    tag_code: int, payload: bytes, swf_version: int
) -> ExtractedFont | None:
    """Parse DefineFont2 (48) or DefineFont3 (75) into an ExtractedFont."""
    if tag_code not in (48, 75) or len(payload) < 8:
        return None
    font_id = struct.unpack_from("<H", payload, 0)[0]
    flags = payload[2]
    # language_code = payload[3]
    name_len = payload[4]
    offset = 5 + name_len
    if offset + 2 > len(payload):
        return None
    encoding = "utf-8" if swf_version >= 6 else "cp1252"
    font_name = payload[5:offset].decode(encoding, errors="replace").split("\0", 1)[0].strip()
    if not font_name:
        return None

    glyph_count = struct.unpack_from("<H", payload, offset)[0]
    offset += 2
    if glyph_count == 0 or glyph_count > 16384:
        return None

    wide_offsets = bool(flags & 0x08)
    wide_codes = bool(flags & 0x04)
    has_layout = bool(flags & 0x80)
    italic = bool(flags & 0x02)
    bold = bool(flags & 0x01)

    # DefineFont3 uses 20480 EM units; divide by 10 -> 2048 unitsPerEm.
    # DefineFont2 uses 1024 EM units; keep 1024 unitsPerEm.
    scale_div = 10 if tag_code == 75 else 1
    units_per_em = 2048 if tag_code == 75 else 1024

    offset_table_start = offset
    entry_fmt = "<I" if wide_offsets else "<H"
    entry_size = 4 if wide_offsets else 2
    code_table_offset_pos = offset_table_start + glyph_count * entry_size
    if code_table_offset_pos + entry_size > len(payload):
        return None

    glyph_offsets = [
        struct.unpack_from(entry_fmt, payload, offset_table_start + i * entry_size)[0]
        for i in range(glyph_count)
    ]
    code_table_offset = struct.unpack_from(entry_fmt, payload, code_table_offset_pos)[0]
    code_table_start = offset_table_start + code_table_offset
    code_size = 2 if wide_codes else 1
    code_table_end = code_table_start + glyph_count * code_size
    if code_table_start < code_table_offset_pos + entry_size or code_table_end > len(payload):
        return None

    codes = [
        int.from_bytes(payload[pos : pos + code_size], "little")
        for pos in range(code_table_start, code_table_end, code_size)
    ]

    ascent = round(units_per_em * 0.8)
    descent = -round(units_per_em * 0.2)
    leading = 0
    advances: list[int] | None = None

    if has_layout and code_table_end + 6 <= len(payload):
        raw_ascent, raw_descent, raw_leading = struct.unpack_from("<hhh", payload, code_table_end)
        adv_start = code_table_end + 6
        adv_end = adv_start + glyph_count * 2
        if adv_end <= len(payload):
            ascent = max(1, round(raw_ascent / scale_div))
            descent = -max(0, round(raw_descent / scale_div))
            leading = round(raw_leading / scale_div)
            advances = [
                max(0, round(struct.unpack_from("<h", payload, adv_start + i * 2)[0] / scale_div))
                for i in range(glyph_count)
            ]

    glyphs: dict[int, ExtractedGlyph] = {}
    for i in range(glyph_count):
        cp = codes[i]
        if cp <= 0 or cp > 0xFFFF:
            continue
        g_start = offset_table_start + glyph_offsets[i]
        g_end = (
            offset_table_start + glyph_offsets[i + 1]
            if i + 1 < glyph_count
            else code_table_start
        )
        if g_start < code_table_offset_pos + entry_size or g_end > code_table_start or g_start > g_end:
            continue
        contours = _parse_font_shape(payload, g_start, g_end, scale_div)
        if advances is not None:
            adv = advances[i]
        elif contours:
            max_x = max(pt[0] for c in contours for pt in c)
            min_x = min(pt[0] for c in contours for pt in c)
            adv = max(round(units_per_em * 0.25), max_x + max(0, min_x))
        else:
            adv = round(units_per_em * 0.28)
        glyphs[cp] = ExtractedGlyph(codepoint=cp, contours=contours, advance=adv)

    if not glyphs:
        return None

    return ExtractedFont(
        font_id=font_id,
        name=font_name,
        units_per_em=units_per_em,
        ascent=ascent,
        descent=descent,
        leading=leading,
        bold=bold,
        italic=italic,
        has_layout=has_layout,
        glyphs=glyphs,
    )


def _sfnt_checksum(data: bytes) -> int:
    padded = data + b"\0" * ((-len(data)) & 3)
    total = 0
    for (val,) in struct.iter_unpack(">I", padded):
        total = (total + val) & 0xFFFFFFFF
    return total


def _encode_glyf_entry(contours: list[list[tuple[int, int, bool]]]) -> tuple[bytes, int, int, int, int]:
    if not contours:
        return b"", 0, 0, 0, 0
    xs = [pt[0] for c in contours for pt in c]
    ys = [pt[1] for c in contours for pt in c]
    xmin, xmax = min(xs), max(xs)
    ymin, ymax = min(ys), max(ys)

    end_pts = []
    total = 0
    for c in contours:
        total += len(c)
        end_pts.append(total - 1)

    out = bytearray(struct.pack(">hhhhh", len(contours), xmin, ymin, xmax, ymax))
    for ep in end_pts:
        out.extend(struct.pack(">H", ep))
    out.extend(struct.pack(">H", 0))  # instructionLength = 0

    flags = bytearray()
    x_deltas = bytearray()
    y_deltas = bytearray()
    prev_x = 0
    prev_y = 0
    for c in contours:
        for x, y, on_curve in c:
            flags.append(1 if on_curve else 0)
            x_deltas.extend(struct.pack(">h", x - prev_x))
            y_deltas.extend(struct.pack(">h", y - prev_y))
            prev_x = x
            prev_y = y

    out.extend(flags)
    out.extend(x_deltas)
    out.extend(y_deltas)
    while len(out) & 3:
        out.append(0)
    return bytes(out), xmin, ymin, xmax, ymax


def _build_cmap_format4(codepoint_to_gid: dict[int, int]) -> bytes:
    """Build a Windows Unicode BMP (platform 3, encoding 1) format 4 cmap table."""
    sorted_cps = sorted(cp for cp in codepoint_to_gid if 0 <= cp <= 0xFFFE)
    segments: list[tuple[int, int, int]] = []  # (start, end, idDelta)
    if sorted_cps:
        seg_start = sorted_cps[0]
        prev_cp = sorted_cps[0]
        prev_gid = codepoint_to_gid[prev_cp]
        delta = (prev_gid - prev_cp) & 0xFFFF
        for cp in sorted_cps[1:]:
            gid = codepoint_to_gid[cp]
            cur_delta = (gid - cp) & 0xFFFF
            if cp == prev_cp + 1 and cur_delta == delta:
                prev_cp = cp
            else:
                segments.append((seg_start, prev_cp, delta))
                seg_start = cp
                prev_cp = cp
                delta = cur_delta
        segments.append((seg_start, prev_cp, delta))
    segments.append((0xFFFF, 0xFFFF, 1))

    seg_count = len(segments)
    seg_count_x2 = seg_count * 2
    search_range = 2 * (1 << (seg_count.bit_length() - 1))
    entry_selector = seg_count.bit_length() - 1
    range_shift = seg_count_x2 - search_range

    subtable = bytearray(
        struct.pack(
            ">HHHHHHH",
            4,  # format
            0,  # length placeholder
            0,  # language
            seg_count_x2,
            search_range,
            entry_selector,
            range_shift,
        )
    )
    for _, end_c, _ in segments:
        subtable.extend(struct.pack(">H", end_c))
    subtable.extend(struct.pack(">H", 0))  # reservedPad
    for start_c, _, _ in segments:
        subtable.extend(struct.pack(">H", start_c))
    for _, _, id_delta in segments:
        subtable.extend(struct.pack(">H", id_delta))
    for _ in segments:
        subtable.extend(struct.pack(">H", 0))  # idRangeOffset

    struct.pack_into(">H", subtable, 2, len(subtable))

    header = struct.pack(">HH", 0, 1) + struct.pack(">HHI", 3, 1, 12)
    return header + bytes(subtable)


def _build_name_table(font: ExtractedFont) -> bytes:
    subfamily = "Bold Italic" if (font.bold and font.italic) else ("Bold" if font.bold else ("Italic" if font.italic else "Regular"))
    full_name = f"{font.name} {subfamily}" if subfamily != "Regular" else font.name
    ps_name = re.sub(r"[^A-Za-z0-9_-]", "", font.name) or "SWFFont"
    records = [
        (1, font.name),
        (2, subfamily),
        (3, f"Flash3DS:{ps_name}"),
        (4, full_name),
        (5, "Version 1.0"),
        (6, ps_name),
    ]
    string_data = bytearray()
    entry_bytes = bytearray()
    for name_id, text in records:
        encoded = text.encode("utf-16-be")
        entry_bytes.extend(
            struct.pack(">HHHHHH", 3, 1, 0x0409, name_id, len(encoded), len(string_data))
        )
        string_data.extend(encoded)
    header = struct.pack(">HHH", 0, len(records), 6 + len(entry_bytes))
    return header + bytes(entry_bytes) + bytes(string_data)


def build_ttf_bytes(font: ExtractedFont) -> bytes:
    """Compile an ExtractedFont into a valid TrueType (.ttf) binary."""
    max_coord = max(abs(font.ascent), abs(font.descent), abs(font.leading), 1)
    for g in font.glyphs.values():
        max_coord = max(max_coord, abs(g.advance))
        for c in g.contours:
            for x, y, _ in c:
                max_coord = max(max_coord, abs(x), abs(y))

    coord_scale = 1.0
    if font.units_per_em > 16384:
        coord_scale = min(coord_scale, 1024.0 / font.units_per_em)
    if max_coord * coord_scale > 16000:
        coord_scale = min(coord_scale, 16000.0 / max_coord)

    def _s(v: int) -> int:
        return max(-16384, min(16384, round(v * coord_scale)))

    upem = max(16, round(font.units_per_em * coord_scale))
    scaled_ascent = _s(font.ascent)
    scaled_descent = _s(font.descent)
    scaled_leading = _s(font.leading)

    # Glyph 0 = .notdef (empty box), followed by sorted codepoints
    notdef_adv = round(upem * 0.5)
    notdef_box = [
        [
            (round(upem * 0.05), 0, True),
            (round(upem * 0.05), round(upem * 0.7), True),
            (round(upem * 0.45), round(upem * 0.7), True),
            (round(upem * 0.45), 0, True),
        ]
    ]

    sorted_cps = sorted(font.glyphs.keys())
    glyph_records: list[tuple[list[list[tuple[int, int, bool]]], int]] = [(notdef_box, notdef_adv)]
    cp_to_gid: dict[int, int] = {}
    for idx, cp in enumerate(sorted_cps, start=1):
        g = font.glyphs[cp]
        scaled_contours = [
            [(_s(x), _s(y), on_curve) for x, y, on_curve in c]
            for c in g.contours
        ]
        glyph_records.append((scaled_contours, max(0, _s(g.advance))))
        cp_to_gid[cp] = idx

    # Ensure space (0x20) exists so line layout never fails
    if 0x20 not in cp_to_gid:
        cp_to_gid[0x20] = len(glyph_records)
        glyph_records.append(([], round(upem * 0.28)))

    num_glyphs = len(glyph_records)
    glyf_buf = bytearray()
    loca_offsets: list[int] = []
    hmtx_buf = bytearray()

    global_xmin = 0
    global_ymin = scaled_descent
    global_xmax = upem
    global_ymax = scaled_ascent
    max_points = 4
    max_contours = 1
    max_adv = notdef_adv

    for contours, adv in glyph_records:
        loca_offsets.append(len(glyf_buf))
        entry, xmin, ymin, xmax, ymax = _encode_glyf_entry(contours)
        glyf_buf.extend(entry)
        hmtx_buf.extend(struct.pack(">Hh", max(0, min(0xFFFF, adv)), xmin))
        max_adv = max(max_adv, adv)
        if contours:
            global_xmin = min(global_xmin, xmin)
            global_ymin = min(global_ymin, ymin)
            global_xmax = max(global_xmax, xmax)
            global_ymax = max(global_ymax, ymax)
            pt_count = sum(len(c) for c in contours)
            max_points = max(max_points, pt_count)
            max_contours = max(max_contours, len(contours))

    loca_offsets.append(len(glyf_buf))
    loca_buf = b"".join(struct.pack(">I", off) for off in loca_offsets)

    ascent = max(scaled_ascent, global_ymax, 1)
    descent = min(scaled_descent, global_ymin, 0)
    mac_style = (1 if font.bold else 0) | (2 if font.italic else 0)

    head_buf = bytearray(
        struct.pack(
            ">IIIIHHqqhhhhHHhhh",
            0x00010000,  # version
            0x00010000,  # fontRevision
            0,           # checkSumAdjustment
            0x5F0F3CF5,  # magicNumber
            0x000B,      # flags
            upem,
            0, 0,        # created, modified
            global_xmin, global_ymin, global_xmax, global_ymax,
            mac_style,
            8,           # lowestRecPPEM
            2,           # fontDirectionHint
            1,           # indexToLocFormat (long)
            0,           # glyphDataFormat
        )
    )

    hhea_buf = struct.pack(
        ">IhhhHhhhhhhhhhhhh",
        0x00010000,
        ascent,
        descent,
        scaled_leading,
        max_adv,
        global_xmin,
        0,
        0,
        1, 0, 0,
        0, 0, 0, 0,
        0,
        num_glyphs,
    )

    maxp_buf = struct.pack(
        ">IH" + "H" * 13,
        0x00010000,
        num_glyphs,
        max_points,
        max_contours,
        0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
    )

    fs_selection = (0x20 if font.bold else 0) | (0x01 if font.italic else 0) | (0x40 if not (font.bold or font.italic) else 0)
    os2_buf = struct.pack(
        ">HhHHhhhhh" + "h" * 6 + "10s" + "IIII" + "4s" + "HHH" + "hhhHH",
        1,  # version 1
        round(upem * 0.5),
        700 if font.bold else 400,
        5,  # widthClass normal
        0,  # fsType installable
        round(upem * 0.65), round(upem * 0.6), 0, round(upem * 0.14),
        round(upem * 0.65), round(upem * 0.6), 0, round(upem * 0.45),
        round(upem * 0.05), round(upem * 0.25),
        b"\0" * 10,
        0x00000003, 0, 0, 0,
        b"F3DS",
        fs_selection,
        min(cp_to_gid.keys()),
        max(cp_to_gid.keys()),
        ascent,
        descent,
        scaled_leading,
        ascent,
        abs(descent),
    )

    post_buf = struct.pack(">IIhhIIIII", 0x00030000, 0, -50, 50, 0, 0, 0, 0, 0)
    cmap_buf = _build_cmap_format4(cp_to_gid)
    name_buf = _build_name_table(font)

    tables = {
        b"OS/2": os2_buf,
        b"cmap": cmap_buf,
        b"glyf": bytes(glyf_buf),
        b"head": bytes(head_buf),
        b"hhea": hhea_buf,
        b"hmtx": bytes(hmtx_buf),
        b"loca": loca_buf,
        b"maxp": maxp_buf,
        b"name": name_buf,
        b"post": post_buf,
    }

    num_tables = len(tables)
    entry_selector = num_tables.bit_length() - 1
    search_range = (1 << entry_selector) * 16
    range_shift = num_tables * 16 - search_range

    header = struct.pack(">IHHHH", 0x00010000, num_tables, search_range, entry_selector, range_shift)
    offset = 12 + num_tables * 16
    directory = bytearray()
    body = bytearray()
    head_offset = 0

    for tag in sorted(tables.keys()):
        data = tables[tag]
        csum = _sfnt_checksum(data)
        directory.extend(struct.pack(">4sIII", tag, csum, offset, len(data)))
        if tag == b"head":
            head_offset = offset
        body.extend(data)
        pad = (-len(data)) & 3
        if pad:
            body.extend(b"\0" * pad)
        offset += len(data) + pad

    font_bytes = bytearray(header + directory + body)
    total_csum = _sfnt_checksum(bytes(font_bytes))
    struct.pack_into(">I", font_bytes, head_offset + 8, (0xB1B0AFBA - total_csum) & 0xFFFFFFFF)
    return bytes(font_bytes)


def _safe_font_filename(name: str) -> str:
    stem = re.sub(r"[^A-Za-z0-9_-]", "_", name).strip("_")
    return (stem or "font")[:64]


def extract_embedded_fonts(
    records: list[tuple[int, bytes]],
    swf_version: int,
    output_dir: Path,
    overwrite: bool = False,
) -> dict[str, Path]:
    """Extract embedded DefineFont2/3 fonts from SWF tag records into TTF files.

    Multiple DefineFont tags sharing the same family name are merged so the
    resulting TTF contains all embedded glyphs (preferring entries with layout).
    """
    merged: dict[str, ExtractedFont] = {}
    for tag_code, payload in records:
        if tag_code not in (48, 75):
            continue
        parsed = parse_define_font2_or_3(tag_code, payload, swf_version)
        if parsed is None:
            continue
        key = parsed.name.casefold()
        existing = merged.get(key)
        if existing is None:
            merged[key] = parsed
            continue
        # Merge glyphs; prefer layout metrics when available.
        for cp, glyph in parsed.glyphs.items():
            if cp not in existing.glyphs or (parsed.has_layout and not existing.has_layout):
                existing.glyphs[cp] = glyph
        if parsed.has_layout and not existing.has_layout:
            existing.ascent = parsed.ascent
            existing.descent = parsed.descent
            existing.leading = parsed.leading
            existing.has_layout = True

    if not merged:
        return {}

    output_dir.mkdir(parents=True, exist_ok=True)
    written: dict[str, Path] = {}
    for font in merged.values():
        dest = output_dir / f"{_safe_font_filename(font.name)}.ttf"
        if dest.exists() and not overwrite:
            written[font.name] = dest
            continue
        dest.write_bytes(build_ttf_bytes(font))
        written[font.name] = dest
    return written
