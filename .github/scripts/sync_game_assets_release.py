#!/usr/bin/env python3
"""Import release sidecars/assets into the signed game catalog."""
from __future__ import annotations
from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import urllib.error
import urllib.request

REPO = "dodosiiii/FlashGamesHub-Data"
TAG = "games"
API = f"https://api.github.com/repos/{REPO}/releases/tags/{TAG}"
PATHS = (Path("catalog.json"), Path("data/catalog.json"))
SKIP = {"worlds-hardest-game-1"}
ID_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,62}$")
VER_RE = re.compile(r"^\d+(?:\.\d+){0,3}$")

def get_json(url):
    headers = {
        "Accept": "application/vnd.github+json",
        "User-Agent": "FlashGamesHub-CatalogSync",
    }
    # Authenticated requests have a much higher GitHub API rate limit. The
    # workflow supplies its short-lived token; local runs can remain anonymous.
    token = os.environ.get("GITHUB_TOKEN")
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=30) as res:
        return json.load(res)

def normalized_version(version):
    """Treat versions such as 0.1 and 0.1.0 as the same release version."""
    parts = [int(part) for part in str(version).split(".")]
    while len(parts) > 1 and parts[-1] == 0:
        parts.pop()
    return tuple(parts)

def sync():
    try:
        release = get_json(API)
    except urllib.error.HTTPError as error:
        if error.code == 404:
            print("Release tag 'games' not found; no changes.")
            return
        raise
    if release.get("draft"):
        raise ValueError("Release 'games' must be published.")
    assets = release.get("assets", [])
    base = f"https://github.com/{REPO}/releases/download/{TAG}/"
    meta = {}
    for asset in assets:
        name = asset.get("name", "")
        m = re.fullmatch(r"([a-z0-9][a-z0-9_-]{0,62})-(\d+(?:\.\d+){0,3})\.game\.json", name)
        if not m: continue
        game_id, version = m.groups()
        if game_id in SKIP: continue
        entry = get_json(asset["browser_download_url"])
        if not ID_RE.fullmatch(game_id) or not VER_RE.fullmatch(version):
            raise ValueError(f"Invalid game id/version in {name}")
        entry_version = entry.get("version")
        if entry.get("id") != game_id:
            raise ValueError(f"Sidecar ID mismatch in {name}: expected {game_id}, got {entry.get('id')!r}")
        if not isinstance(entry_version, str) or not VER_RE.fullmatch(entry_version) or normalized_version(entry_version) != normalized_version(version):
            raise ValueError(f"Sidecar version mismatch in {name}: filename says {version}, metadata says {entry_version!r}")
        if entry.get("status") not in {"available","development","finished","coming_soon","unavailable","discontinued"}:
            raise ValueError(f"Invalid status in {name}")
        for model in ("3ds","new_3ds"):
            if entry.get("compatibility",{}).get(model) not in {"supported","unsupported","unverified"}:
                raise ValueError(f"Invalid {model} compatibility in {name}")
        meta[game_id] = entry
    package_info = {}
    for asset in assets:
        m = re.fullmatch(r"([a-z0-9][a-z0-9_-]{0,62})-(\d+(?:\.\d+){0,3})\.(3dsx|cia)", asset.get("name", ""))
        if not m: continue
        gid, version, fmt = m.groups()
        if gid in SKIP: continue
        digest = re.fullmatch(r"sha256:([a-fA-F0-9]{64})", asset.get("digest") or "")
        size = asset.get("size")
        url = asset.get("browser_download_url", "")
        if not digest or not isinstance(size,int) or not 0<size<=0xFFFFFFFF or not url.startswith(base):
            raise ValueError(f"Bad asset metadata for {asset.get('name')}; SHA-256 digest required")
        package_info.setdefault(gid,{}).setdefault(version,{})[fmt] = {"url":url,"size":size,"sha256":digest.group(1).lower()}
    changed_any = False
    for path in PATHS:
        catalog = json.loads(path.read_text(encoding="utf-8"))
        games = {g["id"]:g for g in catalog.get("games",[])}
        changed = False
        for gid, entry in meta.items():
            if gid not in games:
                games[gid] = entry.copy()
                changed = True
            else:
                for key in ("name","genre","developer","cover","screenshots","status","compatibility","description_fr","description_en","file_type"):
                    if key in entry and games[gid].get(key) != entry[key]:
                        games[gid][key] = entry[key]
                        changed = True
        for gid, versions in package_info.items():
            game = games.get(gid)
            if not game: continue
            primary_format = game.get("file_type","3dsx")
            candidates = [v for v, fmts in versions.items() if primary_format in fmts and (not game.get("cia_url") or "cia" in fmts)]
            if not candidates: continue
            version = max(candidates,key=lambda v:tuple(map(int,v.split("."))))
            if game.get("version") and VER_RE.fullmatch(str(game["version"])) and tuple(map(int,version.split("."))) < tuple(map(int,str(game["version"]).split("."))): continue
            files = versions[version]; primary = files[primary_format]
            fields = {"version":version,"size_bytes":primary["size"],"download_url":primary["url"],"sha256":primary["sha256"]}
            if "cia" in files: fields.update({"cia_url":files["cia"]["url"],"cia_size_bytes":files["cia"]["size"],"cia_sha256":files["cia"]["sha256"]})
            for key,value in fields.items():
                if game.get(key)!=value: game[key]=value; changed=True
        if changed:
            catalog["games"] = list(games.values())
            catalog["catalog_version"] = int(catalog.get("catalog_version",0))+1
            catalog["updated_at"] = datetime.now(timezone.utc).date().isoformat()
            path.write_text(json.dumps(catalog,ensure_ascii=False,indent=2)+"\n",encoding="utf-8",newline="")
            changed_any=True
    print("Catalogs updated." if changed_any else "Catalogs already current.")

if __name__ == "__main__":
    sync()
