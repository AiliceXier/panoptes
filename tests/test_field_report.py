import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from tools.field_report import field_report


ROOT = Path(__file__).resolve().parents[1]


def record():
    return {
        "distance_m": 10, "unobstructed": True, "live_scene_confirmed": True,
        "resolution_px": [320, 240], "recording_ms": 75000, "window_start_ms": 10000,
        "visual_review_complete": True, "invalid_intervals": [],
        "lcd_count": {"start_ms": 10000, "end_ms": 70000, "start_n": 459,
                      "end_n": 1059, "uninterrupted": True},
        "optical_samples": [{"reference_ms": 23000, "screen_ms": 22750}]
    }


class FieldReportTests(unittest.TestCase):
    def test_thresholds_and_clipped_union_for_several_causes(self):
        data = record()
        data["invalid_intervals"] = [
            {"start_ms": 69500, "end_ms": 73500, "reason": "冻结"},
            {"start_ms": 9000, "end_ms": 14500, "reason": "黑屏"},
            {"start_ms": 14000, "end_ms": 15500, "reason": "明显花屏"}]
        report, code = field_report(data)
        self.assertEqual(code, 0)
        self.assertIn("无效并集 6000 ms，有效 54000 ms", report)
        self.assertIn("新增 600 帧", report)
        self.assertIn("[PASS] 1.6 进阶", report)
        data["invalid_intervals"][2]["end_ms"] += 1
        report, code = field_report(data)
        self.assertEqual(code, 1)
        self.assertIn("[FAIL] 1.4", report)

    def test_full_visual_review_and_covering_recording_required_even_with_no_marks(self):
        for override in ({"visual_review_complete": False}, {"invalid_intervals": None},
                         {"recording_ms": 69999}, {"window_start_ms": None}):
            with self.subTest(override=override):
                report, code = field_report(dict(record(), **override))
                self.assertEqual(code, 1)
                self.assertIn("[INCOMPLETE] 1.4", report)

    def test_only_same_window_uninterrupted_raw_display_counters_qualify(self):
        for overrides, expected in (({"start_ms": 9999}, "INCOMPLETE"), ({"end_ms": 70001}, "INCOMPLETE"),
                                    ({"start_n": 0xffffffff, "end_n": 503}, "INCOMPLETE"),
                                    ({"uninterrupted": False}, "INCOMPLETE"), ({"end_n": None}, "INCOMPLETE"),
                                    ({"end_n": 1058}, "FAIL")):
            with self.subTest(overrides=overrides):
                data = record()
                data["lcd_count"].update(overrides)
                report, code = field_report(data)
                self.assertEqual(code, 1)
                self.assertIn(f"[{expected}] 1.7 同窗", report)

    def test_optical_thresholds_use_worst_measured_sample_not_average(self):
        for delay, basic_code, advanced in ((250, 0, "PASS"), (251, 0, "FAIL"),
                                             (500, 0, "FAIL"), (501, 1, "FAIL")):
            with self.subTest(delay=delay):
                data = record()
                data["optical_samples"].append({"reference_ms": 35000, "screen_ms": 35000 - delay})
                report, code = field_report(data)
                self.assertEqual(code, basic_code)
                self.assertIn(f"[{advanced}] 1.6 进阶", report)
        data = record()
        data["optical_samples"].append({"reference_ms": 9000, "screen_ms": None})
        report, code = field_report(data)
        self.assertEqual(code, 1)
        self.assertIn("[INCOMPLETE] 1.6", report)
        self.assertIn("完整样本 1/2", report)

    def test_short_distance_and_unverified_resolution(self):
        data = dict(record(), distance_m=9.9, resolution_px=[None, None])
        report, code = field_report(data)
        self.assertEqual(code, 1)
        self.assertIn("[FAIL] 1.3", report)
        self.assertIn("[INCOMPLETE] 1.7 接收", report)

    def test_malformed_values_raise_instead_of_producing_a_verdict(self):
        for override in ({"optical_samples": [{"reference_ms": 20, "screen_ms": 40}]},
                         {"invalid_intervals": [{"start_ms": 3, "end_ms": 2}]},
                         {"invalid_intervals": [{"start_ms": 1000, "end_ms": 80000}]},
                         {"recording_ms": True}):
            with self.subTest(override=override), self.assertRaises(ValueError):
                field_report(dict(record(), **override))

    def test_cli_blank_template_completed_record_and_invalid_input(self):
        template = ROOT / "tools/field_record.example.json"
        cli = [sys.executable, str(ROOT / "tools/field_report.py")]
        with tempfile.TemporaryDirectory() as temp:
            dest = Path(temp) / "report.txt"
            source = Path(temp) / "data.json"
            blank = subprocess.run(cli + [str(template), "--out", str(dest)], capture_output=True)
            self.assertEqual(blank.returncode, 1)
            self.assertEqual(blank.stdout, dest.read_bytes())
            self.assertNotIn("[PASS]", blank.stdout.decode())
            source.write_text(json.dumps(record()), encoding="utf-8")
            filled = subprocess.run(cli + [str(source), "--out", str(dest)], capture_output=True)
            self.assertEqual(filled.returncode, 0, filled.stderr)
            self.assertEqual(filled.stdout, dest.read_bytes())
            self.assertEqual(subprocess.run(cli + [str(source), "--out", str(source)],
                                            capture_output=True).returncode, 2)
            source.write_text("?", encoding="utf-8")
            self.assertEqual(subprocess.run(cli + [str(source)], capture_output=True).returncode, 2)


if __name__ == "__main__":
    unittest.main()
