import io
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import MagicMock, patch

from tools import a4_capture as capture


READY = b"A4 READY elf_sha256=" + b"abc12345"*8 + b"\r\n"


class Port:
    def __init__(self, role, order, banner=READY):
        self.role = role
        self.order = order
        self.lines = [b"boot\n", banner[:8], b"", banner[8:]]
        self.commands = []
        self.closed = False

    def open(self):
        assert self.dtr is False and self.rts is False

    def close(self):
        self.closed = True

    def write(self, cmd):
        self.commands.append(cmd)
        self.order.append(self.role)
        self.lines.extend([
            f"A4 START role={self.role} run=123 mode=S hop=1 seconds=60\r\n".encode(),
            f"A4 {self.role} run=123 id=".encode(), b"0 a=0 b=0\n",
            f"A4 END role={self.role} run=123 elapsed_us=60000001\n".encode(),
        ])
        return len(cmd)

    def readline(self, size):
        if not self.lines:
            return b""
        line = self.lines.pop(0)
        if line.startswith(b"A4 START"):
            self.order.append(f"start {self.role}")
        return line


class BenchCaptureTests(unittest.TestCase):
    def setUp(self):
        self.order = []
        self.ports = {role: Port(role, self.order) for role in ("RX", "TX")}
        self.logs = {role: io.BytesIO() for role in self.ports}

    def record(self):
        with redirect_stdout(io.StringIO()):
            capture.record(self.ports, self.logs, "S", 1, 60, 123)

    def test_capture_handshake_and_no_overwrite(self):
        serial = MagicMock()
        serial.Serial.side_effect = self.ports.values()
        with tempfile.TemporaryDirectory() as temp, patch.dict(sys.modules, serial=serial), \
                patch.object(capture.secrets, "randbelow", return_value=122), redirect_stdout(io.StringIO()):
            out = Path(temp) / "trial"
            args = ["--tx-port", "COM5", "--rx-port", "COM4", "--out", str(out),
                    "--mode", "S", "--hop", "1", "--seconds", "60"]
            self.assertEqual(capture.main(args), 0)
            self.assertEqual(self.order, ["RX", "start RX", "TX", "start TX"])
            for role, port in self.ports.items():
                self.assertTrue(port.closed)
                self.assertEqual(port.commands, [f"{role} S 1 60 123\n".encode()])
                data = (out / f"{role.lower()}.log").read_bytes()
                self.assertTrue(data.startswith(b"boot\n" + READY))
                self.assertIn(b"id=0 a=0 b=0\n", data)
                self.assertTrue(data.endswith(b"elapsed_us=60000001\n"))
            with self.assertRaises(FileExistsError):
                capture.capture("COM5", "COM4", out, "S", 1, 60)
            self.assertEqual(serial.Serial.call_count, 2)

    def test_no_commands_to_mixed_or_invalid_firmware(self):
        for digest in (b"b"*64, b"0"*64, b"f"*64):
            ports = {role: Port(role, self.order) for role in self.ports}
            ports["TX"] = Port("TX", self.order, b"A4 READY elf_sha256=" + digest + b"\n")
            with self.assertRaisesRegex(ValueError, "ELF"):
                capture.record(ports, self.logs, "S", 1, 60, 123)
            self.assertEqual(self.order, [])

    def test_no_tx_on_wrong_rx_ack(self):
        with self.assertRaisesRegex(ValueError, "START"), redirect_stdout(io.StringIO()):
            capture.record(self.ports, self.logs, "A", 0, 900, 123)
        self.assertEqual(self.ports["TX"].commands, [])

    def test_errors_reject_partial_capture(self):
        for bad in (b"A4 ERROR SPI\n", b"ESP-ROM:esp32s3\n", READY, b"A4 END role=RX run=44 elapsed_us=1\n"):
            with self.subTest(bad=bad):
                self.ports = {role: Port(role, self.order) for role in self.ports}
                rx = self.ports["RX"]
                def broken(cmd):
                    result = Port.write(rx, cmd)
                    rx.lines[-1] = bad
                    return result
                rx.write = broken
                with self.assertRaises(ValueError):
                    self.record()

    def test_timeout_preserves_incomplete_input(self):
        self.ports["RX"].lines = [b"A4 READY elf_sha"]
        with patch.object(capture.time, "monotonic", side_effect=[0, 0, 21]), self.assertRaisesRegex(ValueError, "timeout"):
            self.record()
        self.assertEqual(self.logs["RX"].getvalue(), b"A4 READY elf_sha")
        self.assertFalse(self.order)

    def test_reject_same_uart_before_open(self):
        for a, b in (("COM4", "com4"), ("/dev/tty.usb1", "/dev/cu.usb1"), ("", "COM4")):
            with self.assertRaisesRegex(ValueError, "different"):
                capture.capture(a, b, Path("unused"), "S", 1, 60)


if __name__ == "__main__":
    unittest.main()
