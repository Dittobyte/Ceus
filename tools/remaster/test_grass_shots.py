# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the grass capture workflow without installed game data or a GPU."""
import argparse
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

from PIL import Image

import shots


class FakeCapture(shots.CaptureGame):
    """Use the playtest bridge fixture and provide its missing rendering commands."""

    def __init__(self, **kwargs):
        kwargs.update(fake=True, min_mem_gib=.05)
        super().__init__(**kwargs)

    def start(self):
        bridge = super().start()
        call = bridge.call
        commands = {"time.set 12 30": "world.time 12.5", "time.get": "world.time",
                    "weather.set 2": "world.weather 2", "weather.get": "world.weather"}

        def dispatch(command, **kwargs):
            if command.startswith("pad."):
                return {"ticks": 1}
            return call(commands.get(command, command), **kwargs)

        bridge.call = dispatch
        return bridge


class GrassShots(unittest.TestCase):
    def test_camera_mismatch_and_missing_row(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            header = "frame,cam_x,cam_y,cam_z,cam_fx,cam_fy,cam_fz,player_x,player_y,player_z\n"
            for label, frame, x in (("original", 22, 1), ("painted", 22, 3), ("pink", 23, 1)):
                folder = root / label
                folder.mkdir()
                Image.new("RGB", (2, 2)).save(folder / "tall.png")
                (folder / "tall.json").write_text(json.dumps({"frame": 22}))
                (folder / "camera.csv").write_text(header + f"{frame},{x},0,0,1,0,0,2,0,0\n")
            shots.check_grass_views(root)
            report = json.loads((root / "framing.json").read_text())["tall"]
            self.assertIsNone(report["pink"])
            self.assertEqual(report["painted"], {"player_m": 0, "camera_m": 2, "direction_delta": 0})

    def test_replay(self):
        seen = []

        def capture(game, live, path, delay, count=1):
            if count == 1:
                ini = (game.run_dir / "ceus.ini").read_text()
                self.assertEqual(ini.count("remaster_grass ="), 1)
                self.assertIn("remaster = 1", ini)
                self.assertIn("remaster_water = 0", ini)
                self.assertIn("frame_rate = 60", ini)
                self.assertIn("remaster_grass_height = 200", ini)
                self.assertIn("remaster_grass_wind = 0", ini)
                self.assertEqual(game.extra_env.get("CEUS_CAPTURE_WIND"), "1" if len(seen) == 2 else None)
                seen.append(("remaster_grass = 1" in ini, game.extra_env["CEUS_GRASS_DEBUG"]))
                csv = Path(game.extra_env["CEUS_SMOOTH60_CSV"])
                csv.write_text("frame,cam_x,cam_y,cam_z,cam_fx,cam_fy,cam_fz,player_x,player_y,player_z\n"
                               "100,0,1,0,0,0,1,0,0,3\n")
            for i in range(count):
                target = path if count == 1 else path / f"frame_{100+i:06d}.png"
                Image.new("RGB", (64, 36), (len(seen), 0, i)).save(target)
            return 100

        with TemporaryDirectory() as temp:
            root = Path(temp)
            args = argparse.Namespace(exe=Path(sys.executable), ini=root / "test.ini", slots=root,
                                      save=root / "save", route=root / "route.txt", out=root / "out",
                                      look=root, data=None, remaster=None, follow=False, trace=None,
                                      skip_fs=None, scene_log=False, fps=60)
            args.save.mkdir()
            args.ini.write_text("remaster = 0\nremaster_grass = 0\nremaster_water = 0\nframe_rate = 30\n"
                                "remaster_grass_height = 200\nremaster_grass_wind = 0\n")
            initial = args.ini.read_bytes()
            args.route.write_text("shot path\nend # stop here\ninvalid\n")
            for n in range(2, 6):
                Image.new("RGB", (64, 36), (0, n, 0)).save(root / f"{n:02d}.jpg")
            with patch.object(shots, "CaptureGame", FakeCapture), patch.object(shots, "capture", capture):
                shots.grass(args)
            self.assertEqual(seen, [(False, "0"), (True, "1"), (True, "0")])
            self.assertEqual(args.ini.read_bytes(), initial)
            self.assertFalse((root / "game-slot").exists())
            self.assertFalse((args.out / "painted/running").exists())
            self.assertGreater((args.out / "running.mp4").stat().st_size, 0)
            self.assertTrue((args.out / "comparison/path.jpg").exists())
            diffs = json.loads((args.out / "comparison/differences.json").read_text())
            self.assertEqual(diffs["path.png"]["changed_pixels"], 64 * 36)
            frames = json.loads((args.out / "framing.json").read_text())
            self.assertEqual(frames["path"]["painted"]["camera_m"], 0)


if __name__ == "__main__":
    unittest.main()
