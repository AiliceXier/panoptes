from io import StringIO
from pathlib import Path
import subprocess
import sys
import unittest

from tools.summarize import summarize


ROOT = Path(__file__).resolve().parents[1]


def run_summary(*lines):
    output = StringIO()
    status = summarize(lines, "cam", "lcd", output)
    return status, output.getvalue()


class SummaryTests(unittest.TestCase):
    def test_real_legacy_log_has_two_complete_windows_but_no_payload_bytes(self):
        run = subprocess.run(
            [sys.executable, str(ROOT / "tools/summarize.py"),
             str(ROOT / "evidence/fixed-2475MHz.log")], capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn("RX total windows=2 ms=120048 displayed=1330 mean_fps=11.08 max_gap_ms=128", run.stdout)
        self.assertIn("windows_with_bytes=0/2 jpeg_bytes=n/a", run.stdout)
        self.assertIn("intervals_with_totals=0/96 jpeg_bytes=n/a", run.stdout)

    def test_weighted_window_totals_across_reboot_and_partial_byte_coverage(self):
        status, report = run_summary(
            "t0 lcd I (180000) screen: WINDOW ms=120000 displayed=1200 max_gap_ms=500 jpeg_bytes=12000000",
            "t1 lcd I (65000) screen: WINDOW ms=60000 displayed=0 max_gap_ms=60000 jpeg_bytes=0",
            "t2 lcd I (125000) screen: WINDOW ms=60000 displayed=1200 max_gap_ms=100",
            "t3 other I (185000) screen: WINDOW ms=60000 displayed=2 max_gap_ms=30000",
            "t4 cam I (5000) camera: TX frame=123 jpeg=42 interval_ms=1000 sent_delta=4 jpeg_bytes=20000",
            "t5 cam I (1100) camera: TX frame=4 jpeg=75 interval_ms=1500 sent_delta=1 jpeg_bytes=5000")
        self.assertEqual(status, 0)
        self.assertIn("ms=240000 displayed=2400 mean_fps=10.00 max_gap_ms=60000", report)
        self.assertIn("windows_with_bytes=2/3 ms=180000 frames=1200 jpeg_bytes=12000000 "
                      "mean_jpeg_B=10000.00 jpeg_kbit_s=533.33", report)
        self.assertIn("intervals_with_totals=2/2 ms=2500 frames=5 jpeg_bytes=25000 "
                      "mean_jpeg_B=5000.00 jpeg_kbit_s=80.00", report)

    def test_scene_results_and_empty_capture(self):
        status, report = run_summary(
            "t0 cam I (65000) camera: SCENE ms=60002 samples=4 invalid=1 oversized=1 "
            "jpeg_bytes=40000 p95_bytes=18000 max_bytes=18000",
            "t1 cam I (130000) camera: SCENE ms=60000 samples=0 invalid=540 oversized=0 "
            "jpeg_bytes=0 p95_bytes=-1 max_bytes=0")
        self.assertEqual(status, 0)
        self.assertIn("mean_jpeg_B=10000.00 p95_bytes=18000 max_bytes=18000", report)
        self.assertIn("mean_jpeg_B=n/a p95_bytes=n/a max_bytes=0", report)
        self.assertIn("completed_scenes=2", report)

    def test_partial_rx_stats_do_not_imply_a_complete_window(self):
        status, report = run_summary(
            "t0 lcd I (3000) screen: LCD frames=30 last=34 fps=10.1 packets=250 errors=0 live=1",
            "t1 cam I (1200) camera: TX frame=42 jpeg=3300 bytes sent=43 dropped=0",
            "t2 cam I (2300) camera: SCENE start")
        self.assertEqual(status, 1)
        self.assertIn("no complete LCD WINDOW record", report)

    def test_malformed_window_is_reported(self):
        with self.assertRaisesRegex(ValueError, "line 1: missing or invalid displayed"):
            run_summary("t0 lcd I (72000) screen: WINDOW ms=60000 max_gap_ms=250")

    def test_receive_stages_use_only_windows_with_complete_diagnostics(self):
        line = "t lcd I (72000) screen: WINDOW ms=60000 displayed=12 max_gap_ms=1000"
        new = line + " assembled=13 xor_repaired=4 partial_abandoned=2 queue_dropped=1"
        _, report = run_summary(line, new, new)
        self.assertIn("windows_with_counts=2/3 assembled=26 xor_repaired=8 partial_abandoned=4 queue_dropped=2", report)
        _, legacy = run_summary(line)
        self.assertIn("windows_with_counts=0/1 assembled=n/a", legacy)
        with self.assertRaisesRegex(ValueError, "missing or invalid partial_abandoned"):
            run_summary(line + " assembled=3 xor_repaired=1")
        with self.assertRaisesRegex(ValueError, "more XOR repairs"):
            run_summary(new.replace("xor_repaired=4", "xor_repaired=14"))


if __name__ == "__main__":
    unittest.main()
