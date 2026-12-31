# SPDX-License-Identifier: GPL-3.0-or-later
"""Generated images only. Run with unittest discovery."""
from pathlib import Path
import sys
import tempfile
import unittest

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from smoothness import analyze, sheet


class SmoothnessTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.texture = np.random.default_rng(42).integers(30, 210, (144, 240), dtype=np.uint8)

    def sequence(self, offsets, edit=None, **kwargs):
        for n, x in enumerate(offsets):
            frame = np.roll(self.texture, x, axis=1)
            if edit:
                edit(n, frame)
            Image.fromarray(frame).save(self.folder/f"frame_{n}.png")
        return analyze(self.folder, **kwargs)

    def test_smooth(self):
        report = self.sequence(range(0, 18, 2))
        for m in report["movement"].values():
            self.assertAlmostEqual(m["I_over_T"], 1, delta=.05)
            self.assertAlmostEqual(m["I"], 2, delta=.1)
        self.assertFalse(report["recurring_flicker"])
        self.assertFalse(any(s["flags"] for s in report["steps"]))

    def test_step_hold(self):
        report = self.sequence([0, 0, 4, 4, 8, 8, 12, 12])
        self.assertLess(report["movement"]["background_px"]["I_over_T"], .01)
        self.assertEqual([s["frame"] for s in report["steps"] if "repeat" in s["flags"]], [1, 3, 5, 7])

    def test_repeat(self):
        report = self.sequence([0, 2, 4, 4, 6, 8])
        self.assertEqual([s["frame"] for s in report["steps"] if "repeat" in s["flags"]], [3])

    def test_jump_and_reverse(self):
        report = self.sequence([0, 2, 4, 6, 16, 18, 16])
        self.assertIn("background_px_jump", report["steps"][3]["flags"])
        self.assertIn("background_reversal", report["steps"][5]["flags"])

    def test_flicker(self):
        def hide(n, frame):
            if n % 2:
                frame[:40, :45] = 0
        report = self.sequence([0]*8, hide)
        self.assertTrue(report["recurring_flicker"])
        self.assertTrue(report["alternating_color"])
        hit = report["steps"][1]["artifacts"]["flicker"]
        x, y = hit["tile"]
        self.assertLess(x*hit["tile_size"], 45)
        self.assertLess(y*hit["tile_size"], 40)

    def test_stretch(self):
        def distort(n, frame):
            if n == 2:
                frame[:] = frame[:, :1]
        report = self.sequence([0]*5, distort)
        self.assertIn("stretch", report["steps"][1]["flags"])

    def test_blend(self):
        def blend(n, frame):
            if n == 1:
                frame[:] = (self.texture.astype(float) + np.roll(self.texture, 6, axis=1))/2
        report = self.sequence([0, 3, 6], blend)
        self.assertIn("ghost", report["steps"][0]["flags"])

    def test_csv_and_sheet(self):
        table = self.folder/"poses.csv"
        table.write_text("frame,phase,cam_x,player_y\n0,I,0,0\n1,T,2,4\n2,I,3,6\n")
        report = self.sequence([0, 2, 3], table=table)
        self.assertEqual(report["movement"]["camera"]["I_over_T"], .5)
        self.assertEqual(report["movement"]["player"]["T"], 4)
        output = self.folder/"worst.jpg"
        sheet(report, {n: self.folder/f"frame_{n}.png" for n in range(3)}, output)
        with Image.open(output) as image:
            image.verify()


if __name__ == "__main__":
    unittest.main()
