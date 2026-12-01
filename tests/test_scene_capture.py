import queue
import unittest

from tools.observe import SceneCapture


TX = "I (1050) camera: TX frame=10"
START = "I (1100) camera: SCENE start"
RESULT = ("I (61130) camera: SCENE ms=60030 samples=802 invalid=1 oversized=3 "
          "jpeg_bytes=4000040 p95_bytes=6201 max_bytes=25001")


class SceneCaptureTests(unittest.TestCase):
    def setUp(self):
        self.commands = queue.Queue()
        self.capture = SceneCapture(self.commands, "cam", clock=lambda: 1)

    def test_requests_once_and_finishes_after_ack(self):
        self.capture.update("screen", TX, 0)
        self.capture.update("cam", RESULT, 0)
        self.assertTrue(self.commands.empty())
        self.capture.update("cam", TX, 0.2)
        self.capture.update("cam", START, 0.5)
        self.capture.update("cam", TX, 2)
        self.assertEqual(self.commands.get_nowait(), b"s")
        self.assertTrue(self.commands.empty())
        self.capture.update("cam", RESULT, 2)
        self.capture.update("screen", START, 2)
        self.assertEqual(self.capture.phase, "request")
        self.capture.update("cam", START, 2)
        self.capture.update("screen", RESULT, 62)
        self.assertEqual(self.capture.phase, "collect")
        self.assertIn("samples=802", self.capture.update("cam", RESULT, 62))
        self.assertTrue(self.capture.good)
        self.assertEqual(self.capture.phase, "done")

    def test_acknowledgement_timeout_and_busy(self):
        for response, received, reason in (("camera: SCENE busy", 2, "already measuring"),
                                           (START, 7, "no SCENE start acknowledgement")):
            with self.subTest(reason=reason):
                capture = SceneCapture(self.commands, "cam", clock=lambda: 1)
                capture.update("cam", TX, 1)
                self.assertIn(reason, capture.update("cam", response, received))
                self.assertFalse(capture.good)
                self.assertEqual(capture.phase, "done")
                self.assertEqual(self.commands.get_nowait(), b"s")
                self.assertTrue(self.commands.empty())

    def test_deadline_reports_missing_stage(self):
        self.assertIn("no camera TX", self.capture.incomplete())
        self.capture.update("cam", TX, 1)
        self.assertFalse(self.capture.ack_timed_out(5))
        self.assertTrue(self.capture.ack_timed_out(6))
        self.assertIn("no SCENE start", self.capture.incomplete())
        self.capture.update("cam", START, 2)
        self.assertFalse(self.capture.ack_timed_out(90))
        self.assertIn("missing 60 s", self.capture.incomplete())

    def test_short_or_partial_result_does_not_complete_successfully(self):
        for result in (RESULT.replace("60030", "59999"), RESULT.rsplit(" ", 1)[0]):
            capture = SceneCapture(self.commands, "cam", clock=lambda: 1)
            capture.update("cam", TX, 1)
            capture.update("cam", START, 2)
            self.assertIn("INCOMPLETE", capture.update("cam", result, 62))
            self.assertFalse(capture.good)

    def test_no_valid_frames_still_records_finished_measurement(self):
        self.capture.update("cam", TX, 1)
        self.capture.update("cam", START, 2)
        result = ("camera: SCENE ms=60021 samples=0 invalid=672 oversized=0 "
                  "jpeg_bytes=0 p95_bytes=-1 max_bytes=0")
        self.assertIn("samples=0", self.capture.update("cam", result, 62))
        self.assertTrue(self.capture.good)


if __name__ == "__main__":
    unittest.main()
