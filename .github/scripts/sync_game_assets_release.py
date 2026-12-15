#!/usr/bin/env python3
"""Sync versioned game assets from the permanent `games` GitHub Release."""

from __future__ import annotations

from datetime import datetime, timezone
import json
from pathlib import Path
import re
import urllib.error
import urllib.request


REPOSITORY = "dodosiiii/FlashGamesHub-Data"
RELEASE_TAG = "games"
RELEASE_API = f"https://api.github.com/repos/{REPOSITORY}/releases/tags/{RELEASE_TAG}"
CATALOG_PATHS = (Path("catalog.json"), Path("data/catalog.json"))
VERSION_PATTERN = re.compile(r"^v?([0-9]+(?:\.[0-9]+){0,3})$")
SHA256_PATTERN = re.compile(r"^sha256:([0-9a-fA-F]{64})$")


def fetch_release_assets() -> dict[str, dict[str, dict[str, dict]]]:
    request = urllib.request.Request(
        RELEASE_API,
        headers={
            "Accept": "application/vnd.github+json",
            "User-Agent": "FlashGamesHub-GameCatalogSync",
        },
    )
    try:
        with urllib.request.urlopen(request, timeout=30) as response:
            release = json.load(response)
    except urllib.error.HTTPError as error:
        if error.code == 404:
            print(f"Release '{RELEASE_TAG}' not created yet; game catalog unchanged.")
            return {}
        raise

    if release.get("draft"):
        raise ValueError(f"Release '{RELEASE_TAG}' must be published (not a draft).")

    assets_by_filename: dict[str, dict] = {}
    for asset in release.get("assets", []):
        name = asset.get("name")
        if isinstance(name, str):
            assets_by_filename[name] = asset

    results: dict[str, dict[str, dict[str, dict]]] = {}
    for catalog_path in CATALOG_PATHS:
        catalog = json.loads((Path(__file__).resolve().parents[2] / catalog_path).read_text(encoding="utf-8"))
        for game in catalog.get("games", []):
            game_id = game.get("id")
            if not isinstance(game_id, str) or not game_id:
                continue
            prefix = f"{game_id}-"
            for name, asset in assets_by_filename.items():
                if not name.startswith(prefix):
                    continue
                stem, dot, extension = name.rpartition(".")
                if not dot or extension not in ("3dsx", "cia"):
                    continue
                version_text = stem[len(prefix):]
                version_match = VERSION_PATTERN.fullmatch(version_text)
                if not version_match:
                    continue
                version = version_match.group(1)
                digest_match = SHA256_PATTERN.fullmatch(asset.get("digest") or "")
                size = asset.get("size")
                url = asset.get("browser_download_url")
                expected_prefix = (
                    f"https://github.com/{REPOSITORY}/releases/download/{RELEASE_TAG}/"
                )
                if (
                    not digest_match
                    or not isinstance(size, int)
                    or size <= 0
                    or size > 0xFFFFFFFF
                    or not isinstance(url, str)
                    or not url.startswith(expected_prefix)
                ):
                    raise ValueError(f"Invalid GitHub metadata for release asset {name!r}.")
                results.setdefault(game_id, {}).setdefault(version, {})[extension] = {
                    "url": url,
                    "size": size,
                    "sha256": digest_match.group(1).lower(),
                }

    return results


def version_key(version: str) -> tuple[int, ...]:
    return tuple(int(part) for part in version.split("."))


def find_object(contents: str, game_id: str) -> tuple[int, int, dict]:
    marker = re.compile(r'(?m)^    \{\r?\n(?=      "id": "' + re.escape(game_id) + r'",)')
    match = marker.search(contents)
    if not match:
        raise ValueError(f"Could not locate game {game_id!r} in the catalog.")
    start = match.start()
    depth = 0
    in_string = False
    escaped = False
    for position in range(start, len(contents)):
        character = contents[position]
        if in_string:
            if escaped:
                escaped = False
            elif character == "\\":
                escaped = True
            elif character == '"':
                in_string = False
            continue
        if character == '"':
            in_string = True
        elif character == "{":
            depth += 1
        elif character == "}":
            depth -= 1
            if depth == 0:
                end = position + 1
                entry = json.loads(contents[start:end])
                return start, end, entry
    raise ValueError(f"Catalog entry {game_id!r} is incomplete.")


def synchronize_catalog(contents: str, assets: dict[str, dict[str, dict[str, dict]]]) -> tuple[str, bool]:
    catalog = json.loads(contents)
    games = {game.get("id"): game for game in catalog.get("games", [])}
    replacements = []

    for game_id, versions in assets.items():
        game = games.get(game_id)
        if game is None:
            continue
        primary_format = game.get("file_type")
        if primary_format not in ("3dsx", "cia"):
            continue
        required_formats = {primary_format}
        if isinstance(game.get("cia_url"), str) and game["cia_url"]:
            required_formats.add("cia")

        candidates = [
            version for version, package_set in versions.items()
            if required_formats.issubset(package_set.keys())
        ]
        if not candidates:
            continue
        latest_version = max(candidates, key=version_key)
        current_version = game.get("version")
        if (
            isinstance(current_version, str)
            and VERSION_PATTERN.fullmatch(current_version)
            and version_key(latest_version) < version_key(current_version)
        ):
            continue
        package_set = versions[latest_version]
        updated = game.copy()
        primary = package_set[primary_format]
        updated.update({
            "version": latest_version,
            "size_bytes": primary["size"],
            "download_url": primary["url"],
            "sha256": primary["sha256"],
        })
        if primary_format == "cia":
            updated["cia_url"] = primary["url"]
            updated["cia_size_bytes"] = primary["size"]
            updated["cia_sha256"] = primary["sha256"]
        elif "cia" in package_set:
            cia = package_set["cia"]
            updated["cia_url"] = cia["url"]
            updated["cia_size_bytes"] = cia["size"]
            updated["cia_sha256"] = cia["sha256"]

        if updated != game:
            start, end, _ = find_object(contents, game_id)
            formatted = json.dumps(updated, ensure_ascii=False, indent=2)
            formatted = "\n".join("    " + line for line in formatted.splitlines())
            replacements.append((start, end, formatted))

    if not replacements:
        return contents, False

    for start, end, replacement in sorted(replacements, reverse=True):
        contents = contents[:start] + replacement + contents[end:]
    newline = "\r\n" if "\r\n" in contents else "\n"
    if newline != "\n":
        contents = contents.replace("\n", newline)

    catalog_version = re.search(r'(?m)^  "catalog_version": ([0-9]+),\r?$', contents)
    updated_at = re.search(r'(?m)^  "updated_at": "([^"]+)",\r?$', contents)
    if not catalog_version or not updated_at:
        raise ValueError("Could not locate catalog_version or updated_at.")
    contents = (
        contents[:catalog_version.start(1)]
        + str(int(catalog_version.group(1)) + 1)
        + contents[catalog_version.end(1):]
    )
    updated_at = re.search(r'(?m)^  "updated_at": "([^"]+)",\r?$', contents)
    today = datetime.now(timezone.utc).date().isoformat()
    contents = contents[:updated_at.start(1)] + today + contents[updated_at.end(1):]
    return contents, True


def main() -> None:
    root = Path(__file__).resolve().parents[2]
    assets = fetch_release_assets()
    if not assets:
        return
    changed_paths = []
    for relative_path in CATALOG_PATHS:
        path = root / relative_path
        original = path.read_text(encoding="utf-8")
        updated, changed = synchronize_catalog(original, assets)
        if changed:
            path.write_text(updated, encoding="utf-8", newline="")
            changed_paths.append(path)
    if changed_paths:
        print("Updated game package metadata in " + ", ".join(p.name for p in changed_paths) + ".")
    else:
        print("Game release assets already match both catalogs.")


if __name__ == "__main__":
    main()
