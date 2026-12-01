import queue
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from tools.observe import RecoveryTest


ROOT = Path(__file__).resolve().parents[1]


def lcd_stats(tick, frames, errors=0, live=1):
    return f"I ({tick}) screen: LCD frames={frames} last=1 errors={errors} RSSI=-38 live={live}"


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
