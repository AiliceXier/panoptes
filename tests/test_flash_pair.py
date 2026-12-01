import io
import unittest
from contextlib import redirect_stderr, redirect_stdout
from unittest.mock import call, patch

from tools import flash_pair


SCREEN = "MAC: 28:84:85:8f:26:fc\n"
CAMERA = "MAC: 28:84:85:88:aa:b4\n"
WRITE = ("-b", "460800", "--before", "default_reset", "--after", "hard_reset", "write_flash", "@flash_args")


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
