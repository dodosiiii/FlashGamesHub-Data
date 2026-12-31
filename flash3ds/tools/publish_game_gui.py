#!/usr/bin/env python3
"""Graphical catalog manager for Flash Games Hub."""
from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import subprocess
import tempfile
import tkinter as tk
from datetime import date
from pathlib import Path
from tkinter import filedialog, messagebox, ttk
from PIL import Image, ImageTk

ROOT = Path(__file__).resolve().parents[2]
CATALOGS = (ROOT / "catalog.json", ROOT / "data/catalog.json")
OUT = ROOT / "game-release-upload"
SKIP_IDS = {"worlds-hardest-game-1"}
ID_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,62}$")
VERSION_RE = re.compile(r"^\d+(?:\.\d+){0,3}$")
REPO = "dodosiiii/FlashGamesHub-Data"

IMAGE_EXTENSIONS = (".png", ".jpg", ".jpeg", ".webp", ".bmp", ".gif", ".tif", ".tiff", ".avif")


def find_tex3ds() -> Path | None:
    found = shutil.which("tex3ds")
    if found:
        return Path(found)
    candidates = [
        Path(r"C:\devkitPro\tools\bin\tex3ds.exe"),
        Path(r"C:\devkitPro\msys2\opt\devkitpro\tools\bin\tex3ds.exe"),
        ROOT / "tools" / "tex3ds.exe",
    ]
    for base in (Path(r"C:\devkitPro"), Path(r"C:\tools"), ROOT):
        if base.is_dir():
            candidates.extend(base.glob("**/tex3ds.exe"))
    for candidate in candidates:
        if candidate.is_file():
            os.environ["PATH"] = str(candidate.parent) + os.pathsep + os.environ.get("PATH", "")
            return candidate
    return None


def add_directory_to_user_path(directory: Path) -> None:
    if os.name != "nt":
        return
    code = (
        "$d=[Environment]::GetEnvironmentVariable('Path','User'); "
        "$p=$d -split ';' | Where-Object { $_ }; "
        "if ($p -notcontains $args[0]) { "
        "[Environment]::SetEnvironmentVariable('Path', (($p + $args[0]) -join ';'), 'User') "
        "}"
    )
    subprocess.run(
        ["powershell", "-NoProfile", "-Command", code, str(directory)],
        capture_output=True,
        text=True,
    )


def ensure_tex3ds() -> Path | None:
    converter = find_tex3ds()
    if converter:
        add_directory_to_user_path(converter.parent)
        return converter

    pacman = Path(r"C:\devkitPro\msys2\usr\bin\pacman.exe")
    if pacman.is_file():
        subprocess.run(
            [str(pacman), "-S", "--needed", "--noconfirm", "3ds-dev", "3dstools"],
            capture_output=True,
            text=True,
        )
        converter = find_tex3ds()
        if converter:
            add_directory_to_user_path(converter.parent)
            return converter

    choco = shutil.which("choco")
    if choco:
        subprocess.run([choco, "install", "devkitpro", "-y"], capture_output=True, text=True)
        converter = find_tex3ds()
        if converter:
            add_directory_to_user_path(converter.parent)
            return converter

    winget = shutil.which("winget")
    if winget:
        subprocess.run(
            [winget, "install", "--exact", "--id", "devkitPro.devkitPro", "--accept-package-agreements", "--accept-source-agreements"],
            capture_output=True,
            text=True,
        )
        converter = find_tex3ds()
        if converter:
            add_directory_to_user_path(converter.parent)
            return converter
    return None


def image_to_t3x(source: Path, target: Path) -> tuple[bool, str]:
    converter = ensure_tex3ds()
    if not converter:
        return False, "Convertisseur tex3ds introuvable et installation automatique impossible."
    try:
        with Image.open(source) as image:
            image.load()
            source_png = source
            temp_cleanup = None
            if source.suffix.lower() != ".png":
                temp_cleanup = tempfile.NamedTemporaryFile(suffix=".png", delete=False)
                temp_cleanup.close()
                source_png = Path(temp_cleanup.name)
                image.convert("RGBA").save(source_png, "PNG")
            try:
                result = subprocess.run(
                    [str(converter), "-i", str(source_png), "-o", str(target), "-f", "rgba8888"],
                    capture_output=True,
                    text=True,
                )
            finally:
                if temp_cleanup:
                    source_png.unlink(missing_ok=True)
            if result.returncode == 0 and target.is_file():
                return True, ""
            return False, result.stderr.strip() or result.stdout.strip() or "Conversion tex3ds échouée."
    except Exception as error:
        return False, f"Image illisible : {error}"


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run_git(*args: str) -> subprocess.CompletedProcess:
    return subprocess.run(["git", *args], cwd=ROOT, text=True, capture_output=True)


class Publisher(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.title("Flash Games Hub — Gestionnaire de jeux")
        self.geometry("1180x760")
        self.minsize(980, 660)
        self.configure(bg="#111827")
        self.vars: dict[str, tk.StringVar] = {}
        self.current_id = ""
        self.pending_files: list[Path] = []
        self._layout()
        self.reload_catalog_list()

    def _layout(self) -> None:
        style = ttk.Style(self)
        style.theme_use("clam")
        style.configure("TFrame", background="#111827")
        style.configure("TLabel", background="#111827", foreground="#e5e7eb", font=("Segoe UI", 10))
        style.configure("Title.TLabel", font=("Segoe UI", 18, "bold"), foreground="#7dd3fc")
        style.configure("TButton", padding=7)
        outer = ttk.Frame(self, padding=16)
        outer.pack(fill="both", expand=True)
        ttk.Label(outer, text="Gestionnaire des jeux", style="Title.TLabel").pack(anchor="w")
        ttk.Label(outer, text="Sélectionne un jeu à gauche pour le modifier, ou utilise « Nouveau jeu ».").pack(anchor="w", pady=(2, 10))
        paned = ttk.Panedwindow(outer, orient="horizontal")
        paned.pack(fill="both", expand=True)

        left = ttk.Frame(paned, padding=(0, 0, 12, 0))
        paned.add(left, weight=1)
        ttk.Button(left, text="+ Nouveau jeu", command=self.new_game).pack(fill="x")
        columns = ("status", "3dsx", "cia", "image", "icon", "name")
        self.tree = ttk.Treeview(left, columns=columns, show="headings", height=25)
        self.tree.heading("status", text="État")
        self.tree.heading("3dsx", text="3DSX")
        self.tree.heading("cia", text="CIA")
        self.tree.heading("image", text="Image")
        self.tree.heading("icon", text="Icône")
        self.tree.heading("name", text="Jeu")
        self.tree.column("status", width=100, anchor="center")
        self.tree.column("3dsx", width=55, anchor="center")
        self.tree.column("cia", width=55, anchor="center")
        self.tree.column("image", width=58, anchor="center")
        self.tree.column("icon", width=58, anchor="center")
        self.tree.column("name", width=230)
        self.tree.pack(fill="both", expand=True, pady=8)
        self.tree.bind("<<TreeviewSelect>>", lambda _event: self.load_selected())

        right = ttk.Frame(paned)
        paned.add(right, weight=3)
        form = ttk.Frame(right)
        form.pack(fill="both", expand=True)
        canvas = tk.Canvas(form, bg="#111827", highlightthickness=0)
        scrollbar = ttk.Scrollbar(form, orient="vertical", command=canvas.yview)
        inner = ttk.Frame(canvas)
        inner.bind("<Configure>", lambda _e: canvas.configure(scrollregion=canvas.bbox("all")))
        canvas.create_window((0, 0), window=inner, anchor="nw")
        canvas.configure(yscrollcommand=scrollbar.set)
        canvas.pack(side="left", fill="both", expand=True)
        scrollbar.pack(side="right", fill="y")

        for key, label, default in (
            ("id", "ID du catalogue", ""),
            ("name", "Nom affiché", ""),
            ("version", "Version", "1.0.0"),
            ("genre", "Genre", "A classer"),
            ("description_fr", "Description français", ""),
            ("description_en", "Description anglais", ""),
            ("developer", "Développeur (facultatif)", ""),
            ("cover", "Image T3X (facultatif)", ""),
            ("icon", "Icône (facultatif)", ""),
            ("3dsx", "Build 3DSX", ""),
            ("cia", "Build CIA (facultatif)", ""),
        ):
            self.field(inner, label, key, default)

        cover_row = ttk.Frame(inner); cover_row.pack(fill="x")
        ttk.Button(cover_row, text="Choisir image…", command=self.pick_cover).pack(side="right")
        icon_row = ttk.Frame(inner); icon_row.pack(fill="x")
        ttk.Button(icon_row, text="Choisir icône…", command=self.pick_icon).pack(side="right")
        previews = ttk.Frame(inner); previews.pack(fill="x", pady=(8, 4))
        self.cover_preview_label = ttk.Label(previews, text="Aucune image", anchor="center")
        self.cover_preview_label.pack(side="left", expand=True)
        self.icon_preview_label = ttk.Label(previews, text="Aucune icône", anchor="center")
        self.icon_preview_label.pack(side="left", expand=True)
        self.cover_preview_label.bind("<Configure>", lambda _e: self.refresh_previews())
        self.icon_preview_label.bind("<Configure>", lambda _e: self.refresh_previews())
        file_row = ttk.Frame(inner); file_row.pack(fill="x")
        ttk.Button(file_row, text="Choisir .3dsx…", command=lambda: self.pick_file("3dsx")).pack(side="left", padx=(0, 8))
        ttk.Button(file_row, text="Choisir .cia…", command=lambda: self.pick_file("cia")).pack(side="left")

        ttk.Label(inner, text="Statut et compatibilité").pack(anchor="w", pady=(14, 4))
        row = ttk.Frame(inner); row.pack(fill="x")
        self.vars["status"] = tk.StringVar(value="available")
        ttk.Combobox(row, textvariable=self.vars["status"], values=("available", "development", "finished", "coming_soon", "unavailable", "discontinued"), state="readonly", width=18).pack(side="left", padx=(0, 14))
        self.vars["3ds"] = tk.StringVar(value="unverified")
        self.vars["new_3ds"] = tk.StringVar(value="unverified")
        ttk.Label(row, text="3DS").pack(side="left")
        ttk.Combobox(row, textvariable=self.vars["3ds"], values=("supported", "unsupported", "unverified"), state="readonly", width=14).pack(side="left", padx=6)
        ttk.Label(row, text="New 3DS").pack(side="left")
        ttk.Combobox(row, textvariable=self.vars["new_3ds"], values=("supported", "unsupported", "unverified"), state="readonly", width=14).pack(side="left", padx=6)

        buttons = ttk.Frame(inner); buttons.pack(fill="x", pady=18)
        ttk.Button(buttons, text="Préparer / mettre à jour", command=self.publish).pack(side="left")
        ttk.Button(buttons, text="Publier sur GitHub", command=self.publish_github).pack(side="right")
        ttk.Label(inner, text="Le bouton GitHub envoie les paquets vers la Release « games », puis pousse les catalogues ; l’Action signe/met à jour le reste.").pack(anchor="w")

    def field(self, parent, label, key, default=""):
        row = ttk.Frame(parent)
        row.pack(fill="x", pady=4)
        ttk.Label(row, text=label, width=23).pack(side="left")
        var = tk.StringVar(value=default)
        self.vars[key] = var
        ttk.Entry(row, textvariable=var).pack(side="left", fill="x", expand=True)

    def reload_catalog_list(self) -> None:
        catalog_path = CATALOGS[0]
        catalog = json.loads(catalog_path.read_text(encoding="utf-8"))
        for item in self.tree.get_children():
            self.tree.delete(item)
        for game in catalog.get("games", []):
            status = game.get("status", "")
            status_icon = {"available": "✓ Disponible", "development": "● Dev", "coming_soon": "◷ À venir", "finished": "■ Terminé"}.get(status, status or "?")
            package_3dsx = "✓" if game.get("download_url") or game.get("file_type") == "3dsx" else "—"
            package_cia = "✓" if game.get("cia_url") else "—"
            cover = game.get("cover")
            icon = game.get("icon")
            if not icon:
                for candidate in (
                    ROOT / "data" / "icons" / f"{game['id']}.png",
                    ROOT / "data" / "icons" / f"{game['id']}.t3x",
                ):
                    if candidate.is_file():
                        icon = candidate.relative_to(ROOT).as_posix()
                        break
            image_presence = "✓" if cover and (ROOT / cover).is_file() else "—"
            icon_presence = "✓" if icon and (ROOT / icon).is_file() else "—"
            self.tree.insert("", "end", iid=game["id"], values=(status_icon, package_3dsx, package_cia, image_presence, icon_presence, game.get("name", game["id"])))

    def new_game(self) -> None:
        self.current_id = ""
        for key, var in self.vars.items():
            if key not in ("status", "3ds", "new_3ds"):
                var.set("1.0.0" if key == "version" else ("A classer" if key == "genre" else ""))
        self.vars["status"].set("development")
        self.vars["3ds"].set("unverified")
        self.vars["new_3ds"].set("unverified")
        self.refresh_previews()

    def load_selected(self) -> None:
        selection = self.tree.selection()
        if not selection:
            return
        game_id = selection[0]
        catalog = json.loads(CATALOGS[0].read_text(encoding="utf-8"))
        game = next((item for item in catalog["games"] if item["id"] == game_id), None)
        if not game:
            return
        self.current_id = game_id
        values = {
            "id": game.get("id", ""), "name": game.get("name", ""), "version": game.get("version") or "1.0.0",
            "genre": game.get("genre") or "A classer", "description_fr": game.get("description_fr") or "",
            "description_en": game.get("description_en") or "", "developer": game.get("developer") or "",
            "cover": game.get("cover") or "", "icon": game.get("icon") or "", "3dsx": "", "cia": "",
        }
        for key, value in values.items():
            self.vars[key].set(value)
        self.vars["status"].set(game.get("status", "coming_soon"))
        compatibility = game.get("compatibility", {})
        self.vars["3ds"].set(compatibility.get("3ds", "unverified"))
        self.vars["new_3ds"].set(compatibility.get("new_3ds", "unverified"))
        self.refresh_previews()

    def pick_file(self, kind: str) -> None:
        path = filedialog.askopenfilename(filetypes=[(kind.upper(), f"*.{kind}")])
        if path:
            self.vars[kind].set(path)

    def pick_cover(self) -> None:
        filters = " ".join(f"*{extension}" for extension in IMAGE_EXTENSIONS)
        path = filedialog.askopenfilename(filetypes=[("Images", filters), ("Toutes les images", "*.*")])
        if path:
            self.vars["cover"].set(path)
            self.refresh_previews()

    def pick_icon(self) -> None:
        filters = " ".join(f"*{extension}" for extension in IMAGE_EXTENSIONS)
        path = filedialog.askopenfilename(filetypes=[("Icônes/images", filters), ("Toutes les images", "*.*")])
        if path:
            self.vars["icon"].set(path)
            self.refresh_previews()

    def preview_source(self, value: str) -> Path | None:
        if not value:
            return None
        source = Path(value)
        if source.is_file():
            if source.suffix.lower() in (".png", ".jpg", ".jpeg"):
                return source
            candidates = (
                source.with_name(source.stem + "-original.jpg"),
                source.with_suffix(".jpg"),
                source.with_suffix(".png"),
            )
            return next((candidate for candidate in candidates if candidate.is_file()), None)
        catalog_source = ROOT / value
        if catalog_source.is_file():
            if catalog_source.suffix.lower() in (".png", ".jpg", ".jpeg"):
                return catalog_source
            candidates = (
                catalog_source.with_name(catalog_source.stem + "-original.jpg"),
                catalog_source.with_suffix(".jpg"),
                catalog_source.with_suffix(".png"),
            )
            return next((candidate for candidate in candidates if candidate.is_file()), None)
        return None

    def refresh_previews(self) -> None:
        for kind, label, var_key in (
            ("Image", getattr(self, "cover_preview_label", None), "cover"),
            ("Icône", getattr(self, "icon_preview_label", None), "icon"),
        ):
            if label is None:
                continue
            value = self.vars.get(var_key).get().strip() if var_key in self.vars else ""
            source = self.preview_source(value)
            if source:
                try:
                    image = Image.open(source)
                    image.thumbnail((180, 110))
                    photo = ImageTk.PhotoImage(image)
                    label.configure(image=photo, text="")
                    label.image = photo
                    continue
                except Exception:
                    pass
            if value:
                if kind == "Image" and value.lower().endswith(".t3x"):
                    label.configure(image="", text="Image T3X présente\n(apercu JPG original indisponible)")
                elif kind == "Icône" and value.lower().endswith(".t3x"):
                    label.configure(image="", text="Icône T3X présente\n(apercu PNG/JPG indisponible)")
                else:
                    label.configure(image="", text=f"{kind} non trouvée")
            else:
                label.configure(image="", text=f"Aucune {kind.lower()} ")

    def _entry_from_form(self) -> tuple[dict, dict]:
        v = {key: var.get().strip() for key, var in self.vars.items()}
        game_id = v["id"].lower()
        if not ID_RE.fullmatch(game_id) or game_id in SKIP_IDS:
            raise ValueError("Choisis un ID valide. Les ID réservés ne peuvent pas être modifiés.")
        if not VERSION_RE.fullmatch(v["version"]):
            raise ValueError("Utilise une version comme 1.0.0.")
        if not v["name"] or not v["description_fr"]:
            raise ValueError("Le nom et la description française sont requis.")
        catalogs = [json.loads(path.read_text(encoding="utf-8")) for path in CATALOGS]
        existing = next((game for game in catalogs[0]["games"] if game["id"] == game_id), None)
        if v["3dsx"] and not Path(v["3dsx"]).is_file():
            raise ValueError("Le fichier 3DSX est introuvable.")
        if v["cia"] and not Path(v["cia"]).is_file():
            raise ValueError("Le fichier CIA est introuvable.")
        if existing and not v["3dsx"] and not existing.get("download_url"):
            raise ValueError("Aucun paquet 3DSX trouvé pour cette fiche.")
        if existing and not v["3dsx"] and v["version"] != str(existing.get("version") or ""):
            raise ValueError("Pour changer la version, sélectionne aussi le nouveau paquet 3DSX.")
        if not existing and not v["3dsx"]:
            raise ValueError("Sélectionne un paquet 3DSX pour un nouveau jeu.")

        OUT.mkdir(exist_ok=True)
        files = {}
        for fmt in ("3dsx", "cia"):
            if not v.get(fmt):
                continue
            source = Path(v[fmt])
            target = OUT / f"{game_id}-{v['version']}.{fmt}"
            shutil.copy2(source, target)
            files[fmt] = {"url": f"https://github.com/{REPO}/releases/download/games/{target.name}", "size": target.stat().st_size, "sha256": sha256_file(target)}

        cover_value = existing.get("cover") if existing else None
        if v["cover"] and (Path(v["cover"]).is_file() or v["cover"].startswith("data/covers/")):
            cover_path = Path(v["cover"])
            if cover_path.is_file():
                cover_target = ROOT / "data" / "covers" / f"{game_id}.t3x"
                cover_target.parent.mkdir(parents=True, exist_ok=True)
                if cover_path.suffix.lower() == ".t3x":
                    shutil.copy2(cover_path, cover_target)
                elif cover_path.suffix.lower() in IMAGE_EXTENSIONS:
                    ok, error = image_to_t3x(cover_path, cover_target)
                    if not ok:
                        raise ValueError(error)
                else:
                    raise ValueError("Format d’image non pris en charge.")
            cover_value = f"data/covers/{game_id}.t3x"

        icon_value = existing.get("icon") if existing else None
        if v["icon"] and (Path(v["icon"]).is_file() or v["icon"].startswith("data/icons/")):
            icon_path = Path(v["icon"])
            if icon_path.is_file():
                if icon_path.suffix.lower() not in (*IMAGE_EXTENSIONS, ".t3x"):
                    raise ValueError("Format d’icône non pris en charge.")
                icon_target = ROOT / "data" / "icons" / f"{game_id}{icon_path.suffix.lower()}"
                icon_target.parent.mkdir(parents=True, exist_ok=True)
                if icon_path.suffix.lower() == ".t3x":
                    shutil.copy2(icon_path, icon_target)
                else:
                    shutil.copy2(icon_path, icon_target)
            icon_value = f"data/icons/{game_id}{icon_path.suffix.lower()}" if icon_path.suffix else icon_value

        entry = {
            "id": game_id, "name": v["name"], "genre": v["genre"] or "A classer", "developer": v["developer"] or None,
            "cover": cover_value, "icon": icon_value, "screenshots": existing.get("screenshots", []) if existing else [],
            "status": v["status"], "compatibility": {"3ds": v["3ds"], "new_3ds": v["new_3ds"]},
            "version": v["version"], "file_type": "3dsx", "description_fr": v["description_fr"],
            "description_en": v["description_en"] or v["description_fr"],
        }
        if "3dsx" in files:
            entry.update({"size_bytes": files["3dsx"]["size"], "download_url": files["3dsx"]["url"], "sha256": files["3dsx"]["sha256"]})
        elif existing:
            for key in ("version", "size_bytes", "download_url", "sha256", "file_type"):
                if key in existing:
                    entry[key] = existing[key]
        if "cia" in files:
            entry.update({"cia_url": files["cia"]["url"], "cia_size_bytes": files["cia"]["size"], "cia_sha256": files["cia"]["sha256"]})
        elif existing and "cia_url" in existing:
            for key in ("cia_url", "cia_size_bytes", "cia_sha256"):
                if key in existing:
                    entry[key] = existing[key]
        return entry, {"files": files}

    def publish(self) -> None:
        try:
            entry, info = self._entry_from_form()
            game_id = entry["id"]
            sidecar = OUT / f"{game_id}-{entry['version']}.game.json"
            sidecar.write_text(json.dumps(entry, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            for path in CATALOGS:
                catalog = json.loads(path.read_text(encoding="utf-8"))
                existing = next((game for game in catalog["games"] if game["id"] == game_id), None)
                if existing:
                    existing.update(entry)
                else:
                    catalog["games"].append(entry.copy())
                catalog["catalog_version"] = int(catalog.get("catalog_version", 0)) + 1
                catalog["updated_at"] = date.today().isoformat()
                path.write_text(json.dumps(catalog, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
            self.pending_files = [OUT / f"{game_id}-{entry['version']}.{fmt}" for fmt in info["files"]]
            self.pending_files.append(sidecar)
            self.reload_catalog_list()
            messagebox.showinfo("Préparé", f"La fiche a été mise à jour.\nSidecar : {sidecar}")
        except (ValueError, OSError, json.JSONDecodeError) as error:
            messagebox.showerror("Impossible", str(error))

    def publish_github(self) -> None:
        try:
            entry, info = self._entry_from_form()
        except (ValueError, OSError, json.JSONDecodeError) as error:
            messagebox.showerror("Impossible", str(error))
            return
        # Prepare first so Release assets and sidecar exist.
        self.publish()
        gh = shutil.which("gh")
        if not gh:
            messagebox.showerror("GitHub CLI absent", "Installe GitHub CLI (`gh`) puis authentifie-toi avec `gh auth login`.")
            return
        release = subprocess.run([gh, "release", "view", "games", "--repo", REPO], cwd=ROOT, text=True, capture_output=True)
        if release.returncode != 0:
            created = subprocess.run([gh, "release", "create", "games", "--repo", REPO, "--title", "Games", "--notes", "Permanent game asset release"], cwd=ROOT, text=True, capture_output=True)
            if created.returncode != 0:
                messagebox.showerror("Release impossible", created.stderr or created.stdout); return
        files = [p for p in (OUT / f"{entry['id']}-{entry['version']}.3dsx", OUT / f"{entry['id']}-{entry['version']}.cia", OUT / f"{entry['id']}-{entry['version']}.game.json") if p.is_file()]
        # Remove any existing asset with the same name first to avoid GitHub's
        # stale "starter" / "Upload failed. Delete and try uploading this file again." state.
        for path in files:
            subprocess.run(
                [gh, "release", "delete-asset", "games", path.name, "--repo", REPO, "--yes"],
                cwd=ROOT, text=True, capture_output=True,
            )
        uploaded = subprocess.run([gh, "release", "upload", "games", *map(str, files), "--repo", REPO, "--clobber"], cwd=ROOT, text=True, capture_output=True)
        if uploaded.returncode != 0:
            messagebox.showerror("Upload impossible", uploaded.stderr or uploaded.stdout); return
        run_git("add", "catalog.json", "data/catalog.json", "data/covers")
        branch = run_git("branch", "--show-current")
        current_branch = branch.stdout.strip()
        commit = run_git("commit", "-m", f"Update catalog: {entry['name']}")
        if commit.returncode != 0 and "nothing to commit" not in (commit.stdout + commit.stderr).lower():
            messagebox.showerror("Commit impossible", commit.stderr or commit.stdout); return
        pushed = run_git("push", "origin", current_branch or "HEAD")
        if pushed.returncode != 0:
            messagebox.showerror("Push impossible", pushed.stderr or pushed.stdout); return
        messagebox.showinfo("Publié", "Paquets envoyés sur la Release « games » et catalogues poussés sur GitHub.\nLa synchronisation GitHub Action fera la suite.")


if __name__ == "__main__":
    Publisher().mainloop()
