import json
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.analyze_controls import (
    _flash_key_code,
    _keys_from_labels,
    _merge_ini_recommendation,
    _recommendation,
    analyze_swf,
    main,
)


def pack_bits(values):
    bits = "".join(f"{value & ((1 << width) - 1):0{width}b}" for value, width in values)
    bits += "0" * ((8 - len(bits) % 8) % 8)
    return int(bits, 2).to_bytes(len(bits) // 8, "big")


def rect(x_min, x_max, y_min, y_max):
    values = (x_min, x_max, y_min, y_max)
    width = next(
        width for width in range(1, 32)
        if all(-(1 << (width - 1)) <= value < (1 << (width - 1)) for value in values)
    )
    return pack_bits([(width, 5), *[(value, width) for value in values]])


def tag(code, payload=b""):
    length = len(payload)
    if length < 63:
        return struct.pack("<H", (code << 6) | length) + payload
    return struct.pack("<HI", (code << 6) | 63, length) + payload


def make_swf(action_script=b"\x00", include_button=True, include_text=False):
    body = rect(0, 8000, 0, 4800) + struct.pack("<HH", 30 * 256, 1)
    if include_button:
        body += tag(34, struct.pack("<H", 1))
    if include_text:
        font = (
            struct.pack("<H", 1) + b"\x00\x00\x00"
            + struct.pack("<H", 2) + b"\x00\x00\x00\x00"
            + struct.pack("<H", 6) + b"OK"
        )
        text = (
            struct.pack("<H", 2) + rect(0, 200, 0, 200) + b"\x00"
            + b"\x01\x00" + b"\x88" + struct.pack("<HH", 1, 200)
            + b"\x02" + pack_bits([(0, 1), (1, 1)]) + b"\x00"
        )
        body += tag(48, font) + tag(11, text)
    body += tag(12, action_script) + tag(1) + tag(0)
    return b"FWS\x09" + struct.pack("<I", len(body) + 8) + body


def push_strings(*values):
    data = b"".join(b"\x00" + value.encode("ascii") + b"\x00" for value in values)
    return b"\x96" + struct.pack("<H", len(data)) + data + b"\x00"


class ControlAnalysisTests(unittest.TestCase):
    def test_detects_flash_keys_and_recommends_touch_for_button_movies(self):
        action_script = push_strings("Key", "isDown", "SPACE", "LEFT", "RIGHT", "UP", "DOWN")
        report = analyze_swf(make_swf(action_script), "sample", "sample.swf")

        self.assertEqual(report["observed"]["buttons"]["define_button2"], 1)
        self.assertTrue(report["observed"]["keyboard_api_detected"])
        self.assertEqual(
            report["observed"]["detected_keys"],
            ["DOWN", "LEFT", "RIGHT", "SPACE", "UP"],
        )
        self.assertEqual(report["recommendation"]["cursor"], "touch")
        self.assertEqual(report["recommendation"]["keys"]["A"], "SPACE")
        self.assertEqual(report["recommendation"]["keys"]["DPAD_LEFT"], "LEFT")

    def test_recommends_stick_when_no_mouse_controls_are_present(self):
        report = analyze_swf(
            make_swf(push_strings("Key", "isDown", "UP", "DOWN"), False),
            "sample",
            "sample.swf",
        )

        self.assertEqual(report["recommendation"]["cursor"], "stick")
        self.assertEqual(report["recommendation"]["keys"]["DPAD_UP"], "UP")
        self.assertEqual(report["recommendation"]["keys"]["DPAD_DOWN"], "DOWN")

    def test_merges_recommendations_without_removing_game_settings(self):
        merged = _merge_ini_recommendation(
            "[display]\nwidth=400\n\n[input]\ncursor=stick\n\n[game]\nid=demo\n",
            {"cursor": "touch", "keys": {"A": "SPACE", "DPAD_LEFT": "LEFT"}},
        )

        self.assertIn("width=400", merged)
        self.assertIn("cursor=touch", merged)
        self.assertIn("A=space", merged)
        self.assertIn("DPAD_LEFT=left", merged)
        self.assertIn("id=demo", merged)

    def test_extracts_visible_text_for_the_controls_report(self):
        report = analyze_swf(make_swf(include_button=False, include_text=True),
                             "sample", "sample.swf")

        self.assertEqual(report["observed"]["visible_text"], ["OK"])

    def test_only_uses_keyboard_instructions_as_visible_key_evidence(self):
        keys = _keys_from_labels([
            "Enter your name",
            "Use the left and right arrow keys to move",
            "Press space to jump",
        ])

        self.assertEqual(keys, {"LEFT", "RIGHT", "SPACE"})

    def test_maps_arrow_and_wasd_sets_to_separate_controls(self):
        recommendation = _recommendation(
            {"UP", "DOWN", "LEFT", "RIGHT", "W", "A", "S", "D", "SPACE"},
            set(),
            [],
            False,
            0,
        )

        self.assertEqual(recommendation["keys"]["DPAD_UP"], "UP")
        self.assertEqual(recommendation["keys"]["CIRCLE_UP"], "W")
        self.assertEqual(recommendation["keys"]["A"], "SPACE")
        self.assertEqual(recommendation["action_key_codes"][0], 32)

    def test_pause_keys_and_overflow_are_not_assigned_as_actions(self):
        recommendation = _recommendation(
            {"ESCAPE", "P", "ENTER", "SPACE", "Z", "X", "C", "V", "B", "Q",
             "R", "T", "U", "I", "O"},
            set(),
            [],
            False,
            0,
        )

        self.assertEqual(recommendation["keys"]["START"], "ESCAPE")
        self.assertEqual(recommendation["keys"]["SELECT"], "P")
        self.assertNotEqual(recommendation["keys"].get("A"), "ENTER")
        self.assertIn("ENTER", recommendation["unmapped_keys"])
        self.assertTrue(recommendation["unmapped_key_codes"])
        self.assertEqual(_flash_key_code("SPACE"), 32)
        self.assertEqual(_flash_key_code("Q"), ord("Q"))

    def test_detects_non_default_script_letters_and_exports_their_codes(self):
        report = analyze_swf(
            make_swf(push_strings("Key", "isDown", "Q"), False),
            "sample",
            "sample.swf",
        )

        self.assertEqual(report["observed"]["detected_keys"], ["Q"])
        self.assertEqual(report["observed"]["detected_key_codes"], [ord("Q")])

    def test_apply_writes_report_to_game_and_romfs_and_merges_both_configs(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            game = root / "games" / "demo"
            romfs = game / "romfs"
            romfs.mkdir(parents=True)
            (game / "game.ini").write_text("[game]\nid=demo\n", encoding="utf-8")
            (romfs / "game.ini").write_text("[input]\ncursor=stick\n", encoding="utf-8")
            swf = root / "demo.swf"
            swf.write_bytes(make_swf(push_strings("Key", "isDown", "Q"), False))

            with mock.patch("tools.analyze_controls.ROOT", root), mock.patch.object(
                sys, "argv", ["analyze_controls.py", "demo", str(swf), "--apply"]
            ):
                self.assertEqual(main(), 0)

            for path in (game / "game.ini", romfs / "game.ini"):
                self.assertIn("L=q", path.read_text(encoding="utf-8"))
            for path in (game / "controls.json", romfs / "controls.json"):
                report = json.loads(path.read_text(encoding="utf-8"))
                self.assertEqual(report["observed"]["detected_key_codes"], [ord("Q")])


if __name__ == "__main__":
    unittest.main()
