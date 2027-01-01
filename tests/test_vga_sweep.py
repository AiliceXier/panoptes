import io
import sys
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import MagicMock, patch

from tools import vga_sweep as sweep


BANNER = "I (905) video: CAMERA board running a3_video mode=VGA-SWEEP"


def scene(step, boot=1, cycle=1, size=12000, n=900, gap=0, invalid=0, ms=60000):
    quality = (22, 26, 30, 34)[step-1]
    return (f"I ({step*61500}) camera: SCENE ms={ms} samples={n} invalid={invalid} oversized=0 "
            f"jpeg_bytes={size*n} p95_bytes={size if n else -1} max_bytes={size if n else 0} "
            f"width=640 height=480 quality={quality} max_gap_slots={gap} "
            f"sweep={cycle} step={step} boot={boot}")


def cycle(boot=1, **kwargs):
    return [scene(step, boot, **kwargs) for step in range(1, 5)]


class SweepTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.logs = [Path(temp.name)/name for name in ("static.log", "walk.log", "texture.log")]

    def report(self, rounds, *options):
        paths = []
        for path, rows in zip(self.logs, rounds):
            path.write_text("\n".join(rows), encoding="utf-8")
            paths.append(str(path))
        with redirect_stdout(io.StringIO()) as out:
            status = sweep.main(["report", *paths, *options])
        return status, out.getvalue()

    def test_selects_smallest_passing_all_scenes_using_unrounded_values(self):
        # Q22 fails only on texture. Q26 fails only on walking by 1 ms.
        rows = [cycle(1), cycle(2), cycle(3)]
        rows[2][0] = scene(1, 3, size=12501)
        rows[1][1] = scene(2, 2, n=870, gap=1, ms=60001)
        rows[0][2] = scene(3, 1, size=12500, n=870, gap=1, invalid=10)
        status, report = self.report(rows)
        self.assertEqual(status, 0)
        self.assertIn("MODEL candidate Q=30", report)
        self.assertIn("capacity_B=12992", report)
        self.assertIn("12501", report)
        self.assertEqual(report.count("WORST"), 4)
        self.assertIn("14.4998", report)
        self.assertIn("LCD", report)

    def test_slot_budget_tightens_p95_limit_and_no_candidate(self):
        rows = [cycle(boot) for boot in (1, 2, 3)]
        self.assertIn("MODEL candidate Q=22", self.report(rows)[1])
        status, report = self.report(rows, "--packet-us", "2000")
        self.assertEqual(status, 1)
        self.assertIn("NO CANDIDATE", report)
        self.assertIn("P95_B <= 11648", report)

    def test_empty_windows_and_consecutive_gaps_fail_per_setting(self):
        empty = cycle(3, n=0, invalid=892, gap=900)
        status, report = self.report([cycle(1), cycle(2), empty])
        self.assertEqual(status, 1)
        self.assertIn("n/a", report)
        self.assertIn("NO CANDIDATE", report)
        empty[1] = scene(2, 3, n=898, gap=2)
        empty[2] = scene(3, 3)
        status, report = self.report([cycle(1), cycle(2), empty])
        self.assertEqual(status, 0)
        self.assertIn("MODEL candidate Q=30", report)

    def test_previews_but_requires_three_distinct_rounds(self):
        for count in (1, 2):
            status, report = self.report([cycle(i) for i in range(count)])
            self.assertEqual(status, 1)
            self.assertIn("PREVIEW ONLY", report)
            self.assertNotIn("MODEL candidate", report)
        with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as exit_code:
            self.report([cycle(), cycle(2), cycle(size=9999)])
        self.assertEqual(exit_code.exception.code, 2)
        status, _ = self.report([cycle(cycle=i) for i in (1, 2, 3)])
        self.assertEqual(status, 0)

    def test_rejects_incomplete_mixed_and_restarted_rounds(self):
        a, b, c, d = cycle()
        restart = [BANNER, "ESP-ROM:esp32s3", "rst:0x1", "I (100) camera: LOOPBACK"]
        bad = [[], [a, b, c], [b, c, d], [a, b, d], [a, b, b, d], [a, c, b, d],
               [c, d, a, b, c, d], cycle()+cycle(cycle=2),
               [a, b, scene(3, cycle=2), d], [a, b, *cycle(boot=2)[2:]],
               [a, "camera: SCENE start VGA-PROBE quality=22 sweep=1 step=1 boot=1", b, c, d],
               [BANNER.replace("VGA-SWEEP", "VGA-PROBE"), a, b, c, d]]
        for rows in bad + [[a, b, marker, c, d] for marker in restart]:
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                sweep.read_round(rows)

    def test_rejects_malformed_and_impossible_scene_statistics(self):
        row = scene(1)
        bad = [row+" step=1", row+" boot=x", row.replace(" boot=1", ""), row.replace("640", "320"),
               row.replace("quality=22", "quality=34"), row.replace("10800000", "1"),
               row.replace("oversized=0", "oversized=1"), row.replace("12000", "-1"),
               scene(1, n=901), scene(1, cycle=0), scene(1, ms=59999), scene(1, invalid=1),
               scene(1, gap=1), scene(1, n=850), scene(1, n=400, gap=1),
               scene(1, size=131073).replace("oversized=0", "oversized=900"),
               scene(1, n=0, gap=900).replace("jpeg_bytes=0", "jpeg_bytes=1")]
        for line in bad:
            with self.subTest(line=line), self.assertRaises(ValueError):
                sweep.read_round([line, *cycle()[1:]])

    def test_live_requires_fresh_start_while_results_only_exports_remain_readable(self):
        self.assertEqual(len(sweep.read_round(cycle())), 4)
        with redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, "incomplete"):
            sweep.read_round(iter(cycle()), live=True)
        start = "camera: SCENE start VGA-PROBE quality=22 sweep=1 step=1 boot=1"
        for wrong in ("quality=26", "boot=2", "boot=1 boot=1"):
            original = "quality=22" if wrong.startswith("quality") else "boot=1"
            with self.subTest(wrong=wrong), self.assertRaises(ValueError):
                sweep.read_round([start.replace(original, wrong), *cycle()])

    def test_serial_retains_raw_tail_joins_partial_reads_and_stops_after_one_round(self):
        first = scene(1, cycle=2).replace("(61500)", "(310000)")
        first = first.replace("sweep=2 step=1 boot=1", "boot=1 step=1 sweep=2")
        start = "I (248500) camera: SCENE start VGA-PROBE quality=22 sweep=2 step=1 boot=1"
        # Joined during Q22. All four results of sweep 1 are present but its
        # first start is missing. Both capture and replay must select sweep 2.
        lines = [BANNER, *cycle(), start, "\x1b[32m"+first+"\x1b[0m"]
        for i in (2, 3, 4):
            lines.append(scene(i, cycle=2).replace(str(i*61500), str(250000+i*61500)))
        raw = ("\r\n".join(lines)+"\r\n").encode()
        chunks = raw.splitlines(keepends=True)
        chunks[6:7] = [chunks[6][:40], b"", chunks[6][40:]]
        log = self.logs[0]
        with patch.dict(sys.modules, {"serial": MagicMock()}) as modules, redirect_stdout(io.StringIO()) as out:
            camera = modules["serial"].Serial.return_value.__enter__.return_value
            camera.readline.side_effect = chunks
            self.assertEqual(sweep.main(["capture", "--camera-port", "COM17", "--out", str(log)]), 0)
            self.assertFalse(camera.dtr or camera.rts)
            camera.open.assert_called_once()
            with self.assertRaises(FileExistsError):
                sweep.capture("COM17", log)
        self.assertIn("Ignoring partial sweep=1 step=1", out.getvalue())
        self.assertIn("Starting fresh sweep=2", out.getvalue())
        self.assertIn("step=4/4 Q=34", out.getvalue())
        self.assertEqual(log.read_bytes(), raw)
        self.assertEqual(sweep.read_round(log.read_text().splitlines())[0]["sweep"], 2)
        with redirect_stdout(io.StringIO()) as replay:
            self.assertEqual(sweep.main(["report", str(log)]), 1)
        self.assertIn("boot=1 sweep=2", replay.getvalue())

    def test_serial_timeout_keeps_partial_log(self):
        with patch.dict(sys.modules, {"serial": MagicMock()}) as modules, redirect_stdout(io.StringIO()):
            camera = modules["serial"].Serial.return_value.__enter__.return_value
            camera.readline.return_value = b"partial camera: SCENE ms=600"
            with patch.object(sweep.time, "monotonic", side_effect=[0, 1, 540]):
                with self.assertRaisesRegex(ValueError, "timeout"):
                    sweep.capture("COM17", self.logs[0])
            self.assertEqual(self.logs[0].read_bytes(), camera.readline.return_value)

    def test_cli_input_errors(self):
        for args in (["capture", "--camera-port", "COM17", "--out", "x", "--timeout", "0"],
                     ["report", "x", "--packet-us", "1040"], ["report", "x", "--reserve-us", "-1"],
                     ["report", str(self.logs[0])]):
            with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as error:
                sweep.main(args)
            self.assertEqual(error.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
