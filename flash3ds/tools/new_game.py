#!/usr/bin/env python3
"""Create a game directory from the shared Flash3DS template."""

import argparse
import re
import shutil
import sys
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
NAME_PATTERN = re.compile(r"[a-z0-9][a-z0-9_-]*\Z")


def create_game(name: str) -> Path:
    if not NAME_PATTERN.fullmatch(name):
        raise ValueError(
            "Le nom doit commencer par une lettre minuscule ou un chiffre "
            "et ne contenir que a-z, 0-9, _ ou -."
        )

    template = ROOT / "template"
    destination = ROOT / "games" / name
    if not template.is_dir():
        raise FileNotFoundError(f"Template introuvable : {template}")
    if destination.exists():
        raise FileExistsError(f"Le dossier du jeu existe déjà : {destination}")

    destination.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(template, destination)
    romfs = destination / "romfs"
    romfs.mkdir()
    config = (template / "game.ini").read_text(encoding="utf-8")
    config = config.replace("id=sample-game", f"id={name}")
    (destination / "game.ini").write_text(config, encoding="utf-8")
    (romfs / "game.ini").write_text(config, encoding="utf-8")
    return destination


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("name", help="nom court du jeu, par exemple puzzle-demo")
    args = parser.parse_args()

    try:
        destination = create_game(args.name)
    except (ValueError, FileExistsError, FileNotFoundError, OSError) as exc:
        print(f"Erreur : {exc}", file=sys.stderr)
        return 1

    print(f"Jeu créé dans : {destination}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
