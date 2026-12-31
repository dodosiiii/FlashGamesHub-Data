#!/usr/bin/env python3
"""Standalone SWF opcode & VM coverage survey inspired by flashporter/tools/avm1/swf_survey.py.

Usage:
    python tools/swf_survey.py path/to/game.swf [--vm]
"""
from __future__ import annotations

import argparse
import collections
import lzma
import pathlib
import re
import struct
import sys
import zlib


def load_swf(path: pathlib.Path) -> tuple[int, int, int, float, int, bytes]:
    raw = path.read_bytes()
    if len(raw) < 8:
        raise ValueError("File too small to be a SWF")
    sig = raw[:3]
    version = raw[3]
    if sig == b"FWS":
        body = raw[8:]
    elif sig == b"CWS":
        body = zlib.decompress(raw[8:])
    elif sig == b"ZWS":
        # SWF LZMA: 4 bytes compressed len + 5 bytes LZMA props + stream
        props = raw[12:17]
        comp = raw[17:]
        body = lzma.LZMADecompressor(
            format=lzma.FORMAT_RAW,
            filters=[lzma._decode_filter_properties(lzma.FILTER_LZMA1, props)],
        ).decompress(comp)
    else:
        raise ValueError(f"Unknown SWF signature: {sig!r}")
    # Parse RECT
    nbits = body[0] >> 3
    total_bits = 5 + 4 * nbits
    nbytes = (total_bits + 7) // 8
    bit_val = int.from_bytes(body[:nbytes], "big") >> (nbytes * 8 - total_bits)
    mask = (1 << nbits) - 1
    ymax = (bit_val & mask) / 20.0
    ymin = ((bit_val >> nbits) & mask) / 20.0
    xmax = ((bit_val >> (2 * nbits)) & mask) / 20.0
    xmin = ((bit_val >> (3 * nbits)) & mask) / 20.0
    pos = nbytes
    frame_rate = struct.unpack_from("<H", body, pos)[0] / 256.0
    frame_count = struct.unpack_from("<H", body, pos + 2)[0]
    return version, int(xmax - xmin), int(ymax - ymin), frame_rate, frame_count, body[pos + 4 :]


def iter_tags(data: bytes):
    pos = 0
    n = len(data)
    while pos + 2 <= n:
        code_and_len = struct.unpack_from("<H", data, pos)[0]
        pos += 2
        tag_type = code_and_len >> 6
        tag_len = code_and_len & 0x3F
        if tag_len == 0x3F:
            if pos + 4 > n:
                break
            tag_len = struct.unpack_from("<I", data, pos)[0]
            pos += 4
        if pos + tag_len > n:
            break
        yield tag_type, data[pos : pos + tag_len]
        pos += tag_len
        if tag_type == 0:
            break


def scan_avm1_actions(payload: bytes, counts: collections.Counter[int]):
    pos = 0
    n = len(payload)
    while pos < n:
        op = payload[pos]
        pos += 1
        if op == 0:
            break
        counts[op] += 1
        if op >= 0x80:
            if pos + 2 > n:
                break
            length = struct.unpack_from("<H", payload, pos)[0]
            pos += 2 + length


def extract_vm_opcodes(runtime_cpp: pathlib.Path) -> set[int]:
    text = runtime_cpp.read_text(encoding="utf-8", errors="ignore")
    return {int(m, 16) for m in re.findall(r"case\s+0x([0-9A-Fa-f]{2})\s*:", text)}


def main() -> int:
    parser = argparse.ArgumentParser(description="Survey SWF opcodes and VM coverage")
    parser.add_argument("swf", type=pathlib.Path, help="Input .swf file")
    parser.add_argument("--vm", action="store_true", help="Compare AVM1 opcodes with runtime.cpp")
    args = parser.parse_args()

    version, w, h, fps, frames, tags_data = load_swf(args.swf)
    is_as3 = False
    abc_blocks = 0
    embedded_swfs = 0
    op_counts: collections.Counter[int] = collections.Counter()
    tag_counts: collections.Counter[int] = collections.Counter()

    for ttype, payload in iter_tags(tags_data):
        tag_counts[ttype] += 1
        if ttype == 69 and len(payload) >= 1 and (payload[0] & 0x08):  # FileAttributes ActionScript3
            is_as3 = True
        elif ttype in (72, 82):  # DoABC / DoABC2
            is_as3 = True
            abc_blocks += 1
        elif ttype == 87 and len(payload) >= 14:  # DefineBinaryData
            blob = payload[6:]
            if blob[:3] in (b"FWS", b"CWS", b"ZWS"):
                embedded_swfs += 1
        elif ttype == 12:  # DoAction
            scan_avm1_actions(payload, op_counts)
        elif ttype == 59 and len(payload) > 2:  # DoInitAction
            scan_avm1_actions(payload[2:], op_counts)
        elif ttype == 39:  # DefineSprite
            if len(payload) >= 4:
                for st, sp in iter_tags(payload[4:]):
                    if st == 12:
                        scan_avm1_actions(sp, op_counts)

    print(f"SWF: {args.swf.name}  v{version}  {w}x{h} @ {fps:.1f} fps  {frames} frames")
    print(f"VM : {'AVM2 (AS3)' if is_as3 else 'AVM1 (AS1/AS2)'}  (ABC blocks: {abc_blocks})")
    if embedded_swfs:
        print(f"Embedded SWFs in DefineBinaryData: {embedded_swfs}  [preloader wrapper!]")
    print(f"Tags: {sum(tag_counts.values())} total, {len(tag_counts)} unique")
    if op_counts:
        print(f"AVM1 opcodes: {len(op_counts)} unique, {sum(op_counts.values())} total occurrences")
        if args.vm:
            rt = pathlib.Path(__file__).resolve().parent.parent / "runtime" / "src" / "runtime.cpp"
            if rt.exists():
                supported = extract_vm_opcodes(rt)
                missing = sorted(op for op in op_counts if op not in supported)
                print(f"VM handlers found: {len(supported)}; missing in runtime.cpp: {len(missing)}")
                if missing:
                    for op in missing:
                        print(f"  MISSING 0x{op:02X} ({op_counts[op]}x)")
            else:
                print(f"runtime.cpp not found at {rt}", file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
