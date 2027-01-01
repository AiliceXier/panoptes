import io
import math
import sys
import tempfile
import unittest
from contextlib import redirect_stdout, redirect_stderr
from pathlib import Path
from unittest.mock import Mock, patch

from tools import link_budget as link

A3, MIRROR, STRIPE = link.MODES
SCENE = ("I (61130) camera: SCENE ms=60030 samples=802 invalid=1 oversized=3 "
         "jpeg_bytes=4000040 p95_bytes=6201 max_bytes=35001")
PROBE = SCENE + " width=640 height=480 quality=26"


def round_robin(k):
    groups = [0] * math.ceil(k / 16)
    for i in range(k):
        groups[(i // 2) % len(groups)] += 1
    return groups


class BudgetTests(unittest.TestCase):
    def test_slot_and_packet_boundaries(self):
        for mode, size, packets, slots in [(A3, 228, 3, 3), (A3, 229, 4, 4),
                                           (MIRROR, 16*224, 36, 18), (STRIPE, 16*224+1, 21, 11),
                                           (STRIPE, 12500, 64, 32), (STRIPE, 24000, 122, 61)]:
            with self.subTest(mode=mode, size=size):
                row = link.estimate(mode, size)
                self.assertEqual((row.packets, row.slots, row.service_us),
                                 (packets, slots, slots*1800+6000))
        with self.assertRaises(ValueError):
            link.estimate(A3, 32769)
        with self.assertRaises(ValueError):
            link.estimate(STRIPE, 65536)

    def test_capacity_actual_last_byte_and_next_byte(self):
        for mode, expected in zip(link.MODES, (7068, 6496, 12992)):
            self.assertEqual(link.capacity(mode, 15, 1800, 6000), expected)
            self.assertLessEqual(link.estimate(mode, expected).service_us*15, 1000000)
            self.assertGreater(link.estimate(mode, expected+1).service_us*15, 1000000)
            self.assertEqual(link.capacity(mode, 10, 1800, 100000), 0)
            self.assertEqual(link.capacity(mode, 1, 1800, 0), link.LIMITS[link.MODES.index(mode)])

    def test_balanced_groups_and_slot_counts(self):
        for k in range(1, 294):
            with self.subTest(k=k):
                lengths = round_robin(k)
                self.assertEqual(list(link.group_lengths(k)), lengths)
                self.assertTrue(1 <= min(lengths) <= max(lengths) <= 16)
                self.assertEqual(sum(n % 2 for n in lengths), k % 2)
                symbols = k + 2 * math.ceil(k / 16)
                for size in ((k-1)*224 + 1, min(65535, k*224)):
                    stripe = link.estimate(STRIPE, size)
                    mirror = link.estimate(MIRROR, size)
                    self.assertEqual((stripe.packets, stripe.slots),
                                     (symbols, sum(math.ceil((n+2)/2) for n in lengths)))
                    self.assertEqual(stripe.slots, math.ceil(symbols / 2))
                    self.assertEqual((mirror.packets, mirror.slots), (2*symbols, symbols))

    def test_fec_against_binomial_reference(self):
        def recover(n, p):
            return sum(math.comb(n, i)*p**i*(1-p)**(n-i) for i in range(3))

        def paired(n, p):
            # Perfectly correlated pairs lose zero or two symbols. One lost
            # pair is repairable only if the optional singleton arrives.
            pairs, odd = divmod(n, 2)
            return (1-p)**pairs + pairs*p*(1-p)**(pairs-1+odd)

        for p in (0, .02, .4, 1):
            for k in range(1, 294):
                size = min(65535, k*224)
                lengths = round_robin(k)
                for mode, corr, loss, probability in [(STRIPE, 0, p, recover), (MIRROR, 0, p*p, recover),
                                                      (STRIPE, 1, p, paired), (MIRROR, 1, p, recover)]:
                    expected = math.prod(probability(n+2, loss) for n in lengths)
                    actual = link.estimate(mode, size, loss=p, correlation=corr).recoverable
                    self.assertTrue(math.isclose(actual, expected, rel_tol=1e-12),
                                    (mode, k, p, corr, actual, expected))
            self.assertAlmostEqual(link.estimate(A3, 228, loss=p).recoverable, 1-p**3)
            self.assertAlmostEqual(link.estimate(A3, 456, loss=p).recoverable,
                                   (1-p)**2 + 2*p*(1-p)*(1-p*p))
            # Two data, two parity. Each correlated slot erases zero or two.
            self.assertAlmostEqual(link.estimate(STRIPE, 448, loss=p, correlation=1).recoverable, 1-p*p)

    def test_legacy_probe_and_damaged_logs(self):
        results = list(link.scenes(["camera: SCENE start", SCENE, "\x1b[32m"+PROBE+"\x1b[0m"]))
        self.assertIn("320x240", results[0][0])
        self.assertIn("640x480 probe Q=26", results[1][0])
        self.assertEqual(results[1][1], (6201, 35001))
        for bad in ("camera: SCENE start", SCENE + " ms=60500", SCENE.replace("6201", "-1"),
                    PROBE.replace("60030", "100"), SCENE.replace("4000040", "42"),
                    SCENE.replace("35001", "30000"), PROBE.replace("height=480", "")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                list(link.scenes([bad]))

    def test_capture_and_replay_without_overwriting_log(self):
        with tempfile.TemporaryDirectory() as folder, patch.dict(sys.modules, {"serial": Mock()}) as mods:
            cam = io.BytesIO(("boot\n"+PROBE+"\n").encode())
            mods["serial"].Serial.return_value = cam
            log = Path(folder)/"raw.log"
            with redirect_stdout(io.StringIO()) as out:
                link.main(["--probe-port", "COM17", "--save-log", str(log)])
            self.assertIn("valid_capture_fps=", out.getvalue())
            self.assertIn("OUTSIDE FORMAT", out.getvalue())
            with redirect_stdout(io.StringIO()) as replay:
                link.main(["--scene-log", str(log)])
            self.assertEqual(replay.getvalue(), out.getvalue())
            with self.assertRaises(FileExistsError):
                link.capture_probe("COM17", log)
            self.assertEqual(log.read_text(), "boot\n"+PROBE+"\n")

    def test_cli_refuses_impossible_inputs(self):
        for args in (["--fps", "0"], ["--packet-us", "900"], ["--loss", "nan"],
                     ["--correlation", "1.01"], ["--save-log", "any"], ["--jpeg-bytes", "-1"]):
            with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                link.main(args)
