#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Estimate shore jitter on the fixed 1080p route in docs/remaster/shots.md."""

import argparse
import csv
import math
from pathlib import Path
import subprocess

import numpy as np
from PIL import Image
from scipy.ndimage import gaussian_filter, map_coordinates

# Image coordinates at the beginning of the pan and midway through the walk.
# The second set avoids the character, splash and rings.
TURN = {
    "foam-left": (202, 890),
    "foam-inner": (313, 951),
    "foam-bend": (584, 873),
    "contact-left": (346, 978),
    "contact-bend": (598, 904),
    "foam-mid": (855, 710),
    "contact-mid": (855, 743),
    "caustic-left": (102, 405),
    "caustic-mid": (645, 530),
    "sand": (582, 976),
    "sand-mid": (860, 814),
    "pier": (1386, 320),
    "pier-edge": (1520, 385),
}
WALK = {
    "foam-left": (275, 905),
    "foam-inner": (442, 862),
    "foam-bend": (575, 842),
    "contact-left": (304, 949),
    "contact-bend": (722, 850),
    "foam-right": (1246, 450),
    "contact-right": (1282, 452),
    "caustic-left": (180, 710),
    "caustic-mid": (740, 512),
    "sand": (582, 976),
    "sand-mid": (800, 936),
    "pier": (1420, 305),
    "pier-edge": (1590, 390),
}

FOCAL = 540 / math.tan(math.radians(25))


def basis(row):
    eye = np.array([float(row["cam_" + k]) for k in "xyz"])
    forward = np.array([float(row["cam_f" + k]) for k in "xyz"])
    right = np.cross(forward, [0.0, 1.0, 0.0])
    right /= np.linalg.norm(right)
    return eye, forward, right, np.cross(right, forward)


def patches(camera, regions):
    eye, forward, right, up = camera
    centers = np.array(list(regions.values()))
    dy, dx = np.mgrid[-14:15, -23:24]
    x = centers[:, 0, None, None] + dx - 960
    y = centers[:, 1, None, None] + dy - 540
    rays = (
        forward[:, None, None, None] * FOCAL
        + right[:, None, None, None] * x
        - up[:, None, None, None] * y
    )
    # Intersect rays with the local water plane. Sand and pier use this same
    # approximation to expose parallax, pose error and compression noise.
    return eye[:, None, None, None] + rays * (59.59 - eye[1]) / rays[1]


def sample(image, camera, points):
    eye, forward, right, up = camera
    vectors = points - eye[:, None, None, None]

    def dot(axis):
        return np.einsum("i,ijkl->jkl", axis, vectors)

    depth = dot(forward)
    x = 960 + FOCAL * dot(right) / depth
    y = 540 - FOCAL * dot(up) / depth
    return map_coordinates(image, (y, x), order=1, output=float, cval=np.nan)


def jitter(sequence, reference):
    # Estimate normal flow on each patch using the principal direction of
    # its structure tensor. Reduce the weight of compression block edges.
    smooth = gaussian_filter(sequence, (0, 0, 1.2, 1.2))
    gy, gx = np.gradient(smooth, axis=(2, 3))
    dt = np.diff(smooth, axis=0)
    gx = (gx[1:] + gx[:-1]) / 2
    gy = (gy[1:] + gy[:-1]) / 2

    def product(a, b):
        return np.mean((a * b)[:, :, 3:-3, 3:-3], axis=(2, 3))

    angle = (
        np.arctan2(
            2 * np.nanmean(product(gx, gy)[reference], axis=0),
            np.nanmean((product(gx, gx) - product(gy, gy))[reference], axis=0),
        )
        / 2
    )
    gradient = (
        gx * np.cos(angle)[None, :, None, None]
        + gy * np.sin(angle)[None, :, None, None]
    )
    energy = product(gradient, gradient)
    velocity = -product(gradient, dt) / np.where(energy > 1e-6, energy, np.nan)
    # Residual displacement from the midpoint of adjacent positions.
    return np.diff(velocity, axis=0) / 2


def analyse(folder, fps):
    mul = fps // 30
    with (folder / "camera.csv").open() as file:
        rows = {int(row["frame"]): row for row in csv.DictReader(file)}
    start = 1100 * mul
    cameras = [basis(rows[n]) for n in range(start, start + 182 * mul)]
    if any(int(rows[n]["drop_i"]) for n in range(start, start + 182 * mul)):
        raise ValueError("Dropped frames invalidate this comparison")
    if (
        np.linalg.norm(cameras[0][0] - [412.772, 65.588, 647.045]) > 0.02
        or np.linalg.norm(cameras[0][1] - [-0.77721, -0.60843, -0.16050]) > 0.002
    ):
        raise ValueError("Initial camera mismatches the reference route")
    turn = patches(cameras[0], TURN)
    walk = patches(cameras[162 * mul], WALK)
    cmd = [
        "ffmpeg",
        "-v",
        "error",
        "-i",
        str(folder / "motion.mp4"),
        "-pix_fmt",
        "gray",
        "-f",
        "rawvideo",
        "-",
    ]
    data = [[], []]
    with subprocess.Popen(cmd, stdout=subprocess.PIPE) as decoder:
        for i, camera in enumerate(cameras):
            image = np.frombuffer(decoder.stdout.read(1920 * 1080), np.uint8).reshape(
                1080, 1920
            )
            for k, points in enumerate((turn, walk)):
                data[k].append(sample(image, camera, points))
        if decoder.stdout.read(1) or decoder.wait():
            raise ValueError("Expected the exact 1080p route clip")
    with (folder / "displacement.csv").open("w", newline="") as file:
        out = csv.writer(file)
        out.writerow(["region", "phase", "valid", "rms", "p95", "maximum"])
        for index, regions in enumerate((TURN, WALK)):
            seq = np.asarray(data[index])
            phases = (
                [("walk", 156, 177)]
                if index
                else [
                    ("still", 0, 8),
                    ("slow", 14, 93),
                    ("settled", 106, 117),
                    ("fast", 124, 138),
                ]
            )
            reference = slice(156 * mul, 177 * mul) if index else slice(120 * mul)
            residual = jitter(seq, reference)
            for title, a, b in phases:
                if title in ("slow", "fast", "walk"):
                    strip = np.vstack(
                        [np.hstack(row) for row in seq[a * mul : a * mul + 16]]
                    )
                    Image.fromarray(np.nan_to_num(strip).astype("uint8")).save(
                        folder / (title + "-patches.png")
                    )
                for k, name in enumerate(regions):
                    t = residual[a * mul : b * mul, k]
                    values = t[np.isfinite(t)]
                    stats = (
                        [
                            np.mean(values**2) ** 0.5,
                            *np.percentile(abs(values), [95, 100]),
                        ]
                        if len(values) >= 4
                        else [np.nan] * 3
                    )
                    out.writerow([name, title, len(values), *np.round(stats, 4)])


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--fps", type=int, choices=(30, 60), required=True)
    args = parser.parse_args()
    analyse(args.folder, args.fps)
