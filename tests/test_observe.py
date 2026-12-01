import queue
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

from tools.observe import RecoveryTest, main


ROOT = Path(__file__).resolve().parents[1]
ELF_SHA = "abcd" * 16


def startup(role, mode="FHSS", digest=ELF_SHA):
    return f"I (400) video: {role} board running a3_video mode={mode} elf_sha256={digest}"


def lcd_stats(tick, frames, errors=0, live=1):
    return f"I ({tick}) screen: LCD frames={frames} last=1 errors={errors} RSSI=-38 live={live}"


class CaptureTests(unittest.TestCase):
    def run_capture(self, camera_lines, screen_lines):
        inputs = {"cam": camera_lines, "lcd": screen_lines}

        class FakeSerial:
            def __init__(self, port, baudrate, timeout):
                self.port = port

            def __enter__(self):
                return self

            def __exit__(self, *args):
                pass

            def open(self):
                self.lines = iter(inputs[self.port])

            def readline(self):
                time.sleep(0.01)
                return next(self.lines, "").encode()

            def write(self, data):
                raise AssertionError(f"plain capture sent command {data!r}")

        serial = SimpleNamespace(Serial=FakeSerial, SerialException=OSError)
        with tempfile.TemporaryDirectory() as folder:
            output = Path(folder) / "capture.log"
            args = ["observe.py", "--seconds", "1", "--out", str(output),
                    "--camera-port", "cam", "--screen-port", "lcd"]
            with patch.dict(sys.modules, serial=serial), patch.object(sys, "argv", args), patch.object(sys, "stdout"):
                code = main()
            return code, output.read_text(encoding="utf-8")

    def test_silent_ports_and_boot_only_capture_fail(self):
        for lines in ([], ["I (101) video: DISPLAY board running a3_video\n"]):
            with self.subTest(lines=lines):
                code, log = self.run_capture([], lines)
                self.assertEqual(code, 1)
                self.assertIn("INCOMPLETE capture: no camera TX report on cam", log)
                self.assertIn("no screen LCD report on lcd", log)

    def test_short_capture_needs_both_reports_on_correct_ports(self):
        rows = (ROOT / "evidence" / "fixed-2475MHz.log").read_text(encoding="utf-8").splitlines()
        lcd = [rows[0].split(" ", 2)[2] + "\n"]
        tx = [rows[1].split(" ", 2)[2] + "\n"]
        for camera, screen, reason in ((tx, [], "no screen LCD report on lcd"),
                                       ([], lcd, "no camera TX report on cam"),
                                       (lcd, tx, "ports reversed: camera TX on lcd, screen LCD on cam")):
            with self.subTest(reason=reason):
                code, log = self.run_capture(camera, screen)
                self.assertEqual(code, 1)
                self.assertIn(reason, log)
        code, log = self.run_capture(tx, lcd)
        self.assertEqual(code, 0)
        self.assertIn(tx[0], log)
        self.assertIn(lcd[0], log)
        self.assertIn("FIRMWARE UNVERIFIED", log)

    def test_capture_compares_only_real_startup_banners_including_color_logs(self):
        camera = [f"\x1b[0;32m{startup('CAMERA')}\x1b[0m\n", "I (1000) camera: TX frame=1\n"]
        lcd = [startup("DISPLAY", digest=ELF_SHA.upper()) + "\n", lcd_stats(1000, 2) + "\n",
               "I (1001) screen: diagnostic: " + startup("CAMERA", "FIX-2475") + "\n"]
        code, log = self.run_capture(camera, lcd)
        self.assertEqual(code, 0)
        self.assertIn("FIRMWARE MATCH mode=FHSS elf_sha256=" + ELF_SHA, log)

    def test_capture_rejects_role_mode_and_full_digest_mismatches(self):
        for screen, reason in ((startup("CAMERA"), "firmware role mismatch"),
                               (startup("DISPLAY", "FIX-2475"), "firmware mode mismatch"),
                               (startup("DISPLAY", digest=ELF_SHA[:-1] + "e"), "firmware ELF mismatch")):
            with self.subTest(reason=reason):
                code, log = self.run_capture([startup("CAMERA") + "\n", "I (1001) camera: TX frame=12\n"],
                                             [screen + "\n", lcd_stats(1000, 2) + "\n"])
                self.assertEqual(code, 1)
                self.assertIn("BENCH FAIL " + reason, log)

    def test_valid_waiting_boards_do_not_require_displayed_frames(self):
        code, log = self.run_capture(["I (1000) camera: TX frame=-1 jpeg=0 bytes sent=0\n"],
                                     [lcd_stats(1010, 0, live=0) + "\n"])
        self.assertEqual(code, 0)
        self.assertIn("live=0", log)


class RecoveryTests(unittest.TestCase):
    def setUp(self):
        self.commands = queue.Queue()
        self.test = RecoveryTest(self.commands, "cam", "lcd", clock=lambda: 0)
        self.test.update("lcd", lcd_stats(50000, 100), 0)
        self.assertEqual(self.commands.get_nowait(), b"p")

    def pause_ack(self):
        self.test.update("cam", "I (1300) camera: BENCH pause RF 10s; capture continues", 0.1)

    def wait(self):
        self.test.update("lcd", "W (50400) screen: WAIT no fresh frame", 0.5)

    def resume(self, tick=11300):
        return self.test.update("cam", f"I ({tick}) camera: BENCH resume RF", 10.1)

    def start_observation(self, delay=0.25):
        self.pause_ack()
        self.wait()
        self.resume()
        self.test.update("lcd", "I (61000) screen: LIVE frame=101", 10.1 + delay)

    def test_ignores_wait_before_pause_ack(self):
        self.wait()
        self.pause_ack()
        self.assertIn("BENCH FAIL", self.resume())

    def test_requires_camera_pause_ack(self):
        self.wait()
        self.assertIn("missing camera pause", self.resume())

    def test_prequeued_pause_ack_does_not_start_new_round(self):
        test = RecoveryTest(self.commands, "cam", "lcd", clock=lambda: 1)
        test.update("lcd", lcd_stats(50000, 100), 0)
        test.update("cam", "I (1300) camera: BENCH pause RF 10s", 0.2)
        self.assertEqual(test.phase, "request")
        test.update("cam", "I (1400) camera: BENCH pause RF 10s", 1.1)
        self.assertEqual(test.phase, "pause")

    def test_replay_uses_recorded_request_time_with_backlogged_uart(self):
        rows = [
            ("00", "lcd", lcd_stats(50000, 100)),
            ("02", "BENCH", "REQUEST RF pause round=1"),
            ("01", "cam", "I (1300) camera: BENCH pause RF 10s"),
            ("03", "lcd", "W (50400) screen: WAIT no fresh frame"),
            ("11", "cam", "I (11300) camera: BENCH resume RF"),
        ]
        with tempfile.TemporaryDirectory() as folder:
            log = Path(folder) / "backlog.log"
            log.write_text("".join(f"2026-11-28T12:00:{ss} {port} {line}\n"
                                   for ss, port, line in rows), encoding="utf-8")
            result = subprocess.run([sys.executable, str(ROOT / "tools/observe.py"), "--replay",
                                     str(log), "--camera-port", "cam", "--screen-port", "lcd"],
                                    capture_output=True, text=True)
        self.assertEqual(result.returncode, 1)
        self.assertIn("missing camera pause acknowledgement", result.stdout)

    def test_detects_display_clock_reset_after_wait_before_first_live(self):
        self.pause_ack()
        self.wait()
        self.resume()
        result = self.test.update("lcd", "I (1030) screen: LIVE frame=101", 10.4)
        self.assertIn("DISPLAY uptime reset", result)
        self.assertFalse(self.test.good)

    def test_board_boot_marker_fails_during_pause_even_with_unknown_uptime(self):
        for port, role in (("cam", "CAMERA"), ("lcd", "DISPLAY")):
            with self.subTest(role=role):
                test = RecoveryTest(self.commands, "cam", "lcd", clock=lambda: 0)
                test.update("lcd", lcd_stats(10, 1), 0)
                result = test.update(port, f"I (400) video: {role} board running a3_video", 1)
                self.assertIn(f"{role} restarted", result)
                self.assertFalse(test.good)

    def test_diagnostic_quoting_boot_banner_does_not_signal_restart(self):
        self.assertIsNone(self.test.update("cam", "I (999) camera: diagnostic: " + startup("CAMERA"), 0.1))
        self.assertEqual(self.test.phase, "request")
        self.assertTrue(self.test.good)

    def test_replay_checks_real_fingerprints_without_requiring_them_in_old_logs(self):
        original = (ROOT / "evidence" / "fhss-recovery.log").read_text(encoding="utf-8")
        for cam, screen, code, marker in [
            (startup("CAMERA"), startup("DISPLAY"), 0, "FIRMWARE MATCH"),
            (startup("CAMERA"), startup("DISPLAY", digest="ffff"), 0, "FIRMWARE UNVERIFIED"),
            (startup("CAMERA", "FIX-2475"), startup("DISPLAY"), 1, "firmware mode mismatch"),
            (startup("CAMERA"), startup("DISPLAY", digest=ELF_SHA[:-1] + "e"), 1, "firmware ELF mismatch"),
            ("I (400) video: DISPLAY board running a3_video", startup("DISPLAY"), 1, "firmware role mismatch"),
        ]:
            with self.subTest(marker=marker), tempfile.TemporaryDirectory() as folder:
                log = Path(folder) / "recovery.log"
                log.write_text(f"2026-11-28T21:37:45 COM17 {cam}\n"
                               f"2026-11-28T21:37:46 COM18 {screen}\n" + original, encoding="utf-8")
                result = subprocess.run([sys.executable, str(ROOT / "tools/observe.py"), "--replay", str(log)],
                                        capture_output=True, text=True)
                self.assertEqual(result.returncode, code, result.stderr)
                self.assertIn(marker, result.stdout)
                self.assertEqual("BENCH PASS" in result.stdout, code == 0)

    def test_lcd_uptime_wrap_during_rf_pause_is_valid(self):
        test = RecoveryTest(self.commands, "cam", "lcd", clock=lambda: 0)
        test.update("lcd", lcd_stats((1 << 32) - 300, 100), 0)
        test.update("cam", "I (1300) camera: BENCH pause RF 10s", 0.1)
        test.update("lcd", "W (100) screen: WAIT no fresh frame", 0.5)
        test.update("cam", "I (11300) camera: BENCH resume RF", 10.1)
        result = test.update("lcd", "I (10200) screen: LIVE frame=101", 10.4)
        self.assertIn("resume_to_LCD=0.300s", result)
        self.assertTrue(test.good)

    def test_short_pause_fails_even_when_host_log_was_delayed(self):
        self.pause_ack()
        self.wait()
        self.assertIn("RF_pause_ms=8000", self.resume(tick=9300))
        self.assertFalse(self.test.good)

    def test_recovery_after_five_seconds_fails(self):
        self.start_observation(delay=5.1)
        self.assertFalse(self.test.good)

    def test_first_baseline_must_be_live_and_device_clock_drives_window(self):
        self.start_observation()
        self.test.update("lcd", lcd_stats(61500, 101, live=0), 11)
        for second in range(1, 60):
            line = lcd_stats(61500 + second * 1000, 101 + second * 12)
            self.assertIsNone(self.test.update("lcd", line, 11 + second * 1.2))
        result = self.test.update("lcd", lcd_stats(121500, 821), 83)
        self.assertIn("mean_fps=12.00", result)
        self.assertIn("continuous_live=False", result)
        self.assertFalse(self.test.good)

    def test_missing_reports_between_first_live_and_baseline(self):
        self.start_observation()
        result = self.test.update("lcd", lcd_stats(63500, 131), 13)
        self.assertIn("INCOMPLETE", result)
        self.assertIn("LCD_report_gap_ms=2500", result)
        self.assertFalse(self.test.good)

    def test_sixty_second_window_with_only_endpoints_is_incomplete(self):
        self.start_observation()
        self.test.update("lcd", lcd_stats(61500, 101), 11)
        result = self.test.update("lcd", lcd_stats(121500, 821), 71)
        self.assertIn("INCOMPLETE", result)
        self.assertIn("LCD_report_gap_ms=60000", result)
        self.assertFalse(self.test.good)

    def test_replayed_archived_rounds_and_missing_data(self):
        def run(filename):
            return subprocess.run([sys.executable, str(ROOT / "tools/observe.py"), "--replay",
                                   str(ROOT / "evidence" / filename)],
                                  capture_output=True, text=True)

        complete = run("fhss-recovery.log")
        self.assertEqual(complete.returncode, 0, complete.stderr)
        self.assertIn("BENCH PASS", complete.stdout)
        for fps in ("12.54", "13.21", "13.23"):
            self.assertIn("mean_fps=" + fps, complete.stdout)
        missing = run("fixed-2475MHz.log")
        self.assertNotEqual(missing.returncode, 0)
        self.assertIn("INCOMPLETE", missing.stderr)


if __name__ == "__main__":
    unittest.main()
