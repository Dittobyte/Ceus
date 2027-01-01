# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline checks for the live screenshot queue, comparison math and movie encoder."""
import json
from importlib.util import find_spec
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from PIL import Image

import shots


class Shots(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.frames = self.root / "build" / "frames"
        self.frames.mkdir(parents=True)
        self.game = SimpleNamespace(run_dir=self.root, alive=lambda: True)

    def test_release_priority(self):
        (self.root / "game-slot-release").mkdir()
        with self.assertRaisesRegex(RuntimeError, "priority"):
            with shots.session(SimpleNamespace(slots=self.root)):
                self.fail("Session started while release was active")
        self.assertFalse((self.root / "game-slot").exists())

    def test_capture_order(self):
        live = self.root / "input"
        outputs = self.root / "motion"
        outputs.mkdir()

        def render():
            self.assertEqual(live.read_text(), "4:SHOT,5:SHOT,6:SHOT")
            for number in (6, 4, 5):
                Image.new("RGB", (4, 4), (number, 0, 0)).save(self.frames.parent / f"live_{number}.png")
            return True

        self.game.alive = render
        first = shots.capture(self.game, live, outputs, 4, 3)
        self.assertEqual(first, 4)
        for number in range(4, 7):
            with Image.open(outputs / f"frame_{number:06d}.png") as result:
                self.assertEqual(result.getpixel((0, 0)), (number, 0, 0))

    def test_fixed_stills(self):
        for still in [[("bank", "12")], [("first", "5")], [("../escape", "5")]]:
            args = SimpleNamespace(slots=self.root, out=self.root, still=still, clip=(12, 3, 30))
            with self.assertRaises(ValueError):
                with shots.session(args):
                    self.fail("Conflicting or invalid still accepted")
            self.assertFalse((self.root / "game-slot").exists())

    def test_clip_fps_validation(self):
        args = SimpleNamespace(slots=self.root, out=self.root, still=None, clip=(12, 3, 50))
        with self.assertRaisesRegex(ValueError, "30, 45 or 60 FPS"):
            with shots.session(args):
                self.fail("Unsupported FPS accepted")
        self.assertFalse((self.root / "game-slot").exists())

    def test_embedded_excludes_developer_folder(self):
        args = SimpleNamespace(slots=self.root, out=self.root, embedded=True, remaster=self.root)
        with self.assertRaisesRegex(ValueError, "conflicts"):
            with shots.session(args):
                self.fail("Developer folder accepted for embedded test")

    @unittest.skipUnless(find_spec("scipy"), "motion analysis requires SciPy")
    def test_motion_midpoint(self):
        import numpy as np
        from water_motion import jitter

        # Constant translation should cancel. One displaced frame should
        # leave a measurable subpixel error even if brightness stays fixed.
        x = np.broadcast_to(np.arange(47, dtype=float), (9, 1, 29, 47))
        shift = np.arange(9, dtype=float) * 0.2
        shift[4] += 0.35
        residual = jitter(x - shift[:, None, None, None], slice(None))
        self.assertAlmostEqual(abs(residual[3, 0]), 0.35, delta=0.005)
        self.assertAlmostEqual(residual[0, 0], 0, delta=0.005)

    def test_delta(self):
        a, b = self.root / "a", self.root / "b"
        a.mkdir()
        b.mkdir()
        Image.new("RGBA", (2, 2), (200, 3, 40, 0)).save(a / "pond-above.png")
        im = Image.new("RGB", (2, 2), (200, 3, 40))
        im.putpixel((0, 1), (188, 3, 40))
        im.save(b / "pond-above.png")
        im.save(self.root / "03-example.png")
        out = self.root / "comparison"
        with patch("builtins.print"):
            shots.compare(SimpleNamespace(original=a, painted=b, look=self.root, out=out))
        stats = json.loads((out / "differences.json").read_text())["pond-above.png"]
        self.assertEqual(stats, dict(mean=1, maximum=12, pixels=4, changed_pixels=1))
        with Image.open(out / "pond-above.jpg") as board:
            self.assertEqual(board.width, 1920)

    @unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"), "requires FFmpeg")
    def test_clip(self):
        for fps in (30, 45, 60):
            out = self.root / f"clip_{fps}"
            out.mkdir()
            for n in range(12, 15):
                Image.new("RGB", (64, 36), (90, 170, n)).save(self.frames / f"frame_{n:05d}.png")
            shots.record(self.game, out, (12, 3, fps))
            stream = json.loads(subprocess.check_output([
                "ffprobe", "-v", "error", "-show_streams", "-of", "json",
                str(out / "motion.mp4")]))["streams"][0]
            self.assertEqual(stream["nb_frames"], "3")
            self.assertEqual(stream["avg_frame_rate"], f"{fps}/1")
            self.assertEqual(stream["color_range"], "tv")
            for key in ("color_space", "color_transfer", "color_primaries"):
                self.assertEqual(stream[key], "bt709")
            with Image.open(out / "first.png") as frame:
                self.assertEqual(frame.getpixel((0, 0)), (90, 170, 12))
            self.assertFalse(list(self.frames.glob("*.png")))


if __name__ == "__main__":
    unittest.main()
