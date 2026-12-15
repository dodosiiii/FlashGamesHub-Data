#!/usr/bin/env python3
"""Offline helper: edit local catalogs and prepare assets for the `game` release."""
from __future__ import annotations

import hashlib
import json
import re
import shutil
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

ROOT = Path(__file__).resolve().parents[2]
CATALOGS = (ROOT / "catalog.json", ROOT / "data/catalog.json")
OUT = ROOT / "game-release-upload"
SKIP_IDS = {"worlds-hardest-game-1"}
ID_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{0,62}$")
VERSION_RE = re.compile(r"^\d+(?:\.\d+){0,3}$")


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


class Publisher(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.title("Flash Games Hub — Ajouter un jeu")
        self.geometry("760x700")
        self.minsize(700, 640)
        self.configure(bg="#111827")
        self.vars: dict[str, tk.StringVar] = {}
        self._layout()

    def field(self, parent, label, key, default=""):
        row = ttk.Frame(parent)
        row.pack(fill="x", pady=5)
        ttk.Label(row, text=label, width=23).pack(side="left")
        var = tk.StringVar(value=default)
        self.vars[key] = var
        ttk.Entry(row, textvariable=var).pack(side="left", fill="x", expand=True)
        return var

    def _layout(self):
        style = ttk.Style(self)
        style.theme_use("clam")
        style.configure("TFrame", background="#111827")
        style.configure("TLabel", background="#111827", foreground="#e5e7eb", font=("Segoe UI", 10))
        style.configure("Title.TLabel", font=("Segoe UI", 20, "bold"), foreground="#7dd3fc")
        style.configure("TButton", padding=8)
        outer = ttk.Frame(self, padding=22)
        outer.pack(fill="both", expand=True)
        ttk.Label(outer, text="Publier un jeu 3DS", style="Title.TLabel").pack(anchor="w")
        ttk.Label(outer, text="Remplis la fiche et choisis les builds. Le programme met à jour les deux catalogues et prépare les fichiers à déposer dans la Release GitHub taguée « games ».").pack(anchor="w", pady=(4, 16))
        self.field(outer, "ID du catalogue", "id")
        self.field(outer, "Nom affiché", "name")
        self.field(outer, "Version", "version", "1.0.0")
        self.field(outer, "Genre", "genre", "A classer")
        self.field(outer, "Description français", "description_fr")
        self.field(outer, "Description anglais", "description_en")
        self.field(outer, "Développeur (facultatif)", "developer")
        self.field(outer, "Image T3X (facultatif)", "cover")
        cover_row = ttk.Frame(outer); cover_row.pack(fill="x")
        ttk.Button(cover_row, text="Choisir image…", command=self.pick_cover).pack(side="right")
        self.field(outer, "Build 3DSX", "3dsx")
        self.field(outer, "Build CIA (facultatif)", "cia")
        file_row = ttk.Frame(outer); file_row.pack(fill="x")
        ttk.Button(file_row, text="Choisir .3dsx…", command=lambda: self.pick_file("3dsx")).pack(side="left", padx=(0, 8))
        ttk.Button(file_row, text="Choisir .cia…", command=lambda: self.pick_file("cia")).pack(side="left")
        ttk.Label(outer, text="Statut et compatibilité déclarés pour ce jeu").pack(anchor="w", pady=(14, 4))
        row = ttk.Frame(outer); row.pack(fill="x")
        self.vars["status"] = tk.StringVar(value="available")
        ttk.Combobox(row, textvariable=self.vars["status"], values=("available", "development", "finished", "coming_soon", "unavailable", "discontinued"), state="readonly", width=18).pack(side="left", padx=(0, 14))
        self.vars["3ds"] = tk.StringVar(value="unverified")
        self.vars["new_3ds"] = tk.StringVar(value="unverified")
        ttk.Label(row, text="3DS").pack(side="left")
        ttk.Combobox(row, textvariable=self.vars["3ds"], values=("supported", "unsupported", "unverified"), state="readonly", width=14).pack(side="left", padx=6)
        ttk.Label(row, text="New 3DS").pack(side="left")
        ttk.Combobox(row, textvariable=self.vars["new_3ds"], values=("supported", "unsupported", "unverified"), state="readonly", width=14).pack(side="left", padx=6)
        ttk.Button(outer, text="Mettre à jour le catalogue et préparer la Release", command=self.publish).pack(anchor="e", pady=18)
        ttk.Label(outer, text="The World’s Hardest Game est protégé : cet outil ne le modifie jamais.").pack(anchor="w")

    def pick_file(self, kind):
        path = filedialog.askopenfilename(filetypes=[(kind.upper(), f"*.{kind}")])
        if path: self.vars[kind].set(path)

    def pick_cover(self):
        path = filedialog.askopenfilename(filetypes=[("Image Citro2D", "*.t3x")])
        if path: self.vars["cover"].set(path)

    def publish(self):
        v = {key: var.get().strip() for key, var in self.vars.items()}
        game_id = v["id"].lower()
        if not ID_RE.fullmatch(game_id) or game_id in SKIP_IDS:
            messagebox.showerror("ID invalide", "Choisis un ID simple (lettres minuscules, chiffres, _ ou -). L’ID de The World’s Hardest Game est réservé."); return
        if not VERSION_RE.fullmatch(v["version"]):
            messagebox.showerror("Version invalide", "Utilise par exemple 1.0 ou 1.2.3."); return
        if not v["name"] or not v["description_fr"] or not Path(v["3dsx"]).is_file():
            messagebox.showerror("Fiche incomplète", "Le nom, la description française et le fichier 3DSX sont requis."); return
        if v["cia"] and not Path(v["cia"]).is_file():
            messagebox.showerror("CIA introuvable", "Vérifie le chemin du fichier CIA."); return
        entries = []
        for catalog_path in CATALOGS:
            catalog = json.loads(catalog_path.read_text(encoding="utf-8"))
            existing = next((game for game in catalog["games"] if game["id"] == game_id), None)
            if existing and game_id in SKIP_IDS:
                messagebox.showerror("Jeu protégé", "Ce jeu ne peut pas être modifié."); return
            entries.append((catalog_path, catalog, existing))
        if any(existing and existing.get("id") in SKIP_IDS for _, _, existing in entries):
            messagebox.showerror("Jeu protégé", "The World’s Hardest Game ne peut pas être modifié."); return
        OUT.mkdir(exist_ok=True)
        files = {}
        for fmt in ("3dsx", "cia"):
            if not v.get(fmt): continue
            source = Path(v[fmt])
            target = OUT / f"{game_id}-{v['version']}.{fmt}"
            shutil.copy2(source, target)
            files[fmt] = {"url": f"https://github.com/dodosiiii/FlashGamesHub-Data/releases/download/games/{target.name}", "size": target.stat().st_size, "sha256": sha256_file(target)}
        cover_value = None
        if v["cover"]:
            cover_source = Path(v["cover"])
            if not cover_source.is_file() or cover_source.suffix.lower() != ".t3x":
                messagebox.showerror("Image invalide", "Choisis un fichier .t3x existant."); return
            cover_target = ROOT / "data" / "covers" / f"{game_id}.t3x"
            cover_target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(cover_source, cover_target)
            cover_value = f"data/covers/{game_id}.t3x"
        entry = {
            "id": game_id, "name": v["name"], "genre": v["genre"] or "A classer", "developer": v["developer"] or None,
            "cover": cover_value, "screenshots": [], "status": v["status"],
            "compatibility": {"3ds": v["3ds"], "new_3ds": v["new_3ds"]},
            "version": v["version"], "file_type": "3dsx", "size_bytes": files["3dsx"]["size"],
            "download_url": files["3dsx"]["url"], "sha256": files["3dsx"]["sha256"],
            "description_fr": v["description_fr"], "description_en": v["description_en"] or v["description_fr"],
        }
        if "cia" in files:
            entry.update({"cia_url": files["cia"]["url"], "cia_size_bytes": files["cia"]["size"], "cia_sha256": files["cia"]["sha256"]})
        # Sidecar enables automatic catalog creation for future titles after upload.
        sidecar = OUT / f"{game_id}-{v['version']}.game.json"
        sidecar.write_text(json.dumps(entry, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        for path, catalog, existing in entries:
            if existing:
                existing.update(entry)
            else:
                catalog["games"].append(entry.copy())
            catalog["catalog_version"] = int(catalog.get("catalog_version", 0)) + 1
            from datetime import date
            catalog["updated_at"] = date.today().isoformat()
            path.write_text(json.dumps(catalog, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        messagebox.showinfo("Prêt", f"Catalogue mis à jour.\n\nDépose ces fichiers dans la Release taguée games :\n" + "\n".join(str(OUT / f"{game_id}-{v['version']}.{fmt}") for fmt in files) + f"\n{sidecar}\n\nEnsuite, lance Actions → Sync game catalog → Run workflow pour recalculer la signature.")


if __name__ == "__main__":
    Publisher().mainloop()
