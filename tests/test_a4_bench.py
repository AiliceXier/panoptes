import io
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

from tools import a4_bench as bench


def sample(mode="S", seconds=60, hop=1):
    a = 32 if mode == "S" else 0 if mode == "B" else 64
    b = 32 if mode == "S" else 0 if mode == "A" else 64
    frames = seconds * 15 // (1 if mode == "S" else 2)
    settings = f"run=123 mode={mode} hop={hop} seconds={seconds}"
    tx = [f"\033[32mI (123) bench: A4 START role=TX {settings}\033[0m"]
    rx = [f"A4 START role=RX {settings}"]
    for i in range(frames):
        tx.append(f"A4 TX run=123 id={i} a={a} b={b} service_us={60000 if mode == 'S' else 120000} "
                  f"slot_max_us=1900 skew_max_us={312 if a and b else 0}")
        rx.append(f"I (124) bench: A4 RX run=123 id={i} a={(1<<a)-1:x} b={(1<<b)-1:x} ok=1")
    tx.append(f"A4 END role=TX run=123 elapsed_us={seconds*1_000_000}")
    rx.append(f"A4 END role=RX run=123 elapsed_us={(seconds+30)*1_000_000}")
    return tx, rx


def evaluate(tx, rx):
    with redirect_stdout(io.StringIO()) as out:
        status = bench.report(tx, rx)
    return status, out.getvalue()


class BenchTests(unittest.TestCase):
    def test_verified_bytes_once_and_unique_symbols(self):
        for mode, expected in (("A", "unique_A=28800 unique_B=0 mirrored_both=0"),
                               ("B", "unique_A=0 unique_B=28800 mirrored_both=0"),
                               ("M", "unique_A=0 unique_B=0 mirrored_both=28800"),
                               ("S", "unique_A=28800 unique_B=28800 mirrored_both=0")):
            with self.subTest(mode=mode):
                status, report = evaluate(*sample(mode))
                self.assertEqual(status, 1)
                self.assertIn(expected, report)
                self.assertIn("unique_Bps=187500.00" if mode == "S" else "unique_Bps=93750.00", report)

    def test_sync_and_fec_failures_count_against_full_window(self):
        tx, rx = sample()
        rx[1] = rx[1].replace("ffffffff", "fffffff0")  # 2 erasures in each group
        rx[2] = rx[2].replace("ok=1", "ok=0")  # Bad content despite enough symbols.
        del rx[3:-1]
        _, report = evaluate(tx, rx)
        self.assertIn("verified=1 no_sync=898 failed_after_sync=1", report)
        self.assertIn("both_missing=28740/28800", report)
        self.assertIn("verified_fps=0.01667 unique_Bps=208.33", report)
        self.assertIn("verified=0 no_sync=900", evaluate(tx, [rx[0], rx[-1]])[1])

    def test_mirror_data_and_partial_stripes(self):
        tx, rx = sample("M")
        rx[1] = rx[1].replace("a=ffffffffffffffff", "a=0")
        self.assertIn("unique_A=0 unique_B=64 mirrored_both=28736", evaluate(tx, rx)[1])
        # Losing 3 slots in the same group cannot be repaired by duplicate copies.
        rx[2] = rx[2].replace("ffffffffffffffff", "fffffffffffffeee")
        with self.assertRaisesRegex(ValueError, "impossible"):
            evaluate(tx, rx)
        tx, rx = sample()
        tx[1] = tx[1].replace("a=32 b=32", "a=28 b=28")
        rx[1] = rx[1].replace("ffffffff", "0fffffff")
        report = evaluate(tx, rx)[1]
        self.assertIn("incomplete=1", report)
        self.assertIn("verified=900", report)
        self.assertIn("both_missing=0/28796", report)
        rx[1] = rx[1].replace("a=0fffffff", "a=0ffffffe")
        with self.assertRaisesRegex(ValueError, "impossible"):
            evaluate(tx, rx)

    def test_strict_15min_thresholds_without_rounding(self):
        tx, rx = sample(seconds=900)
        del rx[12601:-1]  # exactly 14 fps, RX starts earlier
        for i in range(1, 676):
            tx[i] = tx[i].replace("60000", "66667")
        status, report = evaluate(tx, rx)
        self.assertEqual(status, 0)
        self.assertIn("over_period=675 service_p95_us=60000", report)
        self.assertIn("verified_fps=14.00000", report)
        self.assertIn("unique_Bps=175000.00", report)
        tx[-1] = tx[-1].replace("900000000", "900000001")
        self.assertEqual(evaluate(tx, rx)[0], 1)
        tx[-1] = tx[-1].replace("900000001", "900000000")
        tx[676] = tx[676].replace("60000", "66667")
        status, report = evaluate(tx, rx)
        self.assertEqual(status, 1)
        self.assertIn("over_period=676 service_p95_us=66667", report)

    def test_partial_attempts_cannot_reduce_p95(self):
        tx, rx = sample()
        for i in range(1, 47):
            tx[i] = (tx[i].replace("a=32 b=32", "a=0 b=0").replace("60000", "0")
                     .replace("1900", "0").replace("312", "0"))
        del rx[1:47]
        self.assertIn("service_p95_us=n/a", evaluate(tx, rx)[1])

    def test_fixed_frequency_and_short_coverage_cannot_pass(self):
        self.assertEqual(evaluate(*sample(seconds=900, hop=0))[0], 1)
        tx, rx = sample(seconds=900)
        rx[-1] = rx[-1].replace("930000000", "899999999")
        self.assertEqual(evaluate(tx, rx)[0], 1)

    def test_rejects_cross_run_and_malformed_evidence(self):
        tx, rx = sample()
        for side in (tx, rx):
            for index, before, after in ((0, "run=123", "run=0"), (0, "run=123", "run=4294967296"),
                                         (0, "hop=1", "hop=0"), (1, "run=123", "run=124"),
                                         (1, "id=0", "id=-1"), (2, "id=1", "id=0"),
                                         (2, "id=1", "id=900"), (2, "id=1", "id=1 id=1"),
                                         (-1, "run=123", "run=5"), (-1, "elapsed_us=", "junk=")):
                broken = side[:]
                broken[index] = broken[index].replace(before, after)
                with self.subTest(index=index, after=after), self.assertRaises(ValueError):
                    evaluate(broken, rx) if side is tx else evaluate(tx, broken)
            for broken in (side[:-1], side[1:], side+side, side+["A4 ERROR timeout"],
                           side[:1]+["ESP-ROM:esp32s3"]+side[1:], side[:1]+["A4 RX"]+side[1:],
                           side[:1]+[side[2], side[1]]+side[3:]):
                with self.assertRaises(ValueError):
                    evaluate(broken, rx) if side is tx else evaluate(tx, broken)
        with self.assertRaises(ValueError):
            evaluate(tx[:1]+tx[2:], rx)
        with self.assertRaises(ValueError):
            evaluate(rx, tx)

    def test_slot_and_timing_ranges(self):
        tx, rx = sample()
        for change in ("a=33 b=33", "a=32 b=31", "a=31 b=31"):
            with self.subTest(change=change), self.assertRaises(ValueError):
                evaluate([tx[0], tx[1].replace("a=32 b=32", change), *tx[2:]], rx)
        for change in ("0", "60001", "x"):
            with self.subTest(change=change), self.assertRaises(ValueError):
                evaluate([tx[0], tx[1].replace("1900", change), *tx[2:]], rx)
        for value in ("1ffffffff", "0xffffffff", "badmask", ""):
            with self.subTest(value=value), self.assertRaises(ValueError):
                evaluate(tx, [rx[0], rx[1].replace("a=ffffffff", "a="+value), *rx[2:]])
        tx, rx = sample("B")
        with self.assertRaises(ValueError):
            evaluate(tx, [rx[0], rx[1].replace("a=0", "a=1"), *rx[2:]])

    def test_cli_and_serial_boot_noise(self):
        with tempfile.TemporaryDirectory() as d:
            paths = [str(Path(d)/name) for name in ("tx.log", "rx.log")]
            for path, rows in zip(paths, sample()):
                Path(path).write_text("\r\n".join(["ESP-ROM:esp32s3", "A4 READY", *rows]), encoding="utf-8")
            with redirect_stdout(io.StringIO()):
                self.assertEqual(bench.main(paths), 1)
            with redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as error:
                bench.main(paths[::-1])
            self.assertEqual(error.exception.code, 2)

    def test_optional_firmware_fingerprints_must_agree(self):
        tx, rx = sample()
        a = "A4 READY elf_sha256=" + "ab"*32
        b = "A4 READY elf_sha256=" + "cd"*32
        self.assertIn("elf_sha256=unverified", evaluate([a, *tx], rx)[1])
        self.assertIn(a[9:], evaluate([a, a, *tx], [a, *rx])[1])
        for first, second in (([a], [b]), ([a, b], []), ([a[:-1]], [])):
            with self.assertRaises(ValueError):
                evaluate(first+tx, second+rx)


if __name__ == "__main__":
    unittest.main()
