import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from tools.field_report import field_report, recovery_report


ROOT = Path(__file__).resolve().parents[1]


def record():
    return {
        "recording": "field-run.mov",
        "distance_m": 10, "unobstructed": True, "live_scene_confirmed": True,
        "resolution_px": [320, 240], "recording_ms": 75000, "window_start_ms": 10000,
        "visual_review_complete": True, "invalid_intervals": [],
        "lcd_count": {"start_ms": 10000, "end_ms": 70000, "start_n": 459,
                      "end_n": 1059, "uninterrupted": True},
        "optical_samples": [{"reference_ms": 23000, "screen_ms": 22750}]
    }


class FieldReportTests(unittest.TestCase):
    def test_missing_recording_prevents_basic_verdict_even_with_complete_measurements(self):
        for name in (None, "", "   ", ".", "capture/..", "capture/", "C:\\"):
            with self.subTest(name=name):
                report, code = field_report(dict(record(), recording=name))
                self.assertEqual(code, 1)
                self.assertIn("[INCOMPLETE] 录像标识", report)
                self.assertIn("[INCOMPLETE] 本记录所列基本项", report)
                self.assertIn("[INCOMPLETE] 1.6 进阶", report)
                self.assertIn("新增 600 帧", report)
        report, code = field_report(dict(record(), recording=None, distance_m=9))
        self.assertEqual(code, 1)
        self.assertIn("[FAIL] 本记录所列基本项", report)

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
        data = dict(record(), distance_m=9.9, live_scene_confirmed=None, resolution_px=[None, None])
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


def measured_round(recording, loss=3000, hold=10000, recovery=5000, bad=6000, frames=600):
    opened = loss + hold
    fresh = opened + recovery
    return {
        "recording": recording, "recording_ms": 300000, "distance_m": 10,
        "unobstructed": True, "live_scene_confirmed": True,
        "powered_camera_and_antenna_enclosed": True, "automatic_recovery": True,
        "loss_confirmed_ms": loss, "box_open_ms": opened, "first_fresh_frame_ms": fresh,
        "visual_review_complete": True,
        "invalid_intervals": [{"start_ms": fresh, "end_ms": fresh + bad, "reason": "冻结"}],
        "lcd_count": {"start_ms": fresh, "end_ms": fresh + 60000, "start_n": 170,
                      "end_n": 170 + frames, "uninterrupted": True},
    }


def recovery_record():
    return {"official_verified_box": True, "camera_battery": True, "screen_battery": True,
            "rounds": [measured_round(f"round-{i}.mp4") for i in range(1, 4)]}


class RecoveryReportTests(unittest.TestCase):
    def test_equivalent_paths_cannot_supply_multiple_overlapping_rounds(self):
        for paths in (("box.mp4", "./box.mp4", r"take\..\box.mp4"),
                      ("/Volumes/A/box.mov", "/Volumes//A/box.mov", "/Volumes/A/./box.mov"),
                      (r"D:\Evidence\BOX.MOV", "d:/evidence/box.mov", r"d:\evidence\old\..\box.MOV"),
                      (r"\\PC\Videos\clip.mov", "//pc/videos/clip.MOV", r"\\pc\videos\.\CLIP.mov"),
                      ("临场/Café.mov", "临场/Cafe\u0301.mov", r"临场\旧\..\Café.mov")):
            with self.subTest(paths=paths):
                data = recovery_record()
                data["rounds"] = [measured_round(path) for path in paths]
                report, code = recovery_report(data)
                self.assertEqual(code, 1)
                self.assertIn("[INCOMPLETE] 第 2 轮", report)
                self.assertIn("[INCOMPLETE] 第 3 轮", report)
                self.assertIn(f"{paths[1]}，与其他轮次重叠", report)

    def test_aliases_with_disjoint_times_and_separate_directories_remain_valid(self):
        for paths, losses in ((("box.mov", "./box.mov", r"old\..\box.mov"), (3000, 78000, 153000)),
                              (("one/a.mov", "two/a.mov", "three/a.mov"), (3000, 3000, 3000))):
            with self.subTest(paths=paths):
                data = recovery_record()
                data["rounds"] = [measured_round(path, loss) for path, loss in zip(paths, losses)]
                report, code = recovery_report(data)
                self.assertEqual(code, 0, report)
                self.assertIn("[PASS] 2.5 三轮实体遮挡恢复", report)

    def test_three_independent_rounds_at_inclusive_limits(self):
        data = recovery_record()
        for sample in data["rounds"]:
            sample["invalid_intervals"].append({"start_ms": sample["loss_confirmed_ms"],
                                                "end_ms": sample["first_fresh_frame_ms"],
                                                "reason": "遮挡期间黑屏"})
        report, code = recovery_report(data)
        self.assertEqual(code, 0, report)
        for number in range(1, 4):
            self.assertIn(f"[PASS] 第 {number} 轮", report)
        self.assertIn("[PASS] 2.5 三轮实体遮挡恢复", report)

    def test_each_round_must_satisfy_every_threshold_without_averaging(self):
        for criterion in ({"hold": 9999}, {"recovery": 5001}, {"bad": 6001}, {"frames": 599}):
            with self.subTest(criterion=criterion):
                data = recovery_record()
                for index in (0, 2):
                    data["rounds"][index] = measured_round(f"good-{index}.mp4", hold=12000,
                                                            recovery=1000, bad=10, frames=900)
                data["rounds"][1] = measured_round("borderline.mp4", **criterion)
                report, code = recovery_report(data)
                self.assertEqual(code, 1, report)
                self.assertIn("[PASS] 第 1 轮", report)
                self.assertIn("[FAIL] 第 2 轮", report)
                self.assertIn("[PASS] 第 3 轮", report)
                self.assertIn("[FAIL] 2.5 三轮实体遮挡恢复", report)

    def test_manual_restart_precludes_automatic_recovery(self):
        data = recovery_record()
        data["rounds"][2]["automatic_recovery"] = False
        report, code = recovery_report(data)
        self.assertEqual(code, 1, report)
        self.assertIn("[FAIL] 第 3 轮", report)
        self.assertIn("[FAIL] 2.5 三轮实体遮挡恢复", report)

    def test_no_fresh_frame_at_the_deadline_needs_continuous_observation(self):
        data = recovery_record()
        sample = data["rounds"][0]
        sample.update(first_fresh_frame_ms=None, lcd_count=None, invalid_intervals=None)
        for elapsed, verdict in ((4999, "INCOMPLETE"), (5000, "FAIL")):
            with self.subTest(elapsed=elapsed):
                sample["no_fresh_through_ms"] = sample["box_open_ms"] + elapsed
                report, code = recovery_report(data)
                self.assertEqual(code, 1, report)
                self.assertIn(f"[{verdict}] 第 1 轮", report)
                self.assertIn(f"[{verdict}] 2.5 三轮实体遮挡恢复", report)
        sample["first_fresh_frame_ms"] = sample["box_open_ms"] + 3000
        with self.assertRaises(ValueError):
            recovery_report(data)

    def test_official_field_conditions_required(self):
        for key, value in (("official_verified_box", False), ("distance_m", 9.9),
                           ("unobstructed", False), ("live_scene_confirmed", False),
                           ("powered_camera_and_antenna_enclosed", False)):
            with self.subTest(key=key):
                data = recovery_record()
                subject = data if key == "official_verified_box" else data["rounds"][1]
                subject[key] = value
                report, code = recovery_report(data)
                self.assertEqual(code, 1, report)
                self.assertNotIn("[PASS] 2.5 三轮实体遮挡恢复", report)

    def test_missing_round_or_incomplete_evidence_cannot_pass(self):
        for missing in ("round", "end_n", "uninterrupted", "same_window", "review",
                        "recording_ms"):
            with self.subTest(missing=missing):
                data = recovery_record()
                sample = data["rounds"][0]
                if missing == "round":
                    data["rounds"].pop()
                elif missing in ("end_n", "uninterrupted"):
                    sample["lcd_count"].pop(missing)
                elif missing == "same_window":
                    sample["lcd_count"]["start_ms"] += 1
                    sample["lcd_count"]["end_ms"] += 1
                elif missing == "review":
                    sample["visual_review_complete"] = False
                else:
                    sample["recording_ms"] = sample["first_fresh_frame_ms"] + 59999
                report, code = recovery_report(data)
                self.assertEqual(code, 1, report)
                self.assertIn("[INCOMPLETE] 2.5 三轮实体遮挡恢复", report)

    def test_power_source_is_context_for_recovery_when_powered_enclosure_is_confirmed(self):
        data = recovery_record()
        data.pop("camera_battery")
        report, code = recovery_report(data)
        self.assertEqual(code, 0, report)
        self.assertIn("摄像头用电池=待记录", report)

    def test_single_recording_can_supply_three_separate_rounds(self):
        data = recovery_record()
        data["rounds"] = [measured_round("whole.mp4", loss=3000 + 80000 * i) for i in range(3)]
        report, code = recovery_report(data)
        self.assertEqual(code, 0, report)
        self.assertIn("[PASS] 2.5 三轮实体遮挡恢复", report)
        # The first observation ends at 78000. Even overlapping only its
        # final 1 ms with the next confirmed loss reuses test time.
        for second_loss in (3000, 77999):
            with self.subTest(second_loss=second_loss):
                data["rounds"][1] = measured_round("whole.mp4", loss=second_loss)
                report, code = recovery_report(data)
                self.assertEqual(code, 1, report)
                self.assertIn("[INCOMPLETE] 2.5 三轮实体遮挡恢复", report)

    def test_impossible_chronology_and_invalid_types_raise(self):
        for override in ({"box_open_ms": 2999}, {"first_fresh_frame_ms": 12999},
                         {"loss_confirmed_ms": True}, {"automatic_recovery": "true"}):
            with self.subTest(override=override), self.assertRaises(ValueError):
                data = recovery_record()
                data["rounds"][1].update(override)
                recovery_report(data)

    def test_recovery_cli_blank_and_completed_record(self):
        cli = [sys.executable, str(ROOT / "tools/field_report.py"), "--recovery"]
        with tempfile.TemporaryDirectory() as temp:
            source = Path(temp) / "recovery.json"
            source.write_text(json.dumps(recovery_record()), encoding="utf-8")
            output = Path(temp) / "recovery.txt"
            for path, expected in ((ROOT / "tools/field_recovery.example.json", 1), (source, 0)):
                with self.subTest(expected=expected):
                    result = subprocess.run(cli + [str(path), "--out", str(output)], capture_output=True)
                    self.assertEqual(result.returncode, expected, result.stderr)
                    self.assertEqual(result.stdout, output.read_bytes())
                    verdict = "INCOMPLETE" if expected else "PASS"
                    self.assertIn(f"[{verdict}] 2.5 三轮实体遮挡恢复", result.stdout.decode())


if __name__ == "__main__":
    unittest.main()
