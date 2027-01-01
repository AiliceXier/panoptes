import hashlib
import io
import shutil
import tempfile
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import call, patch

from tools import flash_pair


SCREEN = "MAC: 28:84:85:8f:26:fc\n"
CAMERA = "MAC: 28:84:85:88:aa:b4\n"
WRITE = ("-b", "460800", "--before", "default_reset", "--after", "hard_reset", "write_flash", "@flash_args")


class FirmwarePackageTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        self.firmware = self.root / "firmware"
        shutil.copytree(flash_pair.FIRMWARE, self.firmware)
        self.manifest = self.root / "SHA256SUMS"
        self.build = self.root / "BUILD.txt"
        self.app = self.firmware / "a3_video.bin"
        self.args = self.firmware / "flash_args"
        self.config = self.firmware / "extra" / "board data.bin"
        override = patch.object(flash_pair, "FIRMWARE", self.firmware)
        override.start()
        self.addCleanup(override.stop)

    def new_package(self):
        self.config.parent.mkdir()
        self.config.write_bytes(b"board config")
        with self.args.open("a", encoding="utf-8") as target:
            target.write('0x220000 "extra/board data.bin"\n')
        embedded = self.app.read_bytes()[0xb0:0xd0].hex()
        self.build.write_text(f"mode=FHSS\nelf_sha256={embedded}\n", encoding="utf-8")
        self.write_manifest()

    def write_manifest(self, omit=None):
        files = [self.build] + sorted(self.firmware.rglob("*"))
        self.manifest.write_text("".join(
            f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(self.root).as_posix()}\n"
            for p in files if p.is_file() and p != omit), encoding="utf-8")

    def assert_rejected_before_serial(self, message):
        with patch.object(flash_pair, "invoke") as run, self.assertRaisesRegex(SystemExit, message):
            flash_pair.main([])
        run.assert_not_called()

    def test_probe_must_be_explicit_and_only_writes_camera(self):
        self.new_package()
        with patch.object(flash_pair, "invoke") as run, redirect_stderr(io.StringIO()), redirect_stdout(io.StringIO()):
            with self.assertRaises(SystemExit):
                flash_pair.main(["--probe"])
            self.build.write_text(self.build.read_text().replace("FHSS", "VGA-PROBE"))
            self.write_manifest()
            flash_pair.main(["--check-only"])
            with self.assertRaises(SystemExit):
                flash_pair.main([])
            run.assert_not_called()
            run.return_value = SCREEN
            with self.assertRaisesRegex(SystemExit, "expected"):
                flash_pair.main(["--probe"])
            run.assert_called_once_with("COM17", "read_mac", capture=True)
            run.reset_mock()
            run.side_effect = [CAMERA, ""]
            flash_pair.main(["--probe", "--camera-port", "COM8"])
            self.assertEqual(run.call_args_list, [call("COM8", "read_mac", capture=True), call("COM8", *WRITE)])

    def test_sweep_requires_explicit_camera_only_flash(self):
        self.new_package()
        self.build.write_text(self.build.read_text().replace("FHSS", "VGA-SWEEP"))
        self.write_manifest()
        with patch.object(flash_pair, "invoke") as run, redirect_stderr(io.StringIO()), redirect_stdout(io.StringIO()) as out:
            with self.assertRaises(SystemExit):
                flash_pair.main([])
            run.assert_not_called()
            run.side_effect = [CAMERA, ""]
            flash_pair.main(["--probe"])
            self.assertEqual(run.call_args_list, [call("COM17", "read_mac", capture=True), call("COM17", *WRITE)])
            self.assertIn("VGA-SWEEP flashed", out.getvalue())

    def test_duplicate_mode_rejected(self):
        self.new_package()
        self.build.write_text(self.build.read_text() + "mode=VGA-PROBE\n")
        self.write_manifest()
        self.assert_rejected_before_serial("invalid firmware mode")

    def test_check_only_verifies_all_files_without_serial(self):
        self.new_package()
        with patch.object(flash_pair, "invoke") as run, redirect_stdout(io.StringIO()) as result:
            flash_pair.main(["--check-only"])
        run.assert_not_called()
        self.assertIn("Verified firmware package", result.getvalue())
        for file in (self.build, self.args, self.app, self.config):
            with self.subTest(file=file.name):
                original = file.read_bytes()
                file.write_bytes(original + b"x")
                self.assert_rejected_before_serial("does not match SHA256SUMS")
                file.write_bytes(original)

    def test_missing_manifest_or_build_never_selects_the_baseline(self):
        self.new_package()
        self.manifest.unlink()
        self.assert_rejected_before_serial("both BUILD.txt and SHA256SUMS")
        self.write_manifest()
        self.build.unlink()
        self.assert_rejected_before_serial("both BUILD.txt and SHA256SUMS")
        self.manifest.unlink()
        self.assert_rejected_before_serial("does not match archived baseline")

    def test_manifest_must_cover_every_flash_argument_and_build(self):
        self.new_package()
        self.write_manifest(omit=self.build)
        self.assert_rejected_before_serial("must cover BUILD.txt")
        self.write_manifest(omit=self.config)
        self.assert_rejected_before_serial("missing from SHA256SUMS: firmware/extra/board data.bin")

    def test_build_elf_must_match_image_even_with_valid_file_hashes(self):
        self.new_package()
        self.build.write_text("elf_sha256=" + "0" * 64 + "\n", encoding="utf-8")
        self.write_manifest()
        self.assert_rejected_before_serial("elf_sha256 does not match")

    def test_duplicate_entries_and_paths_outside_the_package_are_rejected(self):
        self.new_package()
        manifest = self.manifest.read_text(encoding="utf-8")
        self.manifest.write_text(manifest + manifest, encoding="utf-8")
        self.assert_rejected_before_serial("Duplicate SHA256SUMS entry")
        self.manifest.write_text(manifest + "0" * 64 + "  ../outside.bin\n", encoding="utf-8")
        self.assert_rejected_before_serial("Invalid package path")
        with self.args.open("a", encoding="utf-8") as target:
            target.write("0x230000 ../BUILD.txt\n")
        self.write_manifest()
        self.assert_rejected_before_serial("Invalid package path")

    def test_windows_baseline_checkout_and_damaged_baseline(self):
        self.args.write_bytes(self.args.read_bytes().replace(b"\r\n", b"\n").replace(b"\n", b"\r\n"))
        with patch.object(flash_pair, "invoke") as run, redirect_stdout(io.StringIO()) as result:
            flash_pair.main(["--check-only"])
        run.assert_not_called()
        self.assertIn("archived firmware", result.getvalue())
        self.app.write_bytes(b"different firmware")
        self.assert_rejected_before_serial("does not match archived baseline")


class FlashPairTests(unittest.TestCase):
    def test_default_and_custom_ports_verify_both_roles_before_writing(self):
        for args, screen, camera in [
            ([], "COM18", "COM17"),
            (["--screen-port", "/dev/cu.lcd", "--camera-port", "/dev/cu.cam"], "/dev/cu.lcd", "/dev/cu.cam"),
        ]:
            with self.subTest(screen=screen), patch.object(flash_pair, "invoke", side_effect=[SCREEN, CAMERA, "", ""]) as run:
                with redirect_stdout(io.StringIO()):
                    flash_pair.main(args)
                self.assertEqual(run.call_args_list, [call(screen, "read_mac", capture=True),
                                                      call(camera, "read_mac", capture=True),
                                                      call(screen, *WRITE), call(camera, *WRITE)])

    def test_wrong_second_board_leaves_first_board_unwritten(self):
        with patch.object(flash_pair, "invoke", side_effect=[SCREEN, SCREEN]) as run:
            with self.assertRaisesRegex(SystemExit, "COM17: expected 28:84:85:88:aa:b4"):
                flash_pair.main([])
            self.assertEqual(run.call_args_list, [call("COM18", "read_mac", capture=True),
                                                  call("COM17", "read_mac", capture=True)])

    def test_same_port_rejected_before_probing(self):
        with patch.object(flash_pair, "invoke") as run, redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit) as error:
                flash_pair.main(["--camera-port", "COM18"])
            self.assertEqual(error.exception.code, 2)
            run.assert_not_called()
