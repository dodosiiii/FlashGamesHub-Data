#!/usr/bin/env python3
"""Report estimated 3DS VRAM / asset budget for Flash3DS converted games.

Inspired by flashporter/tools/texture_budget.py.
Usage:
    python flash3ds/tools/texture_budget.py [games_dir]
"""
from __future__ import annotations

import pathlib
import sys

OLD_3DS_SAFE_BYTES = 32 * 1024 * 1024  # Conservative romfs/asset budget for Old 3DS
NEW_3DS_SAFE_BYTES = 96 * 1024 * 1024


def human(n: int) -> str:
    if n >= 1024 * 1024:
        return f"{n / (1024 * 1024):.2f} MiB"
    if n >= 1024:
        return f"{n / 1024:.1f} KiB"
    return f"{n} B"


def scan_game(game_dir: pathlib.Path) -> tuple[int, int, int, int]:
    romfs = game_dir / "romfs"
    if not romfs.is_dir():
        return (0, 0, 0, 0)
    total = textures = audio = code = 0
    for f in romfs.rglob("*"):
        if not f.is_file():
            continue
        sz = f.stat().st_size
        total += sz
        ext = f.suffix.lower()
        if ext in {".t3x", ".tex", ".png", ".jpg", ".jpeg", ".bin"} and "avm2" not in f.name.lower():
            textures += sz
        elif ext in {".wav", ".mp3", ".ogg", ".bcstm", ".dspadpcm"}:
            audio += sz
        elif ext in {".bin", ".abc"} and "avm2" in f.name.lower():
            code += sz
    return (total, textures, audio, code)


def main() -> int:
    root = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(__file__).resolve().parents[1] / "games"
    if not root.is_dir():
        print(f"Games directory not found: {root}", file=sys.stderr)
        return 1
    print(f"{'Game':<16} {'Total':>10} {'Data/Tex':>10} {'Audio':>10} {'AVM2':>10}  Status")
    print("-" * 74)
    for g in sorted(p for p in root.iterdir() if p.is_dir()):
        total, tex, audio, code = scan_game(g)
        if total == 0:
            continue
        if total > NEW_3DS_SAFE_BYTES:
            status = "OVER_NEW3DS"
        elif total > OLD_3DS_SAFE_BYTES:
            status = "NEW3DS_ONLY"
        else:
            status = "OLD3DS_OK"
        print(f"{g.name:<16} {human(total):>10} {human(tex):>10} {human(audio):>10} {human(code):>10}  {status}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
