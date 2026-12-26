"""ABC (AVM2) parser, opcode inspector, and F3D2 container exporter for Flash3DS."""

from __future__ import annotations

import json
import lzma
import struct
import sys
import zlib
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Tuple

F3D2_MAGIC = b"F3D2"
F3D2_VERSION = 1

TAG_END = 0
TAG_FILE_ATTRIBUTES = 69
TAG_DO_ABC_RAW = 72
TAG_SYMBOL_CLASS = 76
TAG_DO_ABC = 82
TAG_DEFINE_BINARY_DATA = 87

# AVM2 opcode table: opcode -> (name, operand_format)
# Format characters:
#   u = u30, s = s24, b = u8, c = s32(u30), d = u30 + u30, l = lookupswitch
OPCODES: Dict[int, Tuple[str, str]] = {
    0x01: ("bkpt", ""),
    0x02: ("nop", ""),
    0x03: ("throw", ""),
    0x04: ("getsuper", "u"),
    0x05: ("setsuper", "u"),
    0x06: ("dxns", "u"),
    0x07: ("dxnslate", ""),
    0x08: ("kill", "u"),
    0x09: ("label", ""),
    0x0C: ("ifnlt", "s"),
    0x0D: ("ifnle", "s"),
    0x0E: ("ifngt", "s"),
    0x0F: ("ifnge", "s"),
    0x10: ("jump", "s"),
    0x11: ("iftrue", "s"),
    0x12: ("iffalse", "s"),
    0x13: ("ifeq", "s"),
    0x14: ("ifne", "s"),
    0x15: ("iflt", "s"),
    0x16: ("ifle", "s"),
    0x17: ("ifgt", "s"),
    0x18: ("ifge", "s"),
    0x19: ("ifstricteq", "s"),
    0x1A: ("ifstrictne", "s"),
    0x1B: ("lookupswitch", "l"),
    0x1C: ("pushwith", ""),
    0x1D: ("popscope", ""),
    0x1E: ("nextname", ""),
    0x1F: ("hasnext", ""),
    0x20: ("pushnull", ""),
    0x21: ("pushundefined", ""),
    0x23: ("nextvalue", ""),
    0x24: ("pushbyte", "b"),
    0x25: ("pushshort", "u"),
    0x26: ("pushtrue", ""),
    0x27: ("pushfalse", ""),
    0x28: ("pushnan", ""),
    0x29: ("pop", ""),
    0x2A: ("dup", ""),
    0x2B: ("swap", ""),
    0x2C: ("pushstring", "u"),
    0x2D: ("pushint", "u"),
    0x2E: ("pushuint", "u"),
    0x2F: ("pushdouble", "u"),
    0x30: ("pushscope", ""),
    0x31: ("pushnamespace", "u"),
    0x32: ("hasnext2", "d"),
    0x35: ("li8", ""),
    0x36: ("li16", ""),
    0x37: ("li32", ""),
    0x38: ("lf32", ""),
    0x39: ("lf64", ""),
    0x3A: ("si8", ""),
    0x3B: ("si16", ""),
    0x3C: ("si32", ""),
    0x3D: ("sf32", ""),
    0x3E: ("sf64", ""),
    0x40: ("newfunction", "u"),
    0x41: ("call", "u"),
    0x42: ("construct", "u"),
    0x43: ("callmethod", "d"),
    0x44: ("callstatic", "d"),
    0x45: ("callsuper", "d"),
    0x46: ("callproperty", "d"),
    0x47: ("returnvoid", ""),
    0x48: ("returnvalue", ""),
    0x49: ("constructsuper", "u"),
    0x4A: ("constructprop", "d"),
    0x4C: ("callproplex", "d"),
    0x4E: ("callsupervoid", "d"),
    0x4F: ("callpropvoid", "d"),
    0x50: ("sxi1", ""),
    0x51: ("sxi8", ""),
    0x52: ("sxi16", ""),
    0x53: ("applytype", "u"),
    0x55: ("newobject", "u"),
    0x56: ("newarray", "u"),
    0x57: ("newactivation", ""),
    0x58: ("newclass", "u"),
    0x59: ("getdescendants", "u"),
    0x5A: ("newcatch", "u"),
    0x5D: ("findpropstrict", "u"),
    0x5E: ("findproperty", "u"),
    0x5F: ("finddef", "u"),
    0x60: ("getlex", "u"),
    0x61: ("setproperty", "u"),
    0x62: ("getlocal", "u"),
    0x63: ("setlocal", "u"),
    0x64: ("getglobalscope", ""),
    0x65: ("getscopeobject", "b"),
    0x66: ("getproperty", "u"),
    0x67: ("getouterscope", "u"),
    0x68: ("initproperty", "u"),
    0x6A: ("deleteproperty", "u"),
    0x6C: ("getslot", "u"),
    0x6D: ("setslot", "u"),
    0x6E: ("getglobalslot", "u"),
    0x6F: ("setglobalslot", "u"),
    0x70: ("convert_s", ""),
    0x71: ("esc_xelem", ""),
    0x72: ("esc_xattr", ""),
    0x73: ("convert_i", ""),
    0x74: ("convert_u", ""),
    0x75: ("convert_d", ""),
    0x76: ("convert_b", ""),
    0x77: ("convert_o", ""),
    0x78: ("checkfilter", ""),
    0x80: ("coerce", "u"),
    0x81: ("coerce_b", ""),
    0x82: ("coerce_a", ""),
    0x83: ("coerce_i", ""),
    0x84: ("coerce_d", ""),
    0x85: ("coerce_s", ""),
    0x86: ("astype", "u"),
    0x87: ("astypelate", ""),
    0x88: ("coerce_u", ""),
    0x89: ("coerce_o", ""),
    0x90: ("negate", ""),
    0x91: ("increment", ""),
    0x92: ("inclocal", "u"),
    0x93: ("decrement", ""),
    0x94: ("declocal", "u"),
    0x95: ("typeof", ""),
    0x96: ("not", ""),
    0x97: ("bitnot", ""),
    0xA0: ("add", ""),
    0xA1: ("subtract", ""),
    0xA2: ("multiply", ""),
    0xA3: ("divide", ""),
    0xA4: ("modulo", ""),
    0xA5: ("lshift", ""),
    0xA6: ("rshift", ""),
    0xA7: ("urshift", ""),
    0xA8: ("bitand", ""),
    0xA9: ("bitor", ""),
    0xAA: ("bitxor", ""),
    0xAB: ("equals", ""),
    0xAC: ("strictequals", ""),
    0xAD: ("lessthan", ""),
    0xAE: ("lessequals", ""),
    0xAF: ("greaterthan", ""),
    0xB0: ("greaterequals", ""),
    0xB1: ("instanceof", ""),
    0xB2: ("istype", "u"),
    0xB3: ("istypelate", ""),
    0xB4: ("in", ""),
    0xC0: ("increment_i", ""),
    0xC1: ("decrement_i", ""),
    0xC2: ("inclocal_i", "u"),
    0xC3: ("declocal_i", "u"),
    0xC4: ("negate_i", ""),
    0xC5: ("add_i", ""),
    0xC6: ("subtract_i", ""),
    0xC7: ("multiply_i", ""),
    0xD0: ("getlocal_0", ""),
    0xD1: ("getlocal_1", ""),
    0xD2: ("getlocal_2", ""),
    0xD3: ("getlocal_3", ""),
    0xD4: ("setlocal_0", ""),
    0xD5: ("setlocal_1", ""),
    0xD6: ("setlocal_2", ""),
    0xD7: ("setlocal_3", ""),
    0xEF: ("debug", "debug"),
    0xF0: ("debugline", "u"),
    0xF1: ("debugfile", "u"),
    0xF2: ("bkptline", "u"),
}


@dataclass
class SwfAbcBlock:
    name: str
    flags: int
    data: bytes


@dataclass
class SwfBinaryData:
    character_id: int
    data: bytes


@dataclass
class SwfAvm2Package:
    swf_version: int
    is_as3: bool
    width: int
    height: int
    frame_rate: float
    frame_count: int
    abc_blocks: List[SwfAbcBlock] = field(default_factory=list)
    symbol_classes: List[Tuple[int, str]] = field(default_factory=list)
    binary_data: List[SwfBinaryData] = field(default_factory=list)


def _read_u30(buf: bytes, pos: int) -> Tuple[int, int]:
    val = 0
    shift = 0
    for _ in range(5):
        if pos >= len(buf):
            raise ValueError("Truncated u30 in ABC")
        b = buf[pos]
        pos += 1
        val |= (b & 0x7F) << shift
        if not (b & 0x80):
            return val, pos
        shift += 7
    return val, pos


def _read_s24(buf: bytes, pos: int) -> Tuple[int, int]:
    if pos + 3 > len(buf):
        raise ValueError("Truncated s24 in ABC")
    v = buf[pos] | (buf[pos + 1] << 8) | (buf[pos + 2] << 16)
    if v & 0x800000:
        v -= 0x1000000
    return v, pos + 3


def decompress_swf(data: bytes) -> Tuple[int, bytes]:
    if len(data) < 8:
        raise ValueError("SWF file too small")
    sig = data[:3]
    version = data[3]
    if sig == b"FWS":
        return version, data[8:]
    if sig == b"CWS":
        return version, zlib.decompress(data[8:])
    if sig == b"ZWS":
        uncomp_len = struct.unpack_from("<I", data, 4)[0] - 8
        props = data[12:17]
        alone = props + struct.pack("<Q", uncomp_len) + data[17:]
        return version, lzma.decompress(alone)
    raise ValueError(f"Unknown SWF signature: {sig!r}")


def extract_avm2_from_swf(swf_path: Path) -> SwfAvm2Package:
    data = swf_path.read_bytes()
    version, body = decompress_swf(data)

    nbits = body[0] >> 3
    rect_bytes = (5 + 4 * nbits + 7) // 8
    bits = "".join(f"{b:08b}" for b in body[:rect_bytes])

    def sbits(s: str) -> int:
        v = int(s, 2)
        if s and s[0] == "1":
            v -= 1 << len(s)
        return v

    xmin = sbits(bits[5 : 5 + nbits]) / 20.0
    xmax = sbits(bits[5 + nbits : 5 + 2 * nbits]) / 20.0
    ymin = sbits(bits[5 + 2 * nbits : 5 + 3 * nbits]) / 20.0
    ymax = sbits(bits[5 + 3 * nbits : 5 + 4 * nbits]) / 20.0
    frame_rate = struct.unpack_from("<H", body, rect_bytes)[0] / 256.0
    frame_count = struct.unpack_from("<H", body, rect_bytes + 2)[0]
    pos = rect_bytes + 4

    pkg = SwfAvm2Package(
        swf_version=version,
        is_as3=False,
        width=int(round(xmax - xmin)),
        height=int(round(ymax - ymin)),
        frame_rate=frame_rate,
        frame_count=frame_count,
    )

    while pos + 2 <= len(body):
        th = struct.unpack_from("<H", body, pos)[0]
        pos += 2
        tt = th >> 6
        tl = th & 0x3F
        if tl == 0x3F:
            if pos + 4 > len(body):
                break
            tl = struct.unpack_from("<I", body, pos)[0]
            pos += 4
        tag_end = pos + tl
        if tt == TAG_END:
            break
        if tt == TAG_FILE_ATTRIBUTES and tl >= 4:
            flags = struct.unpack_from("<I", body, pos)[0]
            if flags & 0x08:
                pkg.is_as3 = True
        elif tt == TAG_DO_ABC_RAW:
            pkg.abc_blocks.append(SwfAbcBlock(name="", flags=0, data=body[pos:tag_end]))
            pkg.is_as3 = True
        elif tt == TAG_DO_ABC and tl >= 5:
            flags = struct.unpack_from("<I", body, pos)[0]
            p = pos + 4
            nul = body.index(b"\x00", p, tag_end)
            name = body[p:nul].decode("utf-8", "replace")
            pkg.abc_blocks.append(SwfAbcBlock(name=name, flags=flags, data=body[nul + 1 : tag_end]))
            pkg.is_as3 = True
        elif tt == TAG_SYMBOL_CLASS and tl >= 2:
            count = struct.unpack_from("<H", body, pos)[0]
            p = pos + 2
            for _ in range(count):
                if p + 2 > tag_end:
                    break
                cid = struct.unpack_from("<H", body, p)[0]
                p += 2
                nul = body.index(b"\x00", p, tag_end)
                sym = body[p:nul].decode("utf-8", "replace")
                p = nul + 1
                pkg.symbol_classes.append((cid, sym))
        elif tt == TAG_DEFINE_BINARY_DATA and tl >= 6:
            cid = struct.unpack_from("<H", body, pos)[0]
            pkg.binary_data.append(SwfBinaryData(character_id=cid, data=body[pos + 6 : tag_end]))
        pos = tag_end

    return pkg


def write_f3d2(pkg: SwfAvm2Package, out_path: Path) -> int:
    """Write an F3D2 binary container for Flash3DS AVM2 runtime."""
    buf = bytearray()
    buf += F3D2_MAGIC
    buf += struct.pack(
        "<HHIIfIIII",
        F3D2_VERSION,
        pkg.swf_version,
        pkg.width,
        pkg.height,
        float(pkg.frame_rate),
        pkg.frame_count,
        len(pkg.abc_blocks),
        len(pkg.symbol_classes),
        len(pkg.binary_data),
    )
    for blk in pkg.abc_blocks:
        name_b = blk.name.encode("utf-8")
        buf += struct.pack("<IHI", blk.flags, len(name_b), len(blk.data))
        buf += name_b
        buf += blk.data
    for cid, sym in pkg.symbol_classes:
        sym_b = sym.encode("utf-8")
        buf += struct.pack("<HH", cid, len(sym_b))
        buf += sym_b
    for bd in pkg.binary_data:
        buf += struct.pack("<HI", bd.character_id, len(bd.data))
        buf += bd.data
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(bytes(buf))
    return len(buf)


def _skip_traits(abc: bytes, p: int) -> int:
    trait_count, p = _read_u30(abc, p)
    for _ in range(trait_count):
        _, p = _read_u30(abc, p)  # name
        kind_byte = abc[p]
        p += 1
        kind = kind_byte & 0x0F
        attr = kind_byte >> 4
        if kind in (0, 6):  # slot, const
            _, p = _read_u30(abc, p)
            _, p = _read_u30(abc, p)
            vindex, p = _read_u30(abc, p)
            if vindex != 0:
                p += 1
        elif kind in (1, 2, 3):  # method, getter, setter
            _, p = _read_u30(abc, p)
            _, p = _read_u30(abc, p)
        elif kind == 4:  # class
            _, p = _read_u30(abc, p)
            _, p = _read_u30(abc, p)
        elif kind == 5:  # function
            _, p = _read_u30(abc, p)
            _, p = _read_u30(abc, p)
        else:
            raise ValueError(f"Unknown trait kind: {kind}")
        if attr & 0x04:  # ATTR_Metadata
            mc, p = _read_u30(abc, p)
            for _ in range(mc):
                _, p = _read_u30(abc, p)
    return p


def analyze_abc(abc: bytes) -> dict:
    p = 0
    minor, major = struct.unpack_from("<HH", abc, p)
    p += 4

    int_count, p = _read_u30(abc, p)
    for _ in range(max(0, int_count - 1)):
        _, p = _read_u30(abc, p)
    uint_count, p = _read_u30(abc, p)
    for _ in range(max(0, uint_count - 1)):
        _, p = _read_u30(abc, p)
    dbl_count, p = _read_u30(abc, p)
    p += max(0, dbl_count - 1) * 8

    str_count, p = _read_u30(abc, p)
    strings = [""]
    for _ in range(max(0, str_count - 1)):
        ln, p = _read_u30(abc, p)
        strings.append(abc[p : p + ln].decode("utf-8", "replace"))
        p += ln

    ns_count, p = _read_u30(abc, p)
    for _ in range(max(0, ns_count - 1)):
        p += 1
        _, p = _read_u30(abc, p)

    nsset_count, p = _read_u30(abc, p)
    for _ in range(max(0, nsset_count - 1)):
        cnt, p = _read_u30(abc, p)
        for _ in range(cnt):
            _, p = _read_u30(abc, p)

    mn_count, p = _read_u30(abc, p)
    for _ in range(max(0, mn_count - 1)):
        kind = abc[p]
        p += 1
        if kind in (0x07, 0x0D):  # QName, QNameA
            _, p = _read_u30(abc, p)
            _, p = _read_u30(abc, p)
        elif kind in (0x0F, 0x10):  # RTQName, RTQNameA
            _, p = _read_u30(abc, p)
        elif kind in (0x11, 0x12):  # RTQNameL, RTQNameLA
            pass
        elif kind in (0x09, 0x0E):  # Multiname, MultinameA
            _, p = _read_u30(abc, p)
            _, p = _read_u30(abc, p)
        elif kind in (0x1B, 0x1C):  # MultinameL, MultinameLA
            _, p = _read_u30(abc, p)
        elif kind == 0x1D:  # TypeName
            _, p = _read_u30(abc, p)
            pc, p = _read_u30(abc, p)
            for _ in range(pc):
                _, p = _read_u30(abc, p)
        else:
            raise ValueError(f"Unknown multiname kind: 0x{kind:02x}")

    method_count, p = _read_u30(abc, p)
    for _ in range(method_count):
        param_count, p = _read_u30(abc, p)
        _, p = _read_u30(abc, p)  # return_type
        for _ in range(param_count):
            _, p = _read_u30(abc, p)
        _, p = _read_u30(abc, p)  # name
        flags = abc[p]
        p += 1
        if flags & 0x08:  # HAS_OPTIONAL
            oc, p = _read_u30(abc, p)
            for _ in range(oc):
                _, p = _read_u30(abc, p)
                p += 1
        if flags & 0x80:  # HAS_PARAM_NAMES
            for _ in range(param_count):
                _, p = _read_u30(abc, p)

    meta_count, p = _read_u30(abc, p)
    for _ in range(meta_count):
        _, p = _read_u30(abc, p)
        ic, p = _read_u30(abc, p)
        for _ in range(ic):
            _, p = _read_u30(abc, p)
            _, p = _read_u30(abc, p)

    class_count, p = _read_u30(abc, p)
    for _ in range(class_count):
        _, p = _read_u30(abc, p)  # name
        _, p = _read_u30(abc, p)  # super_name
        flags = abc[p]
        p += 1
        if flags & 0x08:  # protectedNs
            _, p = _read_u30(abc, p)
        ifc, p = _read_u30(abc, p)
        for _ in range(ifc):
            _, p = _read_u30(abc, p)
        _, p = _read_u30(abc, p)  # iinit
        p = _skip_traits(abc, p)

    for _ in range(class_count):
        _, p = _read_u30(abc, p)  # cinit
        p = _skip_traits(abc, p)

    script_count, p = _read_u30(abc, p)
    for _ in range(script_count):
        _, p = _read_u30(abc, p)  # init
        p = _skip_traits(abc, p)

    body_count, p = _read_u30(abc, p)
    op_counts: Counter = Counter()
    unknown_ops: Counter = Counter()
    exc_count_total = 0

    for _ in range(body_count):
        _, p = _read_u30(abc, p)  # method
        _, p = _read_u30(abc, p)  # max_stack
        _, p = _read_u30(abc, p)  # local_count
        _, p = _read_u30(abc, p)  # init_scope_depth
        _, p = _read_u30(abc, p)  # max_scope_depth
        code_len, p = _read_u30(abc, p)
        code = abc[p : p + code_len]
        p += code_len

        cp = 0
        while cp < len(code):
            op = code[cp]
            cp += 1
            info = OPCODES.get(op)
            if info is None:
                unknown_ops[f"0x{op:02x}"] += 1
                break
            name, fmt = info
            op_counts[name] += 1
            if fmt == "u":
                _, cp = _read_u30(code, cp)
            elif fmt == "b":
                cp += 1
            elif fmt == "s":
                _, cp = _read_s24(code, cp)
            elif fmt == "d":
                _, cp = _read_u30(code, cp)
                _, cp = _read_u30(code, cp)
            elif fmt == "l":
                _, cp = _read_s24(code, cp)
                case_count, cp = _read_u30(code, cp)
                for _ in range(case_count + 1):
                    _, cp = _read_s24(code, cp)
            elif fmt == "debug":
                cp += 1
                _, cp = _read_u30(code, cp)
                cp += 1
                _, cp = _read_u30(code, cp)

        ec, p = _read_u30(abc, p)
        exc_count_total += ec
        for _ in range(ec):
            for _ in range(5):
                _, p = _read_u30(abc, p)
        p = _skip_traits(abc, p)

    return {
        "version": f"{major}.{minor}",
        "bytes": len(abc),
        "ints": int_count,
        "uints": uint_count,
        "doubles": dbl_count,
        "strings": str_count,
        "namespaces": ns_count,
        "multinames": mn_count,
        "methods": method_count,
        "classes": class_count,
        "scripts": script_count,
        "method_bodies": body_count,
        "exceptions": exc_count_total,
        "opcodes": op_counts,
        "unknown_opcodes": unknown_ops,
        "consumed_all": p == len(abc),
    }


def main(argv: List[str]) -> int:
    if len(argv) < 2:
        print("Usage: python tools/abc_inspect.py <swf> [--export out.bin] [--json]")
        return 1
    swf_path = Path(argv[1])
    export_path: Optional[Path] = None
    as_json = "--json" in argv
    if "--export" in argv:
        idx = argv.index("--export")
        export_path = Path(argv[idx + 1])

    pkg = extract_avm2_from_swf(swf_path)
    total_ops: Counter = Counter()
    total_unknown: Counter = Counter()
    blocks = []
    for blk in pkg.abc_blocks:
        info = analyze_abc(blk.data)
        total_ops.update(info["opcodes"])
        total_unknown.update(info["unknown_opcodes"])
        blocks.append({"name": blk.name, **{k: (dict(v) if isinstance(v, Counter) else v) for k, v in info.items()}})

    if export_path is not None:
        size = write_f3d2(pkg, export_path)
        if not as_json:
            print(f"Exported F3D2: {export_path} ({size} bytes)")

    summary = {
        "file": str(swf_path),
        "swf_version": pkg.swf_version,
        "is_as3": pkg.is_as3,
        "stage": f"{pkg.width}x{pkg.height}@{pkg.frame_rate}",
        "frames": pkg.frame_count,
        "symbol_classes": len(pkg.symbol_classes),
        "binary_data": len(pkg.binary_data),
        "abc_blocks": blocks,
        "unique_opcodes": len(total_ops),
        "unknown_opcodes": dict(total_unknown),
        "opcodes": dict(total_ops.most_common()),
    }
    if as_json:
        print(json.dumps(summary, indent=2))
    else:
        print(f"{swf_path.name}: SWF v{pkg.swf_version}, {pkg.width}x{pkg.height}@{pkg.frame_rate:.1f}, {pkg.frame_count} frames")
        print(f"  Symbols: {len(pkg.symbol_classes)}, BinaryData: {len(pkg.binary_data)}, ABC blocks: {len(pkg.abc_blocks)}")
        for b in blocks:
            print(f"  ABC '{b['name']}': v{b['version']}, {b['bytes']} B, {b['classes']} classes, {b['methods']} methods, {b['method_bodies']} bodies, {b['exceptions']} try/catch, consumed_all={b['consumed_all']}")
        print(f"  Unique opcodes used: {len(total_ops)}, Unknown: {dict(total_unknown)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
