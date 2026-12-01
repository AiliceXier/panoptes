import queue
import subprocess
import sys
import unittest
from pathlib import Path

from tools.observe import RecoveryTest


ROOT = Path(__file__).resolve().parents[1]


def lcd_stats(tick, frames, errors=0, live=1):
    return f"I ({tick}) screen: LCD frames={frames} last=1 errors={errors} RSSI=-38 live={live}"


class RecoveryTests(unittest.TestCase):
    def setUp(self):
        self.commands = queue.Queue()
        self.test = RecoveryTest(self.commands, "cam", "lcd")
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
