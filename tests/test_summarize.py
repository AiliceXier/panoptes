from io import StringIO
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from tools.summarize import summarize


ROOT = Path(__file__).resolve().parents[1]
RX_WINDOW = "t lcd I (65000) screen: WINDOW ms=60000 max_gap_ms=25000"
TX_INTERVAL = "t cam I (1200) camera: TX frame=14 interval_ms=1000 sent_delta=1 jpeg_bytes=1400"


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
        window = " screen: WINDOW ms=60000 displayed=12 max_gap_ms=1000"
        stages = " assembled=13 xor_repaired=4 partial_abandoned=2 queue_dropped=1"
        line = "2026-11-28T21:31:00.000000 lcd I (72000)" + window
        new = "2026-11-28T21:32:00.000000 lcd I (132000)" + window + stages
        later = "2026-11-28T21:33:00.000000 lcd I (192000)" + window + stages
        _, report = run_summary(line, new, later)
        self.assertIn("windows_with_counts=2/3 assembled=26 xor_repaired=8 partial_abandoned=4 queue_dropped=2", report)
        _, legacy = run_summary(line)
        self.assertIn("windows_with_counts=0/1 assembled=n/a", legacy)
        with self.assertRaisesRegex(ValueError, "missing or invalid partial_abandoned"):
            run_summary(line + " assembled=3 xor_repaired=1")
        with self.assertRaisesRegex(ValueError, "more XOR repairs"):
            run_summary(new.replace("xor_repaired=4", "xor_repaired=14"))

    def test_nonadjacent_evidence_repeated_verbatim_is_rejected(self):
        events = {
            "WINDOW": "lcd I (65000) screen: WINDOW ms=60000 displayed=600 max_gap_ms=200",
            "TX": "cam I (65000) camera: TX frame=14 interval_ms=1000 sent_delta=1 jpeg_bytes=1400",
            "SCENE": ("cam I (65000) camera: SCENE ms=60000 samples=1 invalid=0 oversized=0 "
                      "jpeg_bytes=1400 p95_bytes=1400 max_bytes=1400"),
        }
        for kind, message in events.items():
            first = "2026-11-28T21:31:05.000012 " + message
            later = "2026-11-28T21:32:05.000012 " + message.replace("(65000)", "(125000)")
            with self.subTest(kind=kind), self.assertRaisesRegex(ValueError, f"line 3: duplicate {kind}"):
                run_summary(first, later, first)

    def test_concatenated_copy_of_archived_capture_cannot_double_totals(self):
        archive = (ROOT / "evidence/fixed-2475MHz.log").read_bytes()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "concatenated.log"
            path.write_bytes(archive + archive)
            run = subprocess.run([sys.executable, str(ROOT / "tools/summarize.py"), str(path)],
                                 capture_output=True, text=True)
        self.assertNotEqual(run.returncode, 0)
        self.assertRegex(run.stderr, r"line \d+: duplicate (TX|WINDOW)")
        self.assertNotIn("RX total windows=", run.stdout)

    def test_distinct_times_ticks_and_ports_and_repeated_lcd_status_are_valid(self):
        first = "2026-11-28T21:31:05.001000"
        later = "2026-11-28T21:32:05.001000"
        window = "lcd I (65000) screen: WINDOW ms=60000 displayed=600 max_gap_ms=200"
        status_line = f"{later} lcd I (65000) screen: LCD frames=600 last=840 fps=10.0"
        tx = "cam I (65000) camera: TX frame=14 interval_ms=1000 sent_delta=1 jpeg_bytes=1400"
        status, report = run_summary(f"{first} {window}", f"{later} {window}",
                                     f"{later} {window.replace('(65000)', '(125000)')}",
                                     status_line, f"{later} {tx}", status_line)
        self.assertEqual(status, 0, report)
        self.assertIn("RX total windows=3 ms=180000 displayed=1800", report)
        self.assertIn("TX intervals_with_totals=1/1 ms=1000 frames=1 jpeg_bytes=1400", report)

    def test_timing_weights_only_measured_frames_calls_and_attempts(self):
        _, report = run_summary(
            RX_WINDOW + " displayed=800",
            RX_WINDOW + " displayed=2 rx_assembly_us=6000 rx_queue_us=1000 rx_decode_us=6000 rx_paint_us=8000",
            RX_WINDOW + " displayed=10 rx_assembly_us=24000 rx_queue_us=17000 rx_decode_us=21000 rx_paint_us=112000",
            TX_INTERVAL,
            TX_INTERVAL + " capture_calls=3 capture_wait_us=9000 tx_attempts=1 tx_work_us=12000",
            TX_INTERVAL + " capture_calls=9 capture_wait_us=15000 tx_attempts=4 tx_work_us=33000")
        self.assertIn("RX timing windows=2/3 displayed=12 mean_assembly_ms=2.500 mean_queue_ms=1.500 "
                      "mean_decode_ms=2.250 mean_paint_ms=10.000", report)
        self.assertIn("TX timing intervals=2/3 capture_calls=12 mean_capture_wait_ms=2.000 "
                      "tx_attempts=5 mean_tx_work_ms=9.000", report)

    def test_legacy_missing_and_measured_zero_samples_keep_means_unavailable(self):
        rx_empty = RX_WINDOW.replace("max_gap_ms=25000", "max_gap_ms=60000") + " displayed=0"
        tx_empty = TX_INTERVAL.replace("sent_delta=1 jpeg_bytes=1400", "sent_delta=0 jpeg_bytes=0")
        for expected, rx, tx in (
                ("0/1", RX_WINDOW + " displayed=600", TX_INTERVAL),
                ("1/1", rx_empty + " rx_assembly_us=0 rx_queue_us=0 rx_decode_us=0 rx_paint_us=0",
                 tx_empty + " capture_calls=0 capture_wait_us=0 tx_attempts=0 tx_work_us=0")):
            with self.subTest(coverage=expected):
                _, report = run_summary(rx, tx)
                self.assertIn("RX timing windows=" + expected, report)
                self.assertIn("TX timing intervals=" + expected, report)
                for name in ("mean_assembly_ms", "mean_queue_ms", "mean_decode_ms", "mean_paint_ms",
                             "mean_capture_wait_ms", "mean_tx_work_ms"):
                    self.assertIn(name + "=n/a", report)
        status, report = run_summary("t cam I (1200) camera: TX frame=14 capture_calls=4 "
                                     "capture_wait_us=6004 tx_attempts=0 tx_work_us=0")
        self.assertEqual(status, 0, report)
        self.assertIn("capture_calls=4 mean_capture_wait_ms=1.501 tx_attempts=0 mean_tx_work_ms=n/a", report)

    def test_partial_negative_or_unaccounted_timing_is_reported_with_source_line(self):
        rx = RX_WINDOW + " displayed=2 rx_assembly_us=0 rx_queue_us=0 rx_decode_us=1 rx_paint_us=0"
        tx = "t cam I (1200) camera: TX frame=14 capture_calls=4 capture_wait_us=8000 tx_attempts=1 tx_work_us=1000"
        for row in (rx.replace(" rx_paint_us=0", ""), rx.replace("rx_queue_us=0", "rx_queue_us=-2"),
                    rx.replace("displayed=2", "displayed=0"), tx.replace(" tx_attempts=1", ""),
                    tx.replace("capture_wait_us=8000", "capture_wait_us=-1"),
                    tx.replace("capture_calls=4", "capture_calls=0"),
                    tx.replace("tx_attempts=1", "tx_attempts=0")):
            with self.subTest(row=row), self.assertRaisesRegex(ValueError, "line 2:"):
                run_summary("unrelated first line", row)


if __name__ == "__main__":
    unittest.main()
