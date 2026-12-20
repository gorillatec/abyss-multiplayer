"""Exercise the opt-in video path with generated color frames, without a desktop."""
import importlib.util
import tempfile
import unittest
from pathlib import Path
import arena_video


class Clips(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for role in ("host", "client"):
            (self.root / role / "frames").mkdir(parents=True)

    def test_no_frames_is_unverified(self):
        result = arena_video.collect(self.root, 1000, True)
        self.assertFalse(result["saved"])
        self.assertFalse((self.root / "fight.mp4").exists())

    def test_preserve_unrelated_files(self):
        root = self.root/"host"/"frames"
        for name in ["v_000000.png", "v_notes.png", "frame_000001.png"]:
            (root/name).touch()
        self.assertFalse(arena_video.collect(self.root, 1000, False)["saved"])
        self.assertEqual(sorted(p.name for p in root.iterdir()), ["frame_000001.png", "v_notes.png"])

    @unittest.skipUnless(importlib.util.find_spec("cv2"),"Video encoder is optional")
    def test_dual_feed_keeps_missing_intervals_and_start_alignment(self):
        import cv2
        import numpy as np
        for role, color, times in [("host", (200,0,0), (7,126,375)),
                                   ("client",(0,200,0), (50,154,269))]:
            for stamp in times:
                file = self.root/role/"frames"/f"v_{stamp:06d}.png"
                cv2.imwrite(str(file),np.full((450,800,3),color,dtype=np.uint8))
        result = arena_video.collect(self.root,500,True)
        self.assertTrue(result["saved"])
        self.assertEqual(result["host"]["missed"],1)
        self.assertEqual(result["client"]["frames"],3)
        cap = cv2.VideoCapture(str(self.root/"fight.mp4"))
        try:
            self.assertEqual(int(cap.get(cv2.CAP_PROP_FRAME_COUNT)),4)
            frames = [cap.read()[1] for _ in range(4)]
            self.assertGreater(int(frames[0][220,200,0]),150)
            self.assertGreater(int(frames[0][220,1000,1]),150)
            self.assertLess(int(frames[2][220,200,0]),50)
            self.assertLess(int(frames[3][220,1000,1]),50)
        finally:
            cap.release()
        self.assertFalse(list(self.root.glob("*/frames/v_*.png")))
