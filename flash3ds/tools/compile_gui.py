#!/usr/bin/env python3
"""Small offline GUI for converting and packaging Flash3DS games."""

from __future__ import annotations

import queue
import json
import lzma
import re
import struct
import subprocess
import sys
import threading
import tkinter as tk
import zlib
from pathlib import Path
from tkinter import filedialog, messagebox, ttk


FLASH3DS_ROOT = Path(__file__).resolve().parents[1]
GAME_RE = re.compile(r"[a-z0-9][a-z0-9_-]*\Z")
BG = "#10151f"
PANEL = "#192231"
FIELD = "#0f1723"
TEXT = "#edf3fc"
MUTED = "#9baac0"
ACCENT = "#60d6b3"
MAX_SWF_INSPECTION_BYTES = 512 * 1024 * 1024


def convert_3ds_image(src: Path, dst: Path, size: tuple[int, int]) -> None:
    """Convert any image file into a 3DS-ready RGBA PNG (icon 48x48 or banner 256x128)."""
    try:
        from PIL import Image, ImageOps
    except ImportError as exc:
        raise RuntimeError(
            "Pillow est requis pour convertir l'icône ou la bannière (pip install pillow)."
        ) from exc
    dst.parent.mkdir(parents=True, exist_ok=True)
    with Image.open(src) as img:
        rgba = img.convert("RGBA")
        if rgba.size != size:
            rgba = ImageOps.fit(rgba, size, method=Image.Resampling.LANCZOS)
        rgba.save(dst, format="PNG")


def detect_swf_type(path: Path) -> dict[str, object]:
    """Inspect SWF tags without converting or contacting a network service."""
    if path.stat().st_size > MAX_SWF_INSPECTION_BYTES:
        raise ValueError("Le SWF dépasse la limite d’inspection de 512 Mio.")
    data = path.read_bytes()
    if len(data) < 8:
        raise ValueError("Fichier trop court pour être un SWF valide.")
    signature, version, declared = data[:3], data[3], struct.unpack_from("<I", data, 4)[0]
    if declared < 12 or declared > MAX_SWF_INSPECTION_BYTES:
        raise ValueError("Taille SWF déclarée invalide ou trop grande.")
    expected_body = declared - 8
    try:
        if signature == b"FWS":
            body = data[8:]
        elif signature == b"CWS":
            inflater = zlib.decompressobj()
            body = inflater.decompress(data[8:], expected_body + 1)
            if len(body) > expected_body or inflater.unconsumed_tail:
                raise ValueError("Données SWF décompressées au-delà de la taille annoncée.")
            body += inflater.flush()
            if not inflater.eof:
                raise ValueError("Flux SWF zlib incomplet.")
        elif signature == b"ZWS":
            if len(data) < 17:
                raise ValueError("En-tête SWF LZMA incomplet.")
            props = data[12:17]
            prop_byte = props[0]
            dict_size = int.from_bytes(props[1:], "little")
            if not 0 < dict_size <= MAX_SWF_INSPECTION_BYTES:
                raise ValueError("Dictionnaire LZMA invalide ou trop grand.")
            decoder = lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=[{
                "id": lzma.FILTER_LZMA1,
                "dict_size": dict_size,
                "lc": prop_byte & 7,
                "lp": (prop_byte >> 3) & 7,
                "pb": (prop_byte >> 5) & 7,
            }])
            body = decoder.decompress(data[17:], max_length=expected_body + 1)
            if len(body) > expected_body or not decoder.eof:
                raise ValueError("Flux SWF LZMA incomplet ou trop volumineux.")
        else:
            raise ValueError("Signature inconnue : ce fichier n’est pas un SWF standard.")
    except (zlib.error, lzma.LZMAError, EOFError) as exc:
        raise ValueError(f"SWF compressé invalide : {exc}") from exc
    if len(body) != expected_body:
        raise ValueError(f"Taille SWF incohérente : {len(body) + 8} octets lus, {declared} annoncés.")

    rect_bits = body[0] >> 3
    rect_bytes = (5 + 4 * rect_bits + 7) // 8
    offset = rect_bytes + 4  # RECT, frame rate, frame count
    if offset > len(body):
        raise ValueError("En-tête de scène SWF tronqué.")
    has_as3_flag = False
    has_doabc = False
    embedded_swfs = 0
    ended = False
    while offset + 2 <= len(body):
        record = struct.unpack_from("<H", body, offset)[0]
        offset += 2
        tag_code, tag_length = record >> 6, record & 0x3F
        if tag_length == 0x3F:
            if offset + 4 > len(body):
                raise ValueError("Longueur d’un tag SWF tronquée.")
            tag_length = struct.unpack_from("<I", body, offset)[0]
            offset += 4
        end = offset + tag_length
        if end > len(body):
            raise ValueError(f"Tag SWF {tag_code} tronqué.")
        if tag_code == 69 and tag_length >= 1:
            has_as3_flag = bool(body[offset] & 0x08)
        elif tag_code in (72, 82):
            has_doabc = True
        elif tag_code == 87 and tag_length >= 14:
            blob = body[offset + 6:end]
            if blob[:3] in (b"FWS", b"CWS", b"ZWS"):
                embedded_swfs += 1
        offset = end
        if tag_code == 0:
            ended = True
            break
    if not ended:
        raise ValueError("Tag End absent : le SWF semble incomplet.")
    avm2 = has_as3_flag or has_doabc
    return {"version": version, "avm2": avm2, "as3_flag": has_as3_flag,
            "doabc": has_doabc, "embedded_swfs": embedded_swfs}


class CompilerApp(tk.Tk):
    def __init__(self) -> None:
        super().__init__()
        self.title("Flash3DS · Compilateur hors ligne")
        self.geometry("920x840")
        self.minsize(800, 720)
        self.configure(bg=BG)
        self.root_var = tk.StringVar(value=str(FLASH3DS_ROOT))
        self.swf_var = tk.StringVar()
        self.game_var = tk.StringVar()
        self.icon_var = tk.StringVar()
        self.banner_var = tk.StringVar()
        self.target_var = tk.StringVar(value="pc")
        self.convert_var = tk.BooleanVar(value=True)
        self.status_var = tk.StringVar(value="Prêt à préparer un jeu.")
        self.queue: queue.Queue[tuple[str, object]] = queue.Queue()
        self.worker: threading.Thread | None = None
        self.running = False
        self.detected_info: dict[str, object] | None = None
        self.detected_path = ""
        self.detect_after_id: str | None = None
        self._configure_style()
        self._build_ui()
        self.swf_var.trace_add("write", self._suggest_game_name)
        self.after(120, self._poll_queue)

    def _configure_style(self) -> None:
        style = ttk.Style(self)
        style.theme_use("clam")
        style.configure("TFrame", background=BG)
        style.configure("Card.TFrame", background=PANEL)
        style.configure("TLabel", background=BG, foreground=TEXT, font=("Segoe UI", 10))
        style.configure("Card.TLabel", background=PANEL, foreground=TEXT, font=("Segoe UI", 10))
        style.configure("Muted.TLabel", background=PANEL, foreground=MUTED, font=("Segoe UI", 9))
        style.configure("Title.TLabel", background=BG, foreground=TEXT, font=("Segoe UI Semibold", 22))
        style.configure("Sub.TLabel", background=BG, foreground=MUTED, font=("Segoe UI", 10))
        style.configure("TEntry", fieldbackground=FIELD, foreground=TEXT, insertcolor=TEXT,
                        bordercolor="#34445a", padding=9)
        style.configure("TCombobox", fieldbackground=FIELD, foreground=TEXT, padding=8)
        style.map("TCombobox", fieldbackground=[("readonly", FIELD)], foreground=[("readonly", TEXT)])
        style.configure("TRadiobutton", background=PANEL, foreground=TEXT, font=("Segoe UI", 10))
        style.map("TRadiobutton", background=[("active", PANEL)])
        style.configure("TCheckbutton", background=PANEL, foreground=TEXT, font=("Segoe UI", 10))
        style.map("TCheckbutton", background=[("active", PANEL)])
        style.configure("Accent.TButton", background=ACCENT, foreground="#0b1715",
                        font=("Segoe UI Semibold", 10), padding=(18, 11), borderwidth=0)
        style.map("Accent.TButton", background=[("active", "#82e5c8"), ("disabled", "#435b59")])
        style.configure("Secondary.TButton", background="#263448", foreground=TEXT,
                        font=("Segoe UI", 9), padding=(10, 7), borderwidth=0)
        style.map("Secondary.TButton", background=[("active", "#344760")])
        style.configure("Horizontal.TProgressbar", troughcolor=FIELD, background=ACCENT,
                        bordercolor=FIELD, lightcolor=ACCENT, darkcolor=ACCENT)

    def _build_ui(self) -> None:
        outer = ttk.Frame(self, padding=(28, 22, 28, 20))
        outer.pack(fill="both", expand=True)

        ttk.Label(outer, text="Flash3DS", style="Title.TLabel").pack(anchor="w")
        ttk.Label(outer, text="Convertis un SWF et prépare un jeu hors ligne depuis une seule fenêtre.",
                  style="Sub.TLabel").pack(anchor="w", pady=(2, 18))

        project = self._card(outer, "01  ·  Projet")
        self._path_row(project, "Dossier Flash3DS", self.root_var, self._browse_root,
                       "Choisir…")
        self._path_row(project, "Fichier SWF", self.swf_var, self._browse_swf,
                       "Parcourir…")
        self.swf_type_label = ttk.Label(project, text="Aucun SWF analysé.",
                                        style="Muted.TLabel", wraplength=720)
        self.swf_type_label.pack(anchor="w", padx=(152, 0), pady=(0, 9))
        self._entry_row(project, "Identifiant du jeu", self.game_var,
                        "minuscules, chiffres, tirets et underscores")

        build = self._card(outer, "02  ·  Sortie & apparence 3DS")
        ttk.Label(build, text="Choisis ce que tu veux générer.", style="Muted.TLabel").pack(anchor="w")
        choices = ttk.Frame(build, style="Card.TFrame")
        choices.pack(fill="x", pady=(9, 8))
        for label, value in (("Données du jeu", "assets"), ("PC Windows", "pc"),
                             ("3DSX", "3dsx"), ("CIA", "cia"), ("Tout", "all")):
            ttk.Radiobutton(choices, text=label, value=value,
                            variable=self.target_var).pack(side="left", padx=(0, 18))
        ttk.Checkbutton(build, text="Convertir le SWF sélectionné avant la compilation",
                        variable=self.convert_var).pack(anchor="w", pady=(3, 8))
        self._path_row(build, "Icône 3DS (48×48)", self.icon_var, self._browse_icon,
                       "Choisir…")
        self._path_row(build, "Bannière CIA (256×128)", self.banner_var, self._browse_banner,
                       "Choisir…")
        ttk.Label(build,
                  text="Optionnel : toute image (PNG, JPG, BMP, WebP) est automatiquement redimensionnée et convertie en PNG RGBA pour le .3dsx / .cia.",
                  style="Muted.TLabel", wraplength=800).pack(anchor="w", pady=(0, 6))
        self.path_hint = ttk.Label(build, text="", style="Muted.TLabel", wraplength=800)
        self.path_hint.pack(anchor="w", pady=(5, 0))
        ttk.Label(build,
                  text="Les pourcentages décrivent ce SWF converti, pas une note globale de compatibilité Flash.",
                  style="Muted.TLabel", wraplength=800).pack(anchor="w", pady=(8, 0))
        self.target_var.trace_add("write", lambda *_: self._update_hint())

        run_card = self._card(outer, "03  ·  Compilation")
        run_row = ttk.Frame(run_card, style="Card.TFrame")
        run_row.pack(fill="x")
        self.run_button = ttk.Button(run_row, text="  Lancer la préparation  ",
                                     style="Accent.TButton", command=self.start)
        self.run_button.pack(side="left")
        self.progress = ttk.Progressbar(run_row, mode="indeterminate", length=180)
        self.progress.pack(side="left", padx=18)
        ttk.Label(run_row, textvariable=self.status_var, style="Muted.TLabel").pack(side="left")
        self.log = tk.Text(run_card, height=12, bg=FIELD, fg=TEXT, insertbackground=TEXT,
                           relief="flat", padx=12, pady=10, wrap="word",
                           font=("Cascadia Mono", 9), state="disabled")
        self.log.pack(fill="both", expand=True, pady=(13, 0))
        self.log.tag_configure("good", foreground=ACCENT)
        self.log.tag_configure("bad", foreground="#ff8e8e")
        self.log.tag_configure("muted", foreground=MUTED)

        self._update_hint()
        self.root_var.trace_add("write", lambda *_: self._update_hint())
        self.game_var.trace_add("write", lambda *_: self._update_hint())

    def _card(self, parent: ttk.Frame, title: str) -> ttk.Frame:
        wrapper = ttk.Frame(parent, style="Card.TFrame", padding=16)
        wrapper.pack(fill="x", pady=(0, 12))
        ttk.Label(wrapper, text=title, style="Card.TLabel",
                  font=("Segoe UI Semibold", 11)).pack(anchor="w", pady=(0, 12))
        return wrapper

    def _path_row(self, parent: ttk.Frame, label: str, variable: tk.StringVar,
                  command, button_text: str) -> None:
        row = ttk.Frame(parent, style="Card.TFrame")
        row.pack(fill="x", pady=(0, 10))
        ttk.Label(row, text=label, style="Card.TLabel", width=19).pack(side="left", anchor="w")
        ttk.Entry(row, textvariable=variable).pack(side="left", fill="x", expand=True)
        ttk.Button(row, text=button_text, style="Secondary.TButton", command=command).pack(
            side="left", padx=(9, 0))

    def _entry_row(self, parent: ttk.Frame, label: str, variable: tk.StringVar,
                   hint: str) -> None:
        row = ttk.Frame(parent, style="Card.TFrame")
        row.pack(fill="x")
        ttk.Label(row, text=label, style="Card.TLabel", width=19).pack(side="left", anchor="w")
        ttk.Entry(row, textvariable=variable, width=28).pack(side="left")
        ttk.Label(row, text=hint, style="Muted.TLabel").pack(side="left", padx=10)

    def _browse_root(self) -> None:
        chosen = filedialog.askdirectory(title="Dossier du projet Flash3DS",
                                         initialdir=self.root_var.get())
        if chosen:
            self.root_var.set(chosen)

    def _browse_swf(self) -> None:
        chosen = filedialog.askopenfilename(
            title="Choisir un jeu Flash", filetypes=(("Fichiers Flash", "*.swf"),
                                                       ("Tous les fichiers", "*.*")))
        if chosen:
            self.swf_var.set(chosen)

    def _browse_icon(self) -> None:
        chosen = filedialog.askopenfilename(
            title="Choisir une icône 3DS (sera convertie en 48×48 PNG)",
            filetypes=(("Images", "*.png *.jpg *.jpeg *.bmp *.webp"), ("Tous les fichiers", "*.*")))
        if chosen:
            self.icon_var.set(chosen)

    def _browse_banner(self) -> None:
        chosen = filedialog.askopenfilename(
            title="Choisir une bannière CIA (sera convertie en 256×128 PNG)",
            filetypes=(("Images", "*.png *.jpg *.jpeg *.bmp *.webp"), ("Tous les fichiers", "*.*")))
        if chosen:
            self.banner_var.set(chosen)

    def _suggest_game_name(self, *_args) -> None:
        if not self.game_var.get().strip():
            source = Path(self.swf_var.get().strip()).stem.lower()
            slug = re.sub(r"[^a-z0-9_-]+", "-", source).strip("-_")
            if slug:
                self.game_var.set(slug[:48])
        self._update_hint()
        self._schedule_swf_inspection()

    def _schedule_swf_inspection(self) -> None:
        if self.detect_after_id:
            self.after_cancel(self.detect_after_id)
            self.detect_after_id = None
        raw_path = self.swf_var.get().strip()
        self.detected_info = None
        self.detected_path = ""
        if not raw_path:
            self.swf_type_label.configure(text="Aucun SWF analysé.", foreground=MUTED)
            return
        self.swf_type_label.configure(text="Analyse du type de SWF…", foreground=MUTED)
        self.detect_after_id = self.after(350, lambda: self._start_swf_inspection(raw_path))

    def _start_swf_inspection(self, raw_path: str) -> None:
        self.detect_after_id = None
        try:
            path = Path(raw_path).expanduser().resolve()
        except OSError as exc:
            self.queue.put(("detected", (raw_path, {"error": str(exc)})))
            return

        def inspect() -> None:
            try:
                result = detect_swf_type(path)
            except (OSError, ValueError) as exc:
                result = {"error": str(exc)}
            self.queue.put(("detected", (str(path), result)))

        threading.Thread(target=inspect, daemon=True).start()

    def _show_swf_detection(self, payload: object) -> None:
        if not isinstance(payload, tuple) or len(payload) != 2:
            return
        path, result = payload
        if not isinstance(path, str) or not isinstance(result, dict):
            return
        try:
            current = str(Path(self.swf_var.get().strip()).expanduser().resolve())
        except OSError:
            current = self.swf_var.get().strip()
        if current != path:
            return
        self.detected_path = path
        self.detected_info = result
        if "error" in result:
            self.swf_type_label.configure(text=f"SWF invalide : {result['error']}",
                                          foreground="#ff8e8e")
        elif result.get("avm2"):
            emb = int(result.get("embedded_swfs", 0))
            extra = f" · {emb} SWF embarqué(s) détecté(s) (preloader)" if emb else ""
            self.swf_type_label.configure(
                text=f"AVM2 / ActionScript 3 détecté (SWF {result['version']}) — support expérimental (avm2.bin){extra}.",
                foreground="#ffd166")
        else:
            self.swf_type_label.configure(
                text=f"AVM1 détecté (ActionScript 1/2, SWF {result['version']}).",
                foreground=ACCENT)

    def _update_hint(self) -> None:
        root = Path(self.root_var.get().strip() or ".")
        game = self.game_var.get().strip() or "<jeu>"
        target = self.target_var.get()
        output = root / "games" / game / "romfs" if target == "assets" else root / "dist" / game
        self.path_hint.configure(text=f"Dossier des données : {root / 'games' / game / 'romfs'}\n"
                                      f"Sortie du build : {output}")

    def _append(self, text: str, tag: str | None = None) -> None:
        self.log.configure(state="normal")
        self.log.insert("end", text + "\n", tag or "")
        self.log.see("end")
        self.log.configure(state="disabled")

    def start(self) -> None:
        if self.running:
            return
        root = Path(self.root_var.get().strip()).expanduser().resolve()
        game = self.game_var.get().strip()
        swf_text = self.swf_var.get().strip()
        swf = Path(swf_text).expanduser().resolve() if swf_text else None
        target = self.target_var.get()
        if not GAME_RE.fullmatch(game):
            messagebox.showerror("Identifiant invalide",
                                 "Utilise des minuscules, chiffres, tirets et underscores.")
            return
        if not (root / "tools" / "swf2f3d.py").is_file():
            messagebox.showerror("Dossier incorrect", "Choisis le dossier Flash3DS qui contient tools/swf2f3d.py.")
            return
        if self.convert_var.get() and (swf is None or not swf.is_file()):
            messagebox.showerror("SWF manquant", "Choisis un fichier SWF pour lancer la conversion.")
            return
        if target != "assets" and not (root / "tools" / "package_offline.ps1").is_file():
            messagebox.showerror("Script manquant", "Le script tools/package_offline.ps1 est introuvable.")
            return
        if target == "assets" and not self.convert_var.get():
            messagebox.showerror("Action manquante", "Pour générer les données, coche la conversion du SWF.")
            return
        if self.convert_var.get() and swf is not None:
            try:
                if self.detected_path == str(swf) and self.detected_info is not None:
                    info = self.detected_info
                else:
                    info = detect_swf_type(swf)
            except (OSError, ValueError) as exc:
                messagebox.showerror("SWF illisible", f"Le fichier ne peut pas être analysé :\n{exc}")
                return
            self.detected_path = str(swf)
            self.detected_info = info
            self._show_swf_detection((str(swf), info))
            if "error" in info:
                messagebox.showerror("SWF illisible", f"Le SWF est invalide :\n{info['error']}")
                return
            if info.get("avm2"):
                self._append(
                    "AVM2 / ActionScript 3 détecté : conversion en mode expérimental (export timeline.bin + avm2.bin).",
                    "muted",
                )
        icon_text = self.icon_var.get().strip()
        banner_text = self.banner_var.get().strip()
        icon_src = Path(icon_text).expanduser().resolve() if icon_text else None
        banner_src = Path(banner_text).expanduser().resolve() if banner_text else None
        if icon_src is not None and not icon_src.is_file():
            messagebox.showerror("Icône introuvable", f"Le fichier icône n'existe pas :\n{icon_src}")
            return
        if banner_src is not None and not banner_src.is_file():
            messagebox.showerror("Bannière introuvable", f"Le fichier bannière n'existe pas :\n{banner_src}")
            return
        self.running = True
        self.run_button.configure(state="disabled")
        self.progress.start(12)
        self.status_var.set("Préparation en cours…")
        self._append(f"Projet : {game}", "good")
        self._append("Tout le traitement se fait sur cet ordinateur.", "muted")
        self.worker = threading.Thread(target=self._run_pipeline,
                                       args=(root, game, swf, target, self.convert_var.get(),
                                             icon_src, banner_src),
                                       daemon=True)
        self.worker.start()

    def _run_pipeline(self, root: Path, game: str, swf: Path | None, target: str,
                      convert_swf: bool, icon_src: Path | None, banner_src: Path | None) -> None:
        try:
            game_dir = root / "games" / game
            if not game_dir.exists():
                self._run_command([sys.executable, str(root / "tools" / "new_game.py"), game], root)
            if icon_src is not None:
                self.queue.put(("status", "Conversion de l'icône 3DS (48×48 PNG)…"))
                convert_3ds_image(icon_src, game_dir / "icon.png", (48, 48))
                self.queue.put(("line", f"Icône convertie -> {game_dir / 'icon.png'} (48×48 RGBA PNG)"))
            if banner_src is not None:
                self.queue.put(("status", "Conversion de la bannière CIA (256×128 PNG)…"))
                convert_3ds_image(banner_src, game_dir / "banner.png", (256, 128))
                self.queue.put(("line", f"Bannière convertie -> {game_dir / 'banner.png'} (256×128 RGBA PNG)"))
            if target == "assets":
                romfs = game_dir / "romfs"
                self._run_command([sys.executable, str(root / "tools" / "swf2f3d.py"),
                                   str(swf), str(romfs), "--font-dir", str(romfs / "fonts")], root)
                analyzer = root / "tools" / "analyze_controls.py"
                if analyzer.is_file():
                    self._run_command([sys.executable, str(analyzer), game, str(swf), "--apply"], root)
            else:
                powershell = "powershell.exe" if sys.platform == "win32" else "pwsh"
                command = [powershell, "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                           str(root / "tools" / "package_offline.ps1"), "-Game", game,
                           "-Target", target]
                if swf is not None and convert_swf:
                    command.extend(("-Swf", str(swf)))
                self._run_command(command, root)
            self._queue_conversion_summary(root / "games" / game / "romfs" / "conversion-report.json")
            message = "Préparation terminée."
            if target == "all" and not Path("C:/devkitPro/devkitARM").exists():
                message = "Préparation terminée pour PC ; le build 3DS a été ignoré (devkitPro absent)."
            self.queue.put(("done", message))
        except (OSError, RuntimeError) as exc:
            self.queue.put(("error", str(exc)))

    def _queue_conversion_summary(self, report_path: Path) -> None:
        if not report_path.is_file():
            return
        try:
            report = json.loads(report_path.read_text(encoding="utf-8"))
            converted = int(report.get("root_frames_converted", 0))
            declared = int(report.get("frames_in_header", 0))
            skipped_scripts = int(report.get("action_scripts_skipped", 0))
            unsupported = report.get("unsupported_features", {})
            unsupported_count = sum(int(value) for value in unsupported.values()) \
                if isinstance(unsupported, dict) else 0
            if declared > 0:
                percent = 100.0 * converted / declared
                self.queue.put(("line", f"Frames converties : {converted}/{declared} ({percent:.1f} %)."))
            else:
                self.queue.put(("line", f"Frames converties : {converted} (total déclaré indisponible)."))
            self.queue.put(("line", f"Scripts AVM1 ignorés : {skipped_scripts}."))
            self.queue.put(("line", f"Occurrences signalées comme non prises en charge : {unsupported_count}."))
            self.queue.put(("line", f"Rapport détaillé : {report_path}"))
        except (OSError, ValueError, TypeError) as exc:
            self.queue.put(("line", f"Rapport de conversion illisible : {exc}"))

    def _run_command(self, command: list[str], cwd: Path) -> None:
        self.queue.put(("status", f"Exécution : {Path(command[1]).name if len(command) > 1 else command[0]}"))
        self.queue.put(("line", "> " + subprocess.list2cmdline(command)))
        startupinfo = None
        creationflags = 0
        if sys.platform == "win32":
            startupinfo = subprocess.STARTUPINFO()
            startupinfo.dwFlags |= subprocess.STARTF_USESHOWWINDOW
            creationflags = subprocess.CREATE_NO_WINDOW
        process = subprocess.Popen(command, cwd=cwd, stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True, encoding="utf-8",
                                   errors="replace", bufsize=1, startupinfo=startupinfo,
                                   creationflags=creationflags)
        assert process.stdout is not None
        for line in process.stdout:
            self.queue.put(("line", line.rstrip()))
        code = process.wait()
        if code:
            raise RuntimeError(f"La commande a échoué (code {code}). Consulte le journal ci-dessus.")

    def _poll_queue(self) -> None:
        self.after(120, self._poll_queue)
        try:
            while True:
                kind, value = self.queue.get_nowait()
                if kind == "line":
                    self._append(value)
                elif kind == "status":
                    self.status_var.set(str(value))
                elif kind == "detected":
                    self._show_swf_detection(value)
                elif kind == "error":
                    self._finish(False, str(value))
                    return
                elif kind == "done":
                    self._finish(True, str(value))
                    return
        except queue.Empty:
            pass

    def _finish(self, success: bool, message: str) -> None:
        self.running = False
        self.progress.stop()
        self.run_button.configure(state="normal")
        self.status_var.set(message)
        self._append(message, "good" if success else "bad")
        if success:
            self._append("Les rapports de conversion se trouvent dans le dossier ROMFS.", "muted")
            messagebox.showinfo("Terminé", message)
        else:
            messagebox.showerror("Échec de la préparation", message)


if __name__ == "__main__":
    CompilerApp().mainloop()
