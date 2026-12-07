"""Build an mkbcfnt character whitelist from SWF text."""

from pathlib import Path
import lzma
import unicodedata
import zlib


COMMON_TYPOGRAPHIC_CODEPOINTS = (
    0x0152, 0x0153,  # Œ, œ
    0x2013, 0x2014,  # –, —
    0x2018, 0x2019,  # ‘, ’
    0x201C, 0x201D,  # “, ”
    0x2022, 0x2026,  # •, …
    0x20AC,          # €
    0x2122,          # ™
)


def font_codepoints_from_text(text: str) -> list[int]:
    codepoints = set(range(32, 127))
    codepoints.update(range(160, 256))
    codepoints.update(COMMON_TYPOGRAPHIC_CODEPOINTS)
    for character in text:
        codepoint = ord(character)
        if codepoint > 0xFFFF:
            continue
        if character.isalnum() or unicodedata.category(character)[0] in "MPS":
            codepoints.add(codepoint)
    return sorted(codepoints)


def _decompress_swf_if_needed(data: bytes) -> bytes:
    if len(data) >= 8 and data[:3] == b"CWS":
        try:
            return data[:8] + zlib.decompress(data[8:])
        except zlib.error:
            return data
    if len(data) >= 17 and data[:3] == b"ZWS":
        try:
            props_and_payload = data[12:]
            return data[:8] + lzma.decompress(
                props_and_payload[:5] + b"\xff" * 8 + props_and_payload[5:],
                format=lzma.FORMAT_ALONE,
            )
        except lzma.LZMAError:
            return data
    return data


def font_codepoints_from_bytes(data: bytes) -> list[int]:
    return font_codepoints_from_text(_decompress_swf_if_needed(data).decode("utf-8", errors="ignore"))


def write_font_whitelist(text: str, output: Path) -> None:
    values = " ".join(str(codepoint) for codepoint in font_codepoints_from_text(text))
    output.write_text(values, encoding="ascii")
