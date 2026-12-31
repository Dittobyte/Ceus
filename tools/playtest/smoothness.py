#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Inspect consecutive PNGs. Requires NumPy, SciPy and Pillow.

python tools/playtest/smoothness.py shots --out report --first T
Optional CSV header: frame,phase,cam_x,cam_y,cam_z,player_x,player_y,player_z
Only frame and phase are required. Positions use world units. Steps belong to
the destination frame. For 30 FPS use --first all-T. Without labels the first image is assumed T. Region
coordinates are fractions of the image. Flags are review cues, not diagnoses.
"""
import argparse
import csv
import json
import re
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw
from scipy import fft


def frames(folder, pattern, first, table):
    rows = {}
    if table:
        with open(table, newline="", encoding="utf-8-sig") as stream:
            for row in csv.DictReader(stream):
                rows[int(row["frame"])] = {k.replace("cam_", "camera_"): v for k, v in row.items()}
    files = {}
    for path in Path(folder).glob(pattern):
        nums = re.findall(r"\d+", path.stem)
        if not nums:
            raise ValueError(f"Missing frame number in {path.name}")
        n = int(nums[-1])
        if n in files:
            raise ValueError(f"Duplicate frame number {n}")
        files[n] = path
    if len(files) < 2 or max(files) - min(files) + 1 != len(files):
        raise ValueError("Select at least two consecutive numbered frames with --glob")
    for i, (n, path) in enumerate(sorted(files.items())):
        row = rows[n] if table else {}
        label = re.search(r"_([TI])$", path.stem)
        phase = row.get("phase") or (label[1] if label else first[i % 2])
        if phase not in ("T", "I"):
            raise ValueError(f"Invalid phase for {n}")
        yield n, path, phase, row


def tiles(a, size):
    bottom, right = (-np.array(a.shape[:2])) % size
    if bottom or right:
        a = np.pad(a, [(0, bottom), (0, right)] + [(0, 0)]*(a.ndim-2), mode="edge")
    h, w = np.array(a.shape[:2]) // size
    return a[:h*size, :w*size].reshape(h, size, w, size, *a.shape[2:]).swapaxes(1, 2)


def spectrum(rgb, size):
    gray = rgb @ np.array([.299, .587, .114], np.float32)
    blocks = tiles(gray, size)
    window = np.hanning(size).astype(np.float32)
    centered = blocks - blocks.mean((-1, -2), keepdims=True)
    return fft.rfft2(centered * np.outer(window, window)), blocks.std((-1, -2))


def flow(old, new):
    # Windowed phase correlation per textured block, with parabolic peak fit.
    cross = new[0] * old[0].conj()
    corr = fft.irfft2(cross / np.maximum(abs(cross), 1e-5))
    s = corr.shape[-1]
    peak = corr.reshape(*corr.shape[:2], -1).argmax(-1)
    y, x = divmod(peak, s)
    indices = np.indices(x.shape)
    def sample(dy, dx):
        return corr[indices[0], indices[1], (y+dy) % s, (x+dx) % s]
    top = sample(0, 0)
    def offset(a, b):
        return (b-a) / np.maximum(2*(2*top-a-b), 1e-6)
    dx = (x+s//2) % s - s//2 + offset(sample(0, -1), sample(0, 1))
    dy = (y+s//2) % s - s//2 + offset(sample(-1, 0), sample(1, 0))
    valid = (top > .12) & (np.minimum(old[1], new[1]) > 2)
    return np.stack([dx, dy], -1), valid


def artifacts(a, b, c, size):
    # A-B-A return at the same pixels suppresses one-way changes.
    delta = (a+c)*.5 - b
    change = np.where(abs(a-c) < 8, abs(delta), 0).max(-1)
    # A blended middle frame has both endpoint edges at partial strength.
    blend = (abs(a-c).max(-1) > 30) & (abs(delta).max(-1) < 5)
    def edges(image):
        lum = image.mean(-1)
        return np.stack([tiles(abs(d), size).mean((-1, -2)) for d in np.gradient(lum)], -1)
    ea, eb, ec = map(edges, (a, b, c))
    # Look for transient changes in the balance of horizontal/vertical edges.
    def aspect(e):
        return np.log((e[..., 0]+2)/(e[..., 1]+2))
    stretch = abs(aspect(eb) - .5*(aspect(ea)+aspect(ec)))
    stretch -= .5*abs(aspect(ea)-aspect(ec))
    # Use smaller blocks for local disappearances such as a UI icon.
    small = size//2
    result = {}
    for name, grid, threshold in [
        ("flicker", tiles(change, small).mean((-1, -2)), 18),
        ("ghost", tiles(blend, size).mean((-1, -2)), .09),
        ("stretch", stretch, .42),
    ]:
        y, x = np.unravel_index(grid.argmax(), grid.shape)
        result[name] = dict(score=float(grid[y, x]), suspect=bool(grid[y, x] > threshold),
                            tile=[int(x), int(y)], tile_size=small if name == "flicker" else size)
    return result


def summarize(steps, key):
    values = [s[key] for s in steps if s.get(key) is not None]
    med = {}
    for phase in "TI":
        samples = [s[key] for s in steps if s["phase"] == phase and s.get(key) is not None]
        med[phase] = float(np.median(samples)) if samples else None
    t, i = med.values()
    med["I_over_T"] = i/t if t and i is not None else None
    if values:
        moving = [v for v in values if v > (.35 if key.endswith('_px') else 0)]
        typical = np.median(moving) if moving else 0
        for s in steps:
            if s.get(key) is not None and s[key] > max(3*typical, 2 if key.endswith("_px") else 0):
                s["flags"].append(key + "_jump")
    if t is not None and i is not None and key.endswith('_px'):
        med['step_hold'] = max(t, i) > .5 and min(t, i) < .15*max(t, i)
    return med


def analyze(folder, pattern="*.png", first="TI", table=None, roi=(.38, .48, .5, .88)):
    items = list(frames(folder, pattern, first, table))
    steps, means = [], []
    older = prev = prior_flow = None
    for index, (n, path, phase, row) in enumerate(items):
        with Image.open(path) as image:
            raw = image.convert("RGB")
            if index == 0:
                original = raw.size
                scale = max(1, raw.width/768)
                dims = tuple(round(d/scale) for d in original)
                size = min(48, min(dims)//12*2)
                if size < 8:
                    raise ValueError("Images too small")
            if raw.size != original:
                raise ValueError(f"Resolution changed at {n}")
            rgb = np.asarray(raw.resize(dims, Image.Resampling.BILINEAR), dtype=np.float32)
            pixels = np.asarray(raw)
        spec = spectrum(rgb, size)
        means.append(rgb.mean((0, 1)))
        if prev is not None:
            flags = []
            step = dict(frame=n, phase=phase, drop_i=int(row.get("drop_i", 0)), flags=flags, mae=float(abs(rgb-prev).mean()))
            if np.array_equal(pixels, last_pixels):
                flags.append("repeat")
            elif step["mae"] < .25:
                flags.append("near_repeat")
            vectors, valid = flow(last_spec, spec)
            length = np.linalg.norm(vectors, axis=-1)*scale
            y, x = (np.indices(valid.shape)+.5)*size
            inside = ((x >= roi[0]*dims[0]) & (x < roi[2]*dims[0]) &
                      (y >= roi[1]*dims[1]) & (y < roi[3]*dims[1]))
            for name, region in (("background", ~inside), ("character", inside)):
                mask = region & valid
                step[name+"_tiles"] = int(mask.sum())
                step[name+"_px"] = float(np.mean(length[mask])) if mask.any() else None
                if prior_flow is not None:
                    old, ok = prior_flow
                    dot = (old*vectors).sum(-1)
                    product = np.linalg.norm(old, axis=-1)*length/scale
                    moving = mask & ok & (product > .16)
                    if moving.sum() >= max(1, mask.sum()*.2) and np.mean(dot[moving] < -.7*product[moving]) > .6:
                        flags.append(name+"_reversal")
            prior_flow = vectors, valid
            for name in ("camera", "player", "bone"):
                keys = [name+"_"+d for d in "xyz" if name+"_"+d in row]
                if keys:
                    dist = sum((float(row[k])-float(last_row[k]))**2 for k in keys)**.5
                    step[name] = dist
            if older is not None:
                middle = steps[-1]
                middle["artifacts"] = artifacts(older, prev, rgb, size)
                middle["flags"].extend(k for k, v in middle["artifacts"].items() if v["suspect"])
            steps.append(step)
        older, prev, last_spec, last_pixels, last_row = prev, rgb, spec, pixels, row
    regions = {key: summarize(steps, key) for key in ("background_px", "character_px", "camera", "player", "bone")
               if any(key in s for s in steps)}
    # Second difference cancels a linear fade. Orient all samples T minus I.
    residuals = [(means[j] - .5*(means[j-1]+means[j+1])) *
                 (1 if items[j][2] == "T" else -1) for j in range(1, len(items)-1)]
    alternating = all(a[2] != b[2] for a, b in zip(items, items[1:]))
    color = np.median(residuals, axis=0) if residuals and alternating else np.zeros(3)
    flickers = [s for s in steps if "flicker" in s["flags"]]
    report = dict(first=items[0][0], last=items[-1][0], roi=roi, analysis_scale=scale,
                  movement=regions, rgb_T_minus_I=color.tolist(),
                  brightness_T_minus_I=float(color @ [.299, .587, .114]),
                  alternating_color=bool(len(residuals)>=2 and max(abs(color)) > 2),
                  recurring_flicker=len(flickers)>=max(2, len(residuals)*.5), steps=steps)
    return report


def sheet(report, paths, output):
    def rank(s):
        return (len(s["flags"]), max((v["score"] for v in s.get("artifacts", {}).values()), default=0),
                s["mae"])
    worst = sorted(report["steps"], key=rank, reverse=True)[:4]
    canvas = Image.new("RGB", (3*384, len(worst)*254))
    draw = ImageDraw.Draw(canvas)
    for r, s in enumerate(worst):
        y = r*254
        draw.text((4, y), f'{s["frame"]} {s["phase"]}  ' + ", ".join(s["flags"]))
        for j, n in enumerate(range(s["frame"]-1, s["frame"]+2)):
            if n in paths:
                with Image.open(paths[n]) as im:
                    im.thumbnail((382, 216))
                    canvas.paste(im, (384*j, y+18))
                draw.text((384*j+4, y+235), str(n))
    canvas.save(output, quality=91)


def summary(report):
    lines = [f'Frames {report["first"]}..{report["last"]} (destination phase, median steps)']
    def fmt(v):
        return "-" if v is None else f"{v:.3f}"
    for key, m in report["movement"].items():
        lines.append(f'{key} T {fmt(m["T"])} I {fmt(m["I"])} I/T {fmt(m["I_over_T"])}' +
                     (' (step/hold)' if m.get('step_hold') else ''))
    lines.append(f'Alternating color {report["alternating_color"]}, recurring flicker {report["recurring_flicker"]}')
    flags = sorted({f for s in report["steps"] for f in s["flags"]})
    for flag in flags:
        ids = [str(s["frame"]) for s in report["steps"] if flag in s["flags"]]
        lines.append(f'{flag} ({len(ids)}) ' + ", ".join(ids[:8]) + (" ..." if len(ids)>8 else ""))
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--glob", default="*.png")
    parser.add_argument("--csv", type=Path)
    parser.add_argument("--first", choices=("T", "I", "all-T"), default="T")
    parser.add_argument("--roi", type=float, nargs=4, default=(.38, .48, .5, .88))
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    first = {"T": "TI", "I": "IT", "all-T": "TT"}[args.first]
    params = (args.folder, args.glob, first, args.csv)
    report = analyze(*params, roi=args.roi)
    args.out.mkdir(parents=True, exist_ok=True)
    (args.out/"smoothness.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    sheet(report, {n: path for n, path, *_ in frames(*params)}, args.out/"worst.jpg")
    print(summary(report))


if __name__ == "__main__":
    main()
