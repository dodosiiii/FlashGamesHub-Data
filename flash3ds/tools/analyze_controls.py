#!/usr/bin/env python3
"""Inspect SWF controls and recommend a Nintendo 3DS input layout."""

import argparse
import collections
import json
import re
import struct
import sys
from pathlib import Path

from tools.swf2f3d import (
    BitReader,
    SWFError,
    decompress_swf,
    parse_define_font2_codes,
    parse_place_object2,
    parse_place_object3,
    parse_tag_records,
    read_matrix_at,
    read_rect,
)


ROOT = Path(__file__).resolve().parents[1]
KEY_ALIASES = {
    "ARROWUP": "UP",
    "ARROWDOWN": "DOWN",
    "ARROWLEFT": "LEFT",
    "ARROWRIGHT": "RIGHT",
    "RETURN": "ENTER",
    "ESC": "ESCAPE",
    "CTRL": "CONTROL",
    "SPACEBAR": "SPACE",
}
ACTION_KEYS = ("SPACE", "Z", "X", "C", "ENTER", "V", "B", "A", "SHIFT", "CONTROL")
SCRIPT_KEY_NAMES = {
    "UP", "DOWN", "LEFT", "RIGHT", "SPACE", "ENTER", "ESCAPE", "SHIFT", "CONTROL",
    *tuple("ABCDEFGHIJKLMNOPQRSTUVWXYZ"),
}


def _read_static_text(payload: bytes, fonts: dict[int, list[str]], alpha: bool) -> str:
    if len(payload) < 7:
        raise SWFError("DefineText tronqué pendant l'analyse des commandes")
    _, offset = read_rect(payload, 2)
    _, offset = read_matrix_at(payload, offset)
    if offset + 2 > len(payload):
        raise SWFError("tailles de glyphes DefineText absentes")
    glyph_bits, advance_bits = payload[offset], payload[offset + 1]
    offset += 2
    if glyph_bits > 32 or advance_bits > 32:
        raise SWFError("largeur de glyphe DefineText invalide")

    font_id = 0
    previous_y = None
    text = []
    while offset < len(payload):
        flags = payload[offset]
        offset += 1
        if flags == 0:
            break
        if not flags & 0x80:
            raise SWFError("enregistrement de texte DefineText invalide")
        if flags & 0x08:
            if offset + 2 > len(payload):
                raise SWFError("FontID DefineText tronqué")
            font_id = struct.unpack_from("<H", payload, offset)[0]
            offset += 2
        if flags & 0x04:
            color_size = 4 if alpha else 3
            if offset + color_size > len(payload):
                raise SWFError("TextColor DefineText tronquée")
            offset += color_size
        x_offset = 0
        y_offset = previous_y
        if flags & 0x01:
            if offset + 2 > len(payload):
                raise SWFError("XOffset DefineText tronqué")
            x_offset = struct.unpack_from("<h", payload, offset)[0]
            offset += 2
        if flags & 0x02:
            if offset + 2 > len(payload):
                raise SWFError("YOffset DefineText tronqué")
            y_offset = struct.unpack_from("<h", payload, offset)[0]
            offset += 2
        if flags & 0x08:
            if offset + 2 > len(payload):
                raise SWFError("TextHeight DefineText tronqué")
            offset += 2
        if offset >= len(payload):
            raise SWFError("GlyphCount DefineText absent")
        glyph_count = payload[offset]
        offset += 1
        reader = BitReader(payload[offset:])
        glyph_map = fonts.get(font_id, [])
        glyphs = []
        for _ in range(glyph_count):
            glyph_index = reader.read(glyph_bits) if glyph_bits else 0
            if advance_bits:
                reader.signed(advance_bits)
            if glyph_index < len(glyph_map):
                glyphs.append(glyph_map[glyph_index])
        reader.align()
        offset += reader.byte_position
        if glyphs:
            if previous_y is not None and y_offset is not None and y_offset != previous_y:
                text.append("\n")
            elif x_offset and text:
                text.append(" ")
            text.extend(glyphs)
        previous_y = y_offset
    return "".join(text).strip()


def _action_strings(data: bytes, depth: int = 0) -> list[str]:
    if depth > 32:
        raise SWFError("imbrication d'actions AVM1 trop profonde")
    strings = []
    offset = 0
    constants = []
    while offset < len(data):
        opcode = data[offset]
        offset += 1
        if opcode == 0:
            if any(data[offset:]):
                continue
            break
        if opcode < 0x80:
            action_data = b""
        else:
            if offset + 2 > len(data):
                break
            length = struct.unpack_from("<H", data, offset)[0]
            offset += 2
            end = offset + length
            if end > len(data):
                break
            action_data = data[offset:end]
            offset = end

        if opcode == 0x88 and len(action_data) >= 2:
            count = struct.unpack_from("<H", action_data)[0]
            cursor = 2
            values = []
            for _ in range(count):
                end = action_data.find(b"\0", cursor)
                if end < 0:
                    break
                values.append(action_data[cursor:end].decode("latin-1", errors="replace"))
                cursor = end + 1
            constants = values
        elif opcode == 0x96:
            cursor = 0
            while cursor < len(action_data):
                value_type = action_data[cursor]
                cursor += 1
                if value_type == 0:
                    end = action_data.find(b"\0", cursor)
                    if end < 0:
                        break
                    strings.append(action_data[cursor:end].decode("latin-1", errors="replace"))
                    cursor = end + 1
                elif value_type in (1, 6, 7):
                    cursor += 8 if value_type == 6 else 4
                elif value_type in (2, 3):
                    continue
                elif value_type in (4, 5):
                    cursor += 1
                elif value_type == 8:
                    if cursor >= len(action_data):
                        break
                    index = action_data[cursor]
                    cursor += 1
                    if index < len(constants):
                        strings.append(constants[index])
                elif value_type == 9:
                    if cursor + 2 > len(action_data):
                        break
                    index = struct.unpack_from("<H", action_data, cursor)[0]
                    cursor += 2
                    if index < len(constants):
                        strings.append(constants[index])
                else:
                    break
        elif opcode in (0x8E, 0x9B):
            cursor = action_data.find(b"\0")
            if cursor >= 0 and cursor + 3 <= len(action_data):
                cursor += 1
                parameter_count = struct.unpack_from("<H", action_data, cursor)[0]
                cursor += 2
                if opcode == 0x8E:
                    cursor += 3
                for _ in range(parameter_count):
                    if opcode == 0x8E:
                        cursor += 1
                    end = action_data.find(b"\0", cursor)
                    if end < 0:
                        cursor = len(action_data)
                        break
                    cursor = end + 1
                if cursor + 2 <= len(action_data):
                    code_size = struct.unpack_from("<H", action_data, cursor)[0]
                    cursor += 2
                    if cursor + code_size == len(action_data):
                        strings.extend(_action_strings(
                            action_data[cursor:cursor + code_size], depth + 1
                        ))
    return strings


def _normalize_key(value: str) -> str | None:
    token = re.sub(r"[^A-Z0-9]", "", value.upper())
    token = KEY_ALIASES.get(token, token)
    if token in {
        "UP", "DOWN", "LEFT", "RIGHT", "W", "A", "S", "D",
        "SPACE", "ENTER", "ESCAPE", "SHIFT", "CONTROL", "Z", "X", "C", "V",
        *tuple("ABCDEFGHIJKLMNOPQRSTUVWXYZ"),
    }:
        return token
    return None


def _keys_from_labels(labels: list[str]) -> set[str]:
    keys = set()
    for label in labels:
        lower = label.lower()
        if re.search(r"\bwasd\b", lower):
            keys.update(("W", "A", "S", "D"))
        if re.search(r"\barrows?\s+keys?\b|\b(?:up|down|left|right)\s+arrow\b", lower):
            for key in ("UP", "DOWN", "LEFT", "RIGHT"):
                if re.search(rf"\b{key.lower()}\b", lower):
                    keys.add(key)
        if re.search(r"\b(?:press|hold|use|hit)\s+(?:(?:the|your)\s+)?space(?:bar)?\b"
                      r"|\bspace(?:bar)?\s+key\b", lower):
            keys.add("SPACE")
        for key in ("enter", "escape", "esc", "shift", "control", "ctrl"):
            if re.search(
                rf"\b(?:press|hold|use|hit)\s+(?:(?:the|your)\s+)?{key}\b"
                rf"|\b{key}\s+key\b",
                lower,
            ):
                keys.add(KEY_ALIASES.get(key.upper(), key.upper()))
        for key in "abcdefghijklmnopqrstuvwxyz":
            if re.search(
                rf"\b(?:press|hold|use|hit)\s+(?:(?:the|your)\s+)?(?:key\s+)?{key}\b"
                rf"|\b{key}\s+(?:key|button)\b"
                rf"|\b{key}\s+to\s+(?:pause|resume|continue|start|select|move|jump|fire)\b",
                lower,
            ):
                keys.add(key.upper())
        if re.search(r"\b(?:pause|resume)\b", lower):
            keys.add("P")
    return keys


def _recommendation(
    keys: set[str],
    label_keys: set[str],
    labels: list[str],
    has_clickable_ui: bool,
    mouse_events: int,
) -> dict:
    found = set(keys)
    arrow_keys = found & {"UP", "DOWN", "LEFT", "RIGHT"}
    wasd_keys = found & {"W", "A", "S", "D"}
    has_directions = bool(arrow_keys or wasd_keys)
    cursor = "touch" if has_clickable_ui or mouse_events or not has_directions else "stick"
    mapping = {}
    direction_pairs = (
        ("UP", "W", "UP"),
        ("DOWN", "S", "DOWN"),
        ("LEFT", "A", "LEFT"),
        ("RIGHT", "D", "RIGHT"),
    )
    if arrow_keys:
        mapping.update(
            (f"DPAD_{dpad}", arrow)
            for arrow, _, dpad in direction_pairs if arrow in arrow_keys
        )
    elif wasd_keys:
        mapping.update(
            (f"DPAD_{dpad}", wasd)
            for _, wasd, dpad in direction_pairs if wasd in wasd_keys
        )
    if arrow_keys and wasd_keys:
        mapping.update(
            (f"CIRCLE_{dpad}", wasd)
            for _, wasd, dpad in direction_pairs if wasd in wasd_keys
        )
    elif wasd_keys:
        mapping.update(
            (f"CIRCLE_{dpad}", wasd)
            for _, wasd, dpad in direction_pairs if wasd in wasd_keys
        )

    pause_keys = [key for key in ("ESCAPE", "P", "ENTER") if key in found]
    for button, key in zip(("START", "SELECT"), pause_keys):
        mapping[button] = key
    unassigned_pause_keys = pause_keys[2:]

    occupied = set(mapping.values())
    action_keys = [
        key for key in ACTION_KEYS
        if key in found and key not in occupied and key not in pause_keys
    ]
    for button, key in zip(("A", "B", "X", "Y"), action_keys):
        mapping[button] = key
        occupied.add(key)
    remaining = [
        key for key in sorted(found)
        if key not in occupied and key not in pause_keys
        and key not in {"UP", "DOWN", "LEFT", "RIGHT", "W", "A", "S", "D"}
    ]
    remaining_buttons = ("L", "R", "ZL", "ZR", "CSTICK_UP", "CSTICK_DOWN",
                         "CSTICK_LEFT", "CSTICK_RIGHT")
    for button, key in zip(remaining_buttons, remaining):
        mapping[button] = key
    unmapped_keys = unassigned_pause_keys + remaining[len(remaining_buttons):]

    confidence = (
        "high" if mouse_events or label_keys
        else "medium" if has_clickable_ui or found
        else "low"
    )
    rationale = []
    if has_clickable_ui or mouse_events:
        rationale.append("Le SWF contient des boutons ou des événements de souris : l'écran tactile est le pointage principal.")
    if has_directions:
        if arrow_keys:
            rationale.append("Les flèches détectées sont attribuées à la croix directionnelle.")
        if wasd_keys:
            rationale.append("WASD est attribué au Circle Pad.")
    if action_keys:
        rationale.append(f"La touche d'action prioritaire {action_keys[0]} est attribuée à A.")
    if "ESCAPE" in found:
        rationale.append("Échap est attribuée à START pour le menu ou la pause.")
    if not rationale:
        rationale.append("Aucune commande explicite n'a été détectée ; le profil reste une proposition prudente.")
    return {
        "cursor": cursor,
        "keys": mapping,
        "action_key_codes": [
            code for code in (_flash_key_code(key) for key in action_keys) if code
        ],
        "unmapped_keys": unmapped_keys,
        "unmapped_key_codes": sorted(_flash_key_code(key) for key in unmapped_keys),
        "confidence": confidence,
        "rationale": rationale,
        "ini_snippet": (
            "[input]\n"
            f"cursor={cursor}\n\n"
            + ("[keys]\n" + "".join(f"{button}={key.lower()}\n" for button, key in mapping.items())
               if mapping else "")
        ),
    }


def _flash_key_code(key: str) -> int:
    special_codes = {
        "BACKSPACE": 8,
        "TAB": 9,
        "ENTER": 13,
        "SHIFT": 16,
        "CONTROL": 17,
        "ESCAPE": 27,
        "SPACE": 32,
        "LEFT": 37,
        "UP": 38,
        "RIGHT": 39,
        "DOWN": 40,
    }
    if key in special_codes:
        return special_codes[key]
    if len(key) == 1 and key.isascii() and key.isalnum():
        return ord(key.upper())
    return 0


def analyze_swf(data: bytes, game_id: str, swf_name: str) -> dict:
    version, body = decompress_swf(data)
    _, offset = read_rect(body)
    if offset + 4 > len(body):
        raise SWFError("en-tête SWF incomplet")
    fps_raw = struct.unpack_from("<H", body, offset)[0]
    root_records = parse_tag_records(body[offset + 4:])

    all_records = []
    pending = [(root_records, 0)]
    while pending:
        records, depth = pending.pop()
        if depth > 32:
            raise SWFError("imbrication de sprites trop profonde pendant l'analyse")
        all_records.extend(records)
        for code, payload in records:
            if code == 39:
                if len(payload) < 4:
                    raise SWFError("DefineSprite tronqué")
                pending.append((parse_tag_records(payload[4:]), depth + 1))

    fonts = {}
    for code, payload in all_records:
        if code in (48, 75):
            font_id, glyphs = parse_define_font2_codes(payload)
            fonts[font_id] = glyphs
    labels = []
    for code, payload in all_records:
        if code in (11, 33):
            text = _read_static_text(payload, fonts, alpha=code == 33)
            if text:
                labels.append(text[:160])

    tag_counts = collections.Counter(code for code, _ in all_records)
    script_strings = []
    pointer_events = 0
    key_codes = set()
    keyboard_event_count = 0
    buttons = []
    for code, payload in all_records:
        if code in (7, 34) and len(payload) >= 2:
            buttons.append({
                "character_id": struct.unpack_from("<H", payload)[0],
                "tag": "DefineButton2" if code == 34 else "DefineButton",
            })
        if code in (12,):
            script_strings.extend(_action_strings(payload))
        elif code == 59 and len(payload) >= 2:
            script_strings.extend(_action_strings(payload[2:]))
        elif code in (26, 70):
            if code == 26:
                _, _, _, _, _, _, _, actions = parse_place_object2(payload, version)
            else:
                _, _, _, _, _, _, _, _, _, actions, _, _ = parse_place_object3(payload, version)
            for flags, key_code, bytecode in actions:
                script_strings.extend(_action_strings(bytecode))
                if flags & (0x00000003 | 0x00020000):
                    keyboard_event_count += 1
                    if flags & 0x00020000 and key_code:
                        key_codes.add(key_code)
                if flags & 0x00003F3C:
                    pointer_events += 1

    normalized_strings = [value.strip() for value in script_strings if value.strip()]
    normalized_script_strings = {value.casefold() for value in normalized_strings}
    keyboard_api = (
        "key" in normalized_script_strings
        and bool(normalized_script_strings & {"isdown", "getcode", "getascii"})
    ) or bool(normalized_script_strings & {"onkeydown", "onkeyup", "keycode"})
    script_keys = {
        key for value in normalized_strings
        if (key := _normalize_key(value)) in SCRIPT_KEY_NAMES
    } if keyboard_api or keyboard_event_count else set()
    key_code_names = {
        8: "BACKSPACE",
        9: "TAB",
        13: "ENTER",
        16: "SHIFT",
        17: "CONTROL",
        27: "ESCAPE",
        32: "SPACE",
        37: "LEFT",
        38: "UP",
        39: "RIGHT",
        40: "DOWN",
    }
    script_keys.update(
        key_code_names.get(
            code,
            chr(code).upper() if 48 <= code <= 57 or 65 <= code <= 90 else "",
        )
        for code in key_codes
    )
    script_keys.discard("")
    label_keys = _keys_from_labels(labels)
    detected_keys = script_keys | label_keys
    mouse_instruction = any(
        re.search(r"\b(click|mouse|tap)\b", label, re.IGNORECASE)
        for label in labels
    )
    has_clickable_ui = bool(buttons or pointer_events or mouse_instruction)
    recommendation = _recommendation(
        detected_keys, label_keys, labels, has_clickable_ui, pointer_events
    )

    prioritized_labels = [
        label for label in labels
        if re.search(
            r"\b(?:arrow|arrows|wasd|spacebar|space key|press enter|press escape|"
            r"press esc|press shift|press control|click|mouse|tap)\b",
            label,
            re.IGNORECASE,
        )
    ]
    visible_labels = (prioritized_labels + [label for label in labels if label not in prioritized_labels])[:100]
    warnings = [
        "Détection statique : un texte de bouton peut être dessiné en image et ne pas apparaître dans les chaînes SWF.",
        "Vérifiez le mappage en jeu : les commandes calculées ou chargées depuis un fichier externe peuvent ne pas être détectées.",
    ]
    if not detected_keys:
        warnings.append("Aucune touche précise n'a pu être déduite ; les boutons SWF ne révèlent pas toujours leur action.")
    if keyboard_api and script_keys and not label_keys:
        warnings.append(
            "Les touches viennent de chaînes AVM1 ; confirmez qu'elles sont réellement "
            "utilisées comme commandes avant d'appliquer le mappage."
        )
    if not buttons and not pointer_events:
        warnings.append("Aucun bouton SWF ni événement de souris n'a été trouvé ; le curseur proposé est une valeur de repli.")

    return {
        "schema_version": 1,
        "game": game_id,
        "source_swf": Path(swf_name).name,
        "movie": {
            "version": version,
            "fps": round(fps_raw / 256, 3),
        },
        "observed": {
            "buttons": {
                "define_button": tag_counts[7],
                "define_button2": tag_counts[34],
                "items_total": len(buttons),
                "items": buttons[:500],
            },
            "pointer_clip_events": pointer_events,
            "keyboard_clip_events": keyboard_event_count,
            "keyboard_api_detected": keyboard_api,
            "mouse_instruction_detected": mouse_instruction,
            "flash_key_codes": sorted(key_codes),
            "visible_text_total": len(labels),
            "visible_text": visible_labels,
            "script_strings": normalized_strings[:100],
            "keyboard_keys": sorted(script_keys),
            "label_keys": sorted(label_keys),
            "detected_keys": sorted(detected_keys),
            "detected_key_codes": sorted(
                code for code in (_flash_key_code(key) for key in detected_keys) if code
            ),
        },
        "recommendation": recommendation,
        "warnings": warnings,
    }


def _merge_ini_recommendation(text: str, recommendation: dict) -> str:
    updates = {
        "input": {"cursor": recommendation["cursor"]},
        "keys": recommendation["keys"],
    }
    lines = text.splitlines()
    for section, values in updates.items():
        if not values:
            continue
        header = f"[{section}]"
        section_start = next(
            (index for index, line in enumerate(lines)
             if line.strip().lower() == header),
            None,
        )
        if section_start is None:
            if lines and lines[-1].strip():
                lines.append("")
            lines.extend((header, *(f"{key}={value.lower()}" for key, value in values.items())))
            continue
        section_end = next(
            (index for index in range(section_start + 1, len(lines))
             if lines[index].strip().startswith("[") and lines[index].strip().endswith("]")),
            len(lines),
        )
        for key, value in values.items():
            existing = next(
                (index for index in range(section_start + 1, section_end)
                 if "=" in lines[index] and lines[index].split("=", 1)[0].strip().lower() == key.lower()),
                None,
            )
            updated_line = f"{key}={value.lower()}"
            if existing is None:
                lines.insert(section_end, updated_line)
                section_end += 1
            else:
                lines[existing] = updated_line
    return "\n".join(lines).rstrip() + "\n"


def _game_id_from_swf(path: Path) -> str:
    return re.sub(r"\s*\((\d+)\)$", r"-\1", path.stem).lower()


def _swf_sort_key(path: Path) -> tuple:
    number = re.match(r"\d+", path.stem)
    variant = re.search(r"\((\d+)\)", path.stem)
    if number:
        return (0, int(number.group()), int(variant.group(1)) if variant else 0, path.name.lower())
    return (1, path.name.lower())


def _analyze_batch(source_dir: Path, output_dir: Path) -> tuple[int, list[dict]]:
    if not source_dir.is_dir():
        raise FileNotFoundError(f"Dossier SWF introuvable : {source_dir}")
    paths = sorted(source_dir.glob("*.swf"), key=_swf_sort_key)
    if not paths:
        raise FileNotFoundError(f"Aucun fichier .swf trouvé dans : {source_dir}")
    output_dir.mkdir(parents=True, exist_ok=True)

    summaries = []
    errors = []
    used_ids = set()
    for path in paths:
        game_id = _game_id_from_swf(path)
        if game_id in used_ids:
            errors.append({"source": path.name, "error": f"identifiant de rapport dupliqué : {game_id}"})
            continue
        used_ids.add(game_id)
        try:
            report = analyze_swf(path.read_bytes(), game_id, path.name)
        except (OSError, SWFError, struct.error) as exc:
            errors.append({"source": path.name, "error": str(exc)})
            print(f"Erreur {path.name} : {exc}", file=sys.stderr)
            continue
        report_path = output_dir / f"{game_id}.json"
        report_path.write_text(
            json.dumps(report, indent=2, ensure_ascii=False) + "\n",
            encoding="utf-8",
        )
        observed = report["observed"]
        recommendation = report["recommendation"]
        summaries.append({
            "game": game_id,
            "source": path.name,
            "report": report_path.name,
            "button_assets": observed["buttons"]["items_total"],
            "visible_text_items": observed["visible_text_total"],
            "pointer_events": observed["pointer_clip_events"],
            "keyboard_events": observed["keyboard_clip_events"],
            "keyboard_keys": observed["keyboard_keys"],
            "label_keys": observed["label_keys"],
            "cursor": recommendation["cursor"],
            "mapping": recommendation["keys"],
            "confidence": recommendation["confidence"],
            "warnings": report["warnings"],
        })
        print(
            f"OK {path.name} : {recommendation['confidence']} / "
            f"{recommendation['cursor']} / {recommendation['keys'] or 'aucune touche'}"
        )
    index = {
        "source_folder": str(source_dir.resolve()),
        "analyzed": len(summaries),
        "errors": errors,
        "games": summaries,
    }
    (output_dir / "index.json").write_text(
        json.dumps(index, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )
    print(
        f"Bilan : {len(summaries)}/{len(paths)} SWF analysés, "
        f"{len(errors)} erreur(s). Rapports : {output_dir.resolve()}"
    )
    return (1 if errors else 0), errors


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", nargs="?", help="identifiant d'un jeu existant dans games/")
    parser.add_argument("swf", nargs="?", type=Path, help="fichier SWF original")
    parser.add_argument("--output", type=Path, help="chemin du rapport JSON")
    parser.add_argument("--batch", type=Path, help="analyser tous les .swf directement dans ce dossier")
    parser.add_argument("--output-dir", type=Path, help="dossier des rapports du mode batch")
    parser.add_argument(
        "--apply",
        action="store_true",
        help="appliquer le curseur et les touches détectées à game.ini",
    )
    args = parser.parse_args()
    if args.batch:
        if args.game or args.swf or args.output or args.apply:
            parser.error("--batch ne peut pas être combiné avec les arguments d'un seul jeu")
        try:
            result, _ = _analyze_batch(
                args.batch,
                args.output_dir or ROOT / "controls-reports",
            )
        except OSError as exc:
            print(f"Erreur d'analyse des commandes : {exc}", file=sys.stderr)
            return 1
        return result
    if not args.game or not args.swf:
        parser.error("fournir GAME et SWF, ou utiliser --batch DOSSIER")
    if args.output_dir:
        parser.error("--output-dir est réservé au mode --batch")
    if not re.fullmatch(r"[a-z0-9][a-z0-9_-]*", args.game):
        parser.error("l'identifiant du jeu doit contenir seulement a-z, 0-9, _ ou -")

    try:
        report = analyze_swf(args.swf.read_bytes(), args.game, str(args.swf))
        output = args.output or ROOT / "games" / args.game / "controls.json"
        if args.apply:
            game_dir = ROOT / "games" / args.game
            config_paths = [game_dir / "game.ini"]
            romfs_config = game_dir / "romfs" / "game.ini"
            if romfs_config.exists():
                config_paths.append(romfs_config)
            updated_configs = [
                (path, _merge_ini_recommendation(
                    path.read_text(encoding="utf-8"), report["recommendation"]
                ))
                for path in config_paths
            ]
            for path, content in updated_configs:
                path.write_text(content, encoding="utf-8")
        output.parent.mkdir(parents=True, exist_ok=True)
        serialized_report = json.dumps(report, indent=2, ensure_ascii=False) + "\n"
        output.write_text(serialized_report, encoding="utf-8")
        romfs_report = ROOT / "games" / args.game / "romfs" / "controls.json"
        romfs_report.parent.mkdir(parents=True, exist_ok=True)
        romfs_report.write_text(serialized_report, encoding="utf-8")
    except (OSError, SWFError, struct.error) as exc:
        print(f"Erreur d'analyse des commandes : {exc}", file=sys.stderr)
        return 1

    print(f"Rapport des commandes écrit : {output}")
    if args.apply:
        print("Mappage proposé appliqué à game.ini" +
              (" et romfs/game.ini." if (ROOT / "games" / args.game / "romfs" / "game.ini").exists()
               else "."))
    print(f"Curseur proposé : {report['recommendation']['cursor']}")
    print("Mappage proposé :", report["recommendation"]["keys"] or "aucun")
    print("Les propositions restent à valider en jeu.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
