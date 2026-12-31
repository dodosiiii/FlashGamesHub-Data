#!/usr/bin/env python3
"""Convert and inspect every SWF in a directory; write a machine-readable report."""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.analyze_controls import analyze_swf


SKIP_AUDIO = False


def game_id(path: Path) -> str:
    value = re.sub(r"[^a-z0-9_-]+", "-", path.stem.lower()).strip("-")
    return value or "game"


def run_one(source: Path, output_root: Path, timeout: int | None) -> dict:
    name = game_id(source)
    target = output_root / name
    target.mkdir(parents=True, exist_ok=True)
    row: dict = {"file": source.name, "id": name, "conversion": "pending"}
    start = time.perf_counter()
    try:
        controls = analyze_swf(source.read_bytes(), name, str(source))
        (target / "controls.json").write_text(
            json.dumps(controls, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
        )
        row["controls"] = controls.get("recommendation", {})
    except Exception as exc:  # Keep the batch going and record per-file failures.
        row["controls_error"] = f"{type(exc).__name__}: {exc}"

    command = [sys.executable, str(ROOT / "tools" / "swf2f3d.py"), str(source), str(target)]
    if SKIP_AUDIO:
        command.append("--skip-audio-export")
    try:
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=timeout)
        row["conversion"] = "ok" if result.returncode == 0 else "failed"
        row["conversion_exit"] = result.returncode
        row["conversion_stdout"] = result.stdout[-3000:]
        row["conversion_stderr"] = result.stderr[-3000:]
    except subprocess.TimeoutExpired:
        row["conversion"] = "timeout"
    except OSError as exc:
        row["conversion"] = "failed"
        row["conversion_stderr"] = str(exc)

    report_path = target / "conversion-report.json"
    if report_path.is_file():
        try:
            row["conversion_report"] = json.loads(report_path.read_text(encoding="utf-8-sig"))
        except (OSError, json.JSONDecodeError) as exc:
            row["report_error"] = str(exc)
    timeline = target / "timeline.bin"
    row["timeline_exists"] = timeline.is_file()
    row["timeline_bytes"] = timeline.stat().st_size if timeline.is_file() else 0
    row["elapsed_seconds"] = round(time.perf_counter() - start, 3)
    return row


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("swf_dir", type=Path, nargs="?", default=ROOT.parent / "game swf")
    parser.add_argument("--output", type=Path, default=ROOT / "build" / "all-game-checks")
    parser.add_argument("--timeout", type=int, default=180, help="conversion timeout per SWF in seconds")
    parser.add_argument("--no-timeout", action="store_true", help="laisser chaque conversion aller jusqu'à sa fin")
    parser.add_argument("--resume", action="store_true", help="reprendre en sautant les SWF déjà terminés")
    parser.add_argument("--skip-audio", action="store_true", help="désactiver l'export audio (mode diagnostic uniquement)")
    args = parser.parse_args()
    # Conversion subprocesses run from ROOT, so keep input/output paths absolute
    # when the caller provides a path relative to their current directory.
    args.swf_dir = args.swf_dir.resolve()
    args.output = args.output.resolve()
    sources = sorted(args.swf_dir.glob("*.swf"))
    if not sources:
        print(f"Aucun fichier SWF trouvé dans {args.swf_dir}", file=sys.stderr)
        return 2
    args.output.mkdir(parents=True, exist_ok=True)
    report = args.output / "summary.json"
    results = []
    if args.resume and report.exists():
        try:
            previous = json.loads(report.read_text(encoding="utf-8-sig"))
            # Retry failed conversions on resume; their prior errors may come from
            # transient path or converter issues that have since been fixed.
            results = [row for row in previous.get("games", []) if row.get("conversion") == "ok"]
        except (OSError, json.JSONDecodeError):
            results = []
    done = {row.get("file") for row in results}
    timeout = None if args.no_timeout else args.timeout
    global SKIP_AUDIO
    SKIP_AUDIO = args.skip_audio
    for index, source in enumerate(sources, 1):
        if source.name in done:
            print(f"[{index}/{len(sources)}] {source.name}: déjà terminé", flush=True)
            continue
        row = run_one(source, args.output, timeout)
        results = [existing for existing in results if existing.get("file") != source.name]
        results.append(row)
        results.sort(key=lambda item: item["file"].lower())
        write_summary(report, args.swf_dir, results, len(sources))
        print(f"[{index}/{len(sources)}] {source.name}: {row['conversion']} / timeline={'oui' if row['timeline_exists'] else 'non'}", flush=True)

    write_summary(report, args.swf_dir, results, len(sources))
    print(f"Rapport complet : {report}")
    return 0 if len(results) == len(sources) and all(r["conversion"] == "ok" and r["timeline_exists"] for r in results) else 1


def write_summary(report: Path, source_dir: Path, results: list[dict], total: int) -> None:
    summary = {
        "source_dir": str(source_dir.resolve()),
        "total": total,
        "completed": len(results),
        "converted": sum(r["conversion"] == "ok" and r["timeline_exists"] for r in results),
        "failed": sum(r["conversion"] == "failed" for r in results),
        "timeouts": sum(r["conversion"] == "timeout" for r in results),
        "games": results,
        "limits": [
            "Conversion and structural checks do not prove gameplay correctness.",
            "A headless renderer cannot detect visual quality or real-device frame pacing.",
            "Network and browser APIs are unavailable in the offline runtime.",
        ],
    }
    report.write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


if __name__ == "__main__":
    raise SystemExit(main())
