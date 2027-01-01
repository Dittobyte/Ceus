#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Replay console routes and compare captures. See docs/remaster/shots.md."""
import argparse
import csv
import json
import math
from pathlib import Path
import re
import shutil
import subprocess
import sys
import threading
import time
from contextlib import contextmanager
from tempfile import TemporaryDirectory

import numpy as np
from PIL import Image, ImageDraw, ImageOps

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "playtest"))
from game import BridgeError, GameProcess, find_data_dir
from bridge import BridgeCommandError


class CaptureGame(GameProcess):
    def _prepare_run_dir(self):
        path = super()._prepare_run_dir()
        # CEUS_SHOT_AT creates frames only if its parent already exists.
        (path / "build" / "frames").mkdir(parents=True)
        return path


@contextmanager
def session(args):
    slot = args.slots / "game-slot"
    release = args.slots / "game-slot-release"
    if release.exists():
        raise RuntimeError("Release test has priority")
    slot.mkdir()
    owner = slot / "owner.txt"
    try:
        owner.write_text("G-E" if getattr(args, "grass_debug", None) is not None else "E")
        with TemporaryDirectory(dir=args.out) as temp:
            live = Path(temp).resolve() / "input"
            env = {"CEUS_DEV": "1", "CEUS_VK_PROF": "1", "CEUS_INPUT_LIVE": str(live)}
            if getattr(args, "clip", None) or getattr(args, "bursts", False):
                env["CEUS_CAPTURE_WIND"] = "1"
                env["CEUS_SMOOTH60_NO_DROP"] = "1"
            if getattr(args, "embedded", False):
                if args.remaster:
                    raise ValueError("--embedded conflicts with --remaster")
                del env["CEUS_DEV"]
            if getattr(args, "gpu_frames", None):
                env["CEUS_GPUPROF_AT"] = ",".join(map(str, args.gpu_frames))
            if getattr(args, "validation", False):
                env["CEUS_VK_VALIDATION"] = "1"
                env["CEUS_VK_VALIDATION_STOP"] = "1"
                if args.validation_window:
                    env["CEUS_VK_GMEM_WINDOW"] = str(args.validation_window)
            if getattr(args, "full_depth", False):
                env["CEUS_REMASTER_DEPTH"] = "1"
            elif getattr(args, "quarter_depth", False):
                env["CEUS_REMASTER_DEPTH"] = "0"
            fixed = {}
            for name, number in getattr(args, "still", None) or []:
                frame = int(number)
                if not re.fullmatch(r"[a-zA-Z0-9_-]+", name) or frame < 1 or name in fixed:
                    raise ValueError("Use unique still names and positive frame numbers")
                fixed[name] = frame
            requested = set(fixed.values())
            if getattr(args, "clip", None):
                start, count, fps = args.clip
                if start < 1 or count < 2 or count > 600 or fps not in (30, 45, 60):
                    raise ValueError("Use a positive start, 2 to 600 frames and 30, 45 or 60 FPS")
                if any(start <= n < start + count for n in requested) or "first" in fixed:
                    raise ValueError("Keep stills outside the clip and reserve first.png for record")
                requested.update(range(start, start + count))
            if requested:
                env["CEUS_SHOT_AT"] = ",".join(map(str, sorted(requested)))
            if getattr(args, "input", None):
                env["CEUS_INPUT"] = args.input
            if args.trace:
                env["CEUS_COPY_TRACE"] = ",".join(map(str, args.trace))
            if args.skip_fs:
                env["CEUS_SKIP_FSHASH"] = args.skip_fs
            if args.camera:
                env["CEUS_SMOOTH60_CSV"] = str(args.out.resolve() / "camera.csv")
            if args.scene_log:
                env["CEUS_REMASTER_SCENE_LOG"] = "1"
            if args.remaster:
                env["CEUS_REMASTER_DIR"] = str(args.remaster.resolve())
            for key in ("debug", "layers"):
                value = getattr(args, key, None)
                if value is not None:
                    env["CEUS_REMASTER_" + key.upper()] = str(value)
                grass = getattr(args, "grass_" + key, None)
                if grass is not None:
                    env["CEUS_GRASS_" + key.upper()] = str(grass)
            data = find_data_dir(str(args.data.resolve()) if args.data else None)
            game = CaptureGame(level="full", hidden=True, exe=args.exe.resolve(),
                               data_dir=data, save_src=args.save, ini_src=args.ini,
                               min_mem_gib=8, mem_wait_s=0, extra_env=env, scratch_root=temp)
            # Also cover stalled boots and blocked console commands.
            def guard():
                end = time.monotonic() + 290
                while not done.wait(.25):
                    if (release.exists() or time.monotonic() >= end) and game.alive():
                        game.proc.kill()
                        return
            done = threading.Event()
            worker = threading.Thread(target=guard)
            worker.start()
            try:
                if release.exists():
                    raise RuntimeError("Release test has priority")
                bridge = game.start()
                try:
                    yield game, bridge, live
                    for name, frame in fixed.items():
                        src = game.run_dir / "build" / "frames" / f"frame_{frame:05d}.png"
                        with Image.open(src) as image:
                            image.verify()
                        shutil.copyfile(src, args.out / f"{name}.png")
                        (args.out / f"{name}.json").write_text(json.dumps({"frame": frame, "source": "CEUS_SHOT_AT"}))
                finally:
                    save_evidence(game, args)
            finally:
                try:
                    game.stop()
                finally:
                    done.set()
                    worker.join()
    finally:
        owner.unlink(missing_ok=True)
        slot.rmdir()


def save_evidence(game, args):
    lines = game.read_log().splitlines()
    if getattr(args, "gpu_frames", None) or getattr(args, "validation", False):
        details = [row for row in lines if re.search(r"gpuprof|\[vk\].*validat|vuid|device.lost|vkAllocateMemory", row, re.I)]
        (args.out / "gpu.txt").write_text("\n".join(details), encoding="utf-8")
    if args.trace:
        rows = []
        for line in lines:
            hit = re.match(r"\[ct\] (?:===== frame (\d+)|draw fs ([0-9a-f]+))", line)
            if hit:
                rows.append("frame " + hit[1] if hit[1] else hit[2])
        (args.out / "draws.txt").write_text("\n".join(rows))
    evidence = [row for row in lines if "[remaster" in row or
                re.search(r"error|fatal|crash|device.lost|VUID|failed to compile", row, re.I) or
                ("[vk] t=" in row and " fps " in row) or
                ("[shader] first visit" in row and ": pipeline " in row)]
    (args.out / "pipelines.txt").write_text("\n".join(evidence), encoding="utf-8")


def capture(game, live, path, delay, count=1):
    folder = game.run_dir / "build"
    old = set(folder.glob("live_*.png"))
    if old:
        raise RuntimeError(f"Existing live captures in {folder}. Use a clean build output folder.")
    tmp = live.with_suffix(".tmp")
    if not 1 <= count <= 64 or delay < 1:
        raise ValueError("Use a positive delay and 1 to 64 frames")
    tmp.write_text(",".join(f"{delay+i}:SHOT" for i in range(count)))
    tmp.replace(live)
    frames = []
    end = time.monotonic() + 20 + count / 2
    while game.alive() and time.monotonic() < end:
        for shot in folder.glob("live_*.png"):
            try:
                with Image.open(shot) as image:
                    image.load()
                frame = int(shot.stem.split("_")[-1])
                shot.replace(path if count == 1 else path / f"frame_{frame:06d}.png")
                frames.append(frame)
                if len(frames) == count:
                    if max(frames) - min(frames) + 1 != count:
                        raise RuntimeError(f"Nonconsecutive frames in {path}")
                    return min(frames)
            except OSError:
                pass  # PNG is still being written.
        time.sleep(.05)
    raise RuntimeError(f"No capture for {path}")


def record(game, out, clip):
    # Stream PNGs in order. Encoding can start before the final frame arrives.
    start, count, fps = clip
    folder = game.run_dir / "build" / "frames"
    target = out / "motion.mp4"
    cmd = ["ffmpeg", "-loglevel", "error", "-n", "-f", "image2pipe", "-framerate", str(fps),
           "-vcodec", "png", "-i", "-", "-an", "-threads", "3", "-c:v", "libx264",
           "-vf", "scale=out_color_matrix=bt709:out_range=tv,"
                  "setparams=range=limited:color_primaries=bt709:color_trc=bt709:colorspace=bt709",
           "-colorspace", "bt709",
           "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv",
           "-pix_fmt", "yuv420p", "-crf", "16", str(target)]
    with subprocess.Popen(cmd, stdin=subprocess.PIPE) as encoder:
        for frame in range(start, start + count):
            path = folder / f"frame_{frame:05d}.png"
            while game.alive():
                try:
                    data = path.read_bytes()
                    if data.endswith(b"IEND\xaeB`\x82"):
                        break
                except OSError:
                    pass
                time.sleep(.04)
            else:
                raise RuntimeError(f"Missing clip frame {frame}")
            if frame == start:
                (out / "first.png").write_bytes(data)
            encoder.stdin.write(data)
            path.unlink()
        encoder.stdin.close()
        if encoder.wait():
            raise RuntimeError("FFmpeg could not encode the clip")


def stable(bridge):
    last = None
    for _ in range(40):
        point = bridge.call("player.pos")
        pos = [point[k] for k in "xyz"]
        if last and math.dist(pos, last) < .01:
            return
        last = pos
        time.sleep(.3)
    raise RuntimeError("Player still moving")


def run(args):
    if not args.save.is_dir() or not args.ini.is_file() or not args.exe.is_file():
        raise ValueError("Check --exe, --save and --ini")
    args.out.mkdir(parents=True, exist_ok=True)
    args.bursts = getattr(args, "follow", False) or any(
        line.split()[:1] == ["burst"] for line in args.route.read_text(encoding="utf-8-sig").splitlines())
    with session(args) as (game, bridge, live):
        for _ in range(90):
            try:
                print(bridge.call("player.pos"), flush=True)
                break
            except (BridgeError, BridgeCommandError):
                if not game.alive():
                    raise
                bridge.call("pad.press A")
                time.sleep(1)
        else:
            raise RuntimeError("Field did not load")
        time.sleep(2)
        stable(bridge)
        for cmd in ("weather.set 2", "time.set 12 30"):
            try:
                print(cmd, bridge.call(cmd), flush=True)
            except BridgeCommandError as exc:
                print(f"{exc}. Keeping the game value.", flush=True)
        time.sleep(2)
        with args.route.open(encoding="utf-8-sig") as route:
            while game.alive():
                line = route.readline()
                if not line:
                    if args.follow:
                        time.sleep(.2)
                        continue
                    break
                line = line.partition("#")[0].strip()
                if not line:
                    continue
                print(line, flush=True)
                op, *rest = line.split()
                if op == "end":
                    break
                if op == "wait":
                    time.sleep(float(rest[0]))
                elif op in ("shot", "snap", "burst"):
                    name = rest[0]
                    if not re.fullmatch(r"[a-zA-Z0-9_-]+", name):
                        raise ValueError(name)
                    info = {"state": bridge.state(), "seed": "uncontrolled"}
                    if op == "shot":
                        stable(bridge)
                        for cmd in ("player.pos", "time.get", "weather.get"):
                            info[cmd] = bridge.call(cmd)
                    if op == "burst":
                        if not 2 <= int(rest[1]) <= 64:
                            raise ValueError("Use 2 to 64 frames")
                        folder = args.out / name
                        folder.mkdir()
                        info["frame"] = capture(game, live, folder, 4, int(rest[1]))
                    else:
                        info["frame"] = capture(game, live, args.out / (name + ".png"),
                                                int(rest[1]) if len(rest) > 1 else 4)
                    print(info, flush=True)
                    (args.out / (name + ".json")).write_text(json.dumps(info, indent=2))
                elif op == "record":
                    if not getattr(args, "clip", None):
                        raise ValueError("record needs --clip START COUNT FPS")
                    record(game, args.out, args.clip)
                elif op == "perf":
                    offset = game.log_offset()
                    time.sleep(float(rest[0]))
                    for row in game.read_log_since(offset):
                        hit = re.search(r"frame (\d+) ([\d.]+) fps .*gpu/frame game ([\d.]+) window ([\d.]+)", row)
                        if hit:
                            print("frame fps game_ms window_ms", *hit.groups(), flush=True)
                elif op == "area.go":
                    raise ValueError("Use a walking route")
                else:
                    print(bridge.call(line), flush=True)
        if not game.alive():
            raise RuntimeError("Game exited during route")


def check_grass_views(out):
    """Compare the camera and player poses at the actual captured frame."""
    poses = {}
    for label in ("original", "pink", "painted"):
        folder = out / label
        frames = {}
        poses[label] = {}
        for path in folder.glob("*.png"):
            info = json.loads(path.with_suffix(".json").read_text())
            frames[info["frame"]] = path.stem
            poses[label][path.stem] = None
        camera_file = folder / "camera.csv"
        if not camera_file.exists():
            continue
        with camera_file.open(newline="") as stream:
            for row in csv.DictReader(stream):
                name = frames.get(int(row["frame"])) if row.get("frame", "").isdigit() else None
                if not name:
                    continue
                keys = ("player_", "cam_", "cam_f")
                if all(row.get(prefix + axis) for prefix in keys for axis in "xyz"):
                    poses[label][name] = [[float(row[prefix + axis]) for axis in "xyz"] for prefix in keys]
    checks = {}
    for name, original in poses["original"].items():
        checks[name] = {}
        for label in ("pink", "painted"):
            pose = poses[label].get(name)
            if original is None or pose is None:
                print(f"{name} / {label}: no camera sample at the captured frame")
                checks[name][label] = None
                continue
            player, camera, direction = (math.dist(a, b) for a, b in zip(original, pose))
            checks[name][label] = dict(player_m=player, camera_m=camera, direction_delta=direction)
            if max(player, camera) > .01 or direction > .001:
                print(f"{name} / {label}: check framing before comparing the pictures")
    (out / "framing.json").write_text(json.dumps(checks, indent=2))


def grass(args):
    """Replay a fixed route with only the grass setting and debug colour changing."""
    if not shutil.which("ffmpeg"):
        raise RuntimeError("Install ffmpeg with libx264 for the running clip")
    route = args.route.read_text(encoding="utf-8-sig")
    lines = []
    for line in route.splitlines():
        command = line.partition("#")[0].strip()
        if command == "end":
            break
        if command:
            lines.append(command)
    if not any(line.split()[0] in ("shot", "snap") for line in lines):
        raise ValueError("Include a named shot or snap before the end of the route")
    if any(line.split()[0] in ("shot", "snap", "burst") and line.split()[1:2] == ["running"] for line in lines):
        raise ValueError("Reserve burst running for the grass clip")
    for number in ("02", "03", "04", "05"):
        with Image.open(args.look / (number + ".jpg")) as target:
            target.verify()
    ini = args.ini.read_text(encoding="utf-8-sig")
    ini = re.sub(r"(?m)^[ \t]*(?:remaster|remaster_grass|frame_rate)[ \t]*=.*$", "", ini)
    args.out.mkdir(parents=True, exist_ok=False)
    with TemporaryDirectory(dir=args.out) as temp:
        cfg, path = Path(temp) / "ceus.ini", Path(temp) / "route.txt"
        for label, mode in (("original", 0), ("pink", 1), ("painted", 0)):
            cfg.write_text(ini + f"\nremaster = 1\nremaster_grass = {int(label != 'original')}\n"
                           f"frame_rate = {args.fps}\n", encoding="utf-8")
            # The camera CSV is buffered. Give the final still time to reach disk.
            tail = ["pad.stick L 0 1 100", "pad.press LSTICK", "burst running 60"] if label == "painted" else ["wait 1.5"]
            path.write_text("\n".join(lines + tail) + "\n", encoding="utf-8")
            opts = argparse.Namespace(**vars(args))
            opts.camera = True
            opts.out, opts.ini, opts.route, opts.grass_debug = args.out / label, cfg, path, mode
            run(opts)
        check_grass_views(args.out)
        frames = args.out / "painted" / "running"
        start = int(min(frames.glob("frame_*.png")).stem.split("_")[-1])
        subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-framerate", str(args.fps),
                        "-start_number", str(start), "-i", str(frames / "frame_%06d.png"),
                        "-threads", "3", "-c:v", "libx264", "-crf", "16", "-pix_fmt", "yuv420p",
                        "-vf", "scale=out_color_matrix=bt709:out_range=tv", "-colorspace", "bt709",
                        "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv",
                        str(args.out / "running.mp4")], check=True)
        for frame in frames.glob("frame_*.png"):
            frame.unlink()
        frames.rmdir()
    compare(argparse.Namespace(original=args.out / "original", painted=args.out / "painted",
                               pink=args.out / "pink", look=args.look, out=args.out / "comparison"))


def compare(args):
    args.out.mkdir(parents=True, exist_ok=True)
    if not list(args.original.glob("*.png")):
        raise ValueError("No original PNGs")
    results = {}
    for path in sorted(args.original.glob("*.png")):
        pair = [path, args.painted / path.name]
        labels = [args.original.name, args.painted.name]
        if getattr(args, "pink", None):
            ref = "05" if "path" in path.stem else "04" if "shade" in path.stem else "03" if "tall" in path.stem else "02"
            pair += [args.pink / path.name, args.look / (ref + ".jpg")]
            labels += ["pink", "Target"]
        elif args.look:
            ref = "05" if "wild" in path.stem else "03" if "above" in path.stem else "04" if "level" in path.stem else "02"
            pair.append(next(args.look.glob(ref + "*")))
            labels.append("Reference")
        images = [Image.open(p).convert("RGB") for p in pair]
        if images[0].size != images[1].size:
            raise ValueError(f"Resolution mismatch for {path.name}")
        delta = np.abs(np.asarray(images[0], dtype=np.int16) - np.asarray(images[1]))
        stats = dict(mean=float(delta.mean()), maximum=int(delta.max()),
                     changed_pixels=int(delta.any(axis=2).sum()), pixels=int(delta.shape[0]*delta.shape[1]))
        results[path.name] = stats
        print(path.name, stats)
        board = Image.new("RGB", (640*len(images), 390), "#14181e")
        draw = ImageDraw.Draw(board)
        for i, im in enumerate(images):
            board.paste(ImageOps.pad(im, (640, 360)), (640*i, 30))
            draw.text((640*i+10, 8), labels[i] + " / " + path.stem, fill="white")
        board.save(args.out / (path.stem + ".jpg"), quality=94)
    (args.out / "differences.json").write_text(json.dumps(results, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(required=True)
    common = argparse.ArgumentParser(add_help=False)
    for option in ("exe", "ini", "save", "slots", "route", "out", "data", "remaster"):
        common.add_argument("--" + option, type=Path, required=option not in ("data", "remaster"))
    common.add_argument("--debug", type=int, choices=range(7))
    common.add_argument("--layers", type=lambda x: int(x, 0))
    common.add_argument("--scene-log", action="store_true")
    common.add_argument("--trace", type=int, nargs="+")
    common.add_argument("--skip-fs", type=lambda x: f"{int(x, 16):016x}")
    common.add_argument("--camera", action="store_true")
    common.add_argument("--grass-layers", type=lambda x: int(x, 0))
    play = sub.add_parser("run", parents=[common])
    play.add_argument("--follow", action="store_true")
    play.add_argument("--grass-debug", type=int, choices=range(7))
    play.add_argument("--gpu-frames", type=int, nargs="+")
    play.add_argument("--validation", action="store_true")
    play.add_argument("--validation-window", type=int)
    depth = play.add_mutually_exclusive_group()
    depth.add_argument("--full-depth", action="store_true")
    depth.add_argument("--quarter-depth", action="store_true")
    play.add_argument("--clip", type=int, nargs=3, metavar=("START", "COUNT", "FPS"))
    play.add_argument("--still", nargs=2, action="append", metavar=("NAME", "FRAME"))
    play.add_argument("--embedded", action="store_true", help="Use the executable's embedded shaders without CEUS_DEV")
    play.add_argument("--input")
    play.set_defaults(func=run)
    meadow = sub.add_parser("grass", parents=[common])
    meadow.add_argument("--look", type=Path, required=True)
    meadow.add_argument("--fps", type=int, choices=(30, 45, 60), default=30)
    meadow.set_defaults(func=grass, follow=False)
    diff = sub.add_parser("compare")
    diff.add_argument("original", type=Path)
    diff.add_argument("painted", type=Path)
    diff.add_argument("--look", type=Path)
    diff.add_argument("--out", required=True, type=Path)
    diff.set_defaults(func=compare)
    options = parser.parse_args()
    options.func(options)
