"""Build an mkbcfnt character whitelist from SWF text."""

from pathlib import Path
import unicodedata


def font_codepoints_from_text(text: str) -> list[int]:
    codepoints = set(range(32, 127))
    codepoints.update(range(160, 256))
    for character in text:
        codepoint = ord(character)
        if codepoint > 0xFFFF:
            continue
        if character.isalnum() or unicodedata.category(character)[0] in "MPS":
            codepoints.add(codepoint)
    return sorted(codepoints)


def font_codepoints_from_bytes(data: bytes) -> list[int]:
    return font_codepoints_from_text(data.decode("utf-8", errors="ignore"))


def write_font_whitelist(text: str, output: Path) -> None:
    values = " ".join(str(codepoint) for codepoint in font_codepoints_from_text(text))
    output.write_text(values, encoding="ascii")
