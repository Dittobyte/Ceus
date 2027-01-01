#!/usr/bin/env python3
"""Procedural stylized ground texture array generator for Ceus (.cgt format).

Preserves existing layers 0-5 byte-for-byte from the existing .cgt files
(so existing cliffs layers 0 & 4 and Coastlands sand layer 3 stay unchanged)
and appends 100% original procedural stylized layers:
  - Layer 6: Packed Snow & Wind-Sculpted Drifts (snow)
  - Layer 7: Glacial Ice & Frosted Fractures (ice)
  - Layer 8: Fallen Leaf Litter & Forest Floor (leaves)

Output files (2048x2048, 9 layers, 12 mip levels, 120.0 MiB total VRAM):
  - albedo_height.cgt  (BC7_SRGB,  format 0: sRGB RGB albedo + linear A height)
  - normal.cgt         (BC5_UNORM, format 1: OpenGL +Y up tangent XY normal)
  - roughness.cgt      (BC4_UNORM, format 2: linear roughness)
"""

import argparse
import math
import os
import struct
import time
from pathlib import Path

import numpy as np
from PIL import Image

CGT_MAGIC = b"CGT1"
FMT_BC7_SRGB = 0
FMT_BC5_UNORM = 1
FMT_BC4_UNORM = 2

BLOCK_BYTES = {
    FMT_BC7_SRGB: 16,
    FMT_BC5_UNORM: 16,
    FMT_BC4_UNORM: 8,
}

# BC7 Mode 6 interpolation weights for 4-bit indices (0..15)
BC7_WEIGHTS4 = np.array(
    [0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64],
    dtype=np.float32,
)


def expected_layer_bytes(width: int, height: int, levels: int, bpb: int) -> int:
    total = 0
    for lv in range(levels):
        lw = max(1, width >> lv)
        lh = max(1, height >> lv)
        total += ((lw + 3) // 4) * ((lh + 3) // 4) * bpb
    return total


def read_cgt_layers(path: Path, expect_fmt: int, keep_layers: int):
    """Read header and raw bytes of the first `keep_layers` from an existing .cgt."""
    data = path.read_bytes()
    if len(data) < 24:
        raise ValueError(f"{path}: file too small")
    magic, fmt, width, height, layers, levels = struct.unpack("<4s5I", data[:24])
    if magic != CGT_MAGIC or fmt != expect_fmt:
        raise ValueError(f"{path}: unexpected header {magic!r} fmt={fmt}")
    if layers < keep_layers:
        raise ValueError(f"{path}: has {layers} layers, need at least {keep_layers}")
    per_layer = expected_layer_bytes(width, height, levels, BLOCK_BYTES[fmt])
    if len(data) != 24 + per_layer * layers:
        raise ValueError(f"{path}: size mismatch ({len(data)} vs {24 + per_layer * layers})")
    raw = data[24 : 24 + per_layer * keep_layers]
    return (width, height, levels), raw


def write_cgt(path: Path, fmt: int, width: int, height: int, layers: int, levels: int, payload: bytes):
    hdr = struct.pack("<4s5I", CGT_MAGIC, fmt, width, height, layers, levels)
    per_layer = expected_layer_bytes(width, height, levels, BLOCK_BYTES[fmt])
    if len(payload) != per_layer * layers:
        raise ValueError(f"{path}: payload mismatch {len(payload)} != {per_layer * layers}")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(hdr + payload)


# ---------------------------------------------------------------------------
# Periodic procedural noise primitives (100% tileable on [0, 1)^2)
# ---------------------------------------------------------------------------

def _fade(t: np.ndarray) -> np.ndarray:
    return t * t * t * (t * (t * 6.0 - 15.0) + 10.0)


def periodic_value_noise(size: int, freq: int, rng: np.random.Generator) -> np.ndarray:
    """Seamless tileable 2D value noise on a size x size grid with integer period `freq`."""
    grid = rng.random((freq, freq), dtype=np.float32)
    coords = np.linspace(0.0, float(freq), size, endpoint=False, dtype=np.float32)
    x0 = np.floor(coords).astype(np.int32) % freq
    x1 = (x0 + 1) % freq
    fx = _fade(coords - np.floor(coords))
    y0 = x0[:, None]
    y1 = x1[:, None]
    fy = fx[:, None]
    x0 = x0[None, :]
    x1 = x1[None, :]
    fx = fx[None, :]

    c00 = grid[y0, x0]
    c10 = grid[y0, x1]
    c01 = grid[y1, x0]
    c11 = grid[y1, x1]
    return (c00 * (1.0 - fx) + c10 * fx) * (1.0 - fy) + (c01 * (1.0 - fx) + c11 * fx) * fy


def periodic_fbm(size: int, base_freq: int, octaves: int, persistence: float, rng: np.random.Generator) -> np.ndarray:
    acc = np.zeros((size, size), dtype=np.float32)
    amp = 1.0
    norm = 0.0
    freq = base_freq
    for _ in range(octaves):
        acc += amp * periodic_value_noise(size, freq, rng)
        norm += amp
        amp *= persistence
        freq *= 2
    return acc / norm


def periodic_shift(img: np.ndarray, dx_px: np.ndarray, dy_px: np.ndarray) -> np.ndarray:
    """Bilinearly sample a tileable 2D array with per-pixel offsets."""
    h, w = img.shape
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    sx = (xx + dx_px) % w
    sy = (yy + dy_px) % h
    x0 = np.floor(sx).astype(np.int32) % w
    y0 = np.floor(sy).astype(np.int32) % h
    x1 = (x0 + 1) % w
    y1 = (y0 + 1) % h
    fx = sx - np.floor(sx)
    fy = sy - np.floor(sy)
    return (
        img[y0, x0] * (1.0 - fx) * (1.0 - fy)
        + img[y0, x1] * fx * (1.0 - fy)
        + img[y1, x0] * (1.0 - fx) * fy
        + img[y1, x1] * fx * fy
    )


def periodic_worley(size: int, cells: int, rng: np.random.Generator):
    """Seamless tileable 2D Worley (Voronoi) F1, F2-F1 edge distance, and cell ID."""
    px = rng.random((cells, cells), dtype=np.float32)
    py = rng.random((cells, cells), dtype=np.float32)
    cell_val = rng.random((cells, cells), dtype=np.float32)

    coords = np.linspace(0.0, float(cells), size, endpoint=False, dtype=np.float32)
    gx = coords[None, :]
    gy = coords[:, None]
    ix = np.floor(gx).astype(np.int32)
    iy = np.floor(gy).astype(np.int32)

    f1 = np.full((size, size), 1e6, dtype=np.float32)
    f2 = np.full((size, size), 1e6, dtype=np.float32)
    cid = np.zeros((size, size), dtype=np.float32)

    for oy in (-1, 0, 1):
        ny = (iy + oy) % cells
        for ox in (-1, 0, 1):
            nx = (ix + ox) % cells
            fx = (ix + ox) + px[ny, nx] - gx
            fy = (iy + oy) + py[ny, nx] - gy
            d2 = fx * fx + fy * fy
            better1 = d2 < f1
            better2 = (~better1) & (d2 < f2)
            f2 = np.where(better1, f1, np.where(better2, d2, f2))
            f1 = np.where(better1, d2, f1)
            cid = np.where(better1, cell_val[ny, nx], cid)

    f1 = np.sqrt(f1)
    f2 = np.sqrt(f2)
    return f1, f2 - f1, cid


def height_to_normal(height: np.ndarray, strength: float) -> np.ndarray:
    """Convert periodic heightfield [0,1] to OpenGL (+X right, +Y up) tangent normal RG in [0,1]."""
    # Sobel-like periodic derivative; row index increases downward (-Y in OpenGL UV).
    h_l = np.roll(height, 1, axis=1)
    h_r = np.roll(height, -1, axis=1)
    h_u = np.roll(height, 1, axis=0)
    h_d = np.roll(height, -1, axis=0)

    dx = (h_r - h_l) * 0.5 * strength
    # In OpenGL +Y up, moving down a row (h_d - h_u) is -Y, so dH/dY = -(h_d - h_u) * 0.5.
    dy = (h_u - h_d) * 0.5 * strength

    nx = -dx
    ny = -dy
    nz = np.ones_like(height)
    inv_len = 1.0 / np.sqrt(nx * nx + ny * ny + nz * nz)
    nx *= inv_len
    ny *= inv_len

    out = np.empty((height.shape[0], height.shape[1], 2), dtype=np.float32)
    out[..., 0] = np.clip(nx * 0.5 + 0.5, 0.0, 1.0)
    out[..., 1] = np.clip(ny * 0.5 + 0.5, 0.0, 1.0)
    return out


# ---------------------------------------------------------------------------
# Procedural Layer Generators (returning float32 arrays in [0, 1])
#   albedo_srgb: (H, W, 3)
#   height:      (H, W)
#   normal_rg:   (H, W, 2)
#   roughness:   (H, W)
# ---------------------------------------------------------------------------

def gen_layer_snow(size: int, seed: int = 601):
    """Layer 6: Stylized packed snow & wind-sculpted drifts."""
    rng = np.random.default_rng(seed)

    # Large wind-carved sastrugi / drift waves (periodic, diagonal wind direction)
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32) / float(size)
    warp_x = (periodic_fbm(size, 4, 4, 0.55, rng) - 0.5) * 0.10
    warp_y = (periodic_fbm(size, 4, 4, 0.55, rng) - 0.5) * 0.10

    # Periodic wave phase along diagonal (2*u + v) and (u - v)
    phase1 = 2.0 * math.pi * (3.0 * (xx + warp_x) + 1.0 * (yy + warp_y))
    phase2 = 2.0 * math.pi * (5.0 * (xx - warp_x * 0.8) + 2.0 * (yy + warp_y * 0.7))
    drifts = 0.55 * (0.5 + 0.5 * np.sin(phase1)) + 0.30 * (0.5 + 0.5 * np.sin(phase2 + 1.1))
    # Sharpen wind crests slightly for painterly snowdrift look
    drifts = np.power(np.clip(drifts, 0.0, 1.0), 1.18)

    macro = periodic_fbm(size, 6, 4, 0.55, rng)
    med = periodic_fbm(size, 24, 3, 0.5, rng)
    grain = periodic_fbm(size, 128, 3, 0.5, rng)
    sparkle = periodic_value_noise(size, 256, rng)

    height = np.clip(0.56 * drifts + 0.28 * macro + 0.11 * med + 0.05 * grain, 0.0, 1.0)
    # Normalize height into [0.18, 0.94] so snow sits cleanly in height blends
    height = 0.18 + 0.76 * (height - height.min()) / max(1e-5, float(height.max() - height.min()))

    # Stylized snow palette: cool pale blue-white in troughs, clean warm-white on crests
    # Kept around 0.78-0.93 sRGB so noon sunlight does not clip into flat white.
    t_crest = np.clip((height - 0.22) / 0.70, 0.0, 1.0)
    t_var = np.clip(0.65 * t_crest + 0.25 * macro + 0.10 * grain, 0.0, 1.0)
    trough_col = np.array([0.74, 0.80, 0.88], dtype=np.float32)
    crest_col = np.array([0.92, 0.94, 0.97], dtype=np.float32)
    albedo = trough_col[None, None, :] * (1.0 - t_var[..., None]) + crest_col[None, None, :] * t_var[..., None]
    # Subtle micro-sparkle lift
    glint = np.clip((sparkle - 0.86) * 4.0, 0.0, 1.0) * 0.04
    albedo = np.clip(albedo + glint[..., None], 0.0, 1.0)

    normal_rg = height_to_normal(height, strength=9.5)
    # Roughness: powdery troughs (0.93), slightly wind-glazed crests (0.78), subtle sparkle dips
    rough = np.clip(0.93 - 0.14 * t_crest + (grain - 0.5) * 0.06 - glint * 2.5, 0.70, 0.97)
    return albedo, height, normal_rg, rough


def gen_layer_ice(size: int, seed: int = 701):
    """Layer 7: Stylized glacial ice with crystalline facets and frosted cracks."""
    rng = np.random.default_rng(seed)

    # Multi-scale Voronoi cracks (large glacial plates + medium fracture web)
    f1_a, edge_a, cid_a = periodic_worley(size, 6, rng)
    f1_b, edge_b, cid_b = periodic_worley(size, 14, rng)

    # Warp the fracture fields slightly so cracks look natural, not rigid polygons
    wx = (periodic_fbm(size, 8, 3, 0.55, rng) - 0.5) * (size * 0.022)
    wy = (periodic_fbm(size, 8, 3, 0.55, rng) - 0.5) * (size * 0.022)
    edge_a = periodic_shift(edge_a, wx, wy)
    cid_a = periodic_shift(cid_a, wx, wy)
    edge_b = periodic_shift(edge_b, wx * 0.6, wy * 0.6)
    cid_b = periodic_shift(cid_b, wx * 0.6, wy * 0.6)

    crack_major = 1.0 - np.clip(edge_a / 0.085, 0.0, 1.0)
    crack_minor = 1.0 - np.clip(edge_b / 0.055, 0.0, 1.0)
    cracks = np.maximum(crack_major, crack_minor * 0.65)
    frost_rim = np.clip((1.0 - np.clip(edge_a / 0.19, 0.0, 1.0)) - crack_major * 0.7, 0.0, 1.0)

    ripple = periodic_fbm(size, 12, 4, 0.55, rng)
    fine = periodic_fbm(size, 64, 3, 0.5, rng)

    # Faceted heights: smooth tilted crystal plates cut by recessed cracks
    plate_h = 0.66 + 0.16 * (cid_a - 0.5) + 0.08 * (cid_b - 0.5) + 0.10 * (ripple - 0.5)
    height = np.clip(plate_h - 0.48 * cracks + 0.05 * frost_rim + 0.03 * (fine - 0.5), 0.06, 0.96)

    # Glacial cyan-blue palette with deep teal crevices and frosty white crack rims
    deep_col = np.array([0.36, 0.58, 0.74], dtype=np.float32)
    mid_col = np.array([0.62, 0.81, 0.92], dtype=np.float32)
    frost_col = np.array([0.86, 0.94, 0.98], dtype=np.float32)

    facet_t = np.clip(0.50 + 0.35 * (cid_a - 0.5) + 0.25 * (ripple - 0.5), 0.0, 1.0)
    albedo = deep_col[None, None, :] * (1.0 - facet_t[..., None]) + mid_col[None, None, :] * facet_t[..., None]
    # Darken deep crack centers, brighten frosty beveled rims
    albedo = albedo * (1.0 - 0.35 * cracks[..., None]) + frost_col[None, None, :] * (0.48 * frost_rim[..., None])
    albedo = np.clip(albedo + (fine[..., None] - 0.5) * 0.04, 0.0, 1.0)

    normal_rg = height_to_normal(height, strength=18.0)
    # Glossy ice plates (0.18-0.28) with rougher frosted cracks (0.58-0.74)
    rough = np.clip(0.20 + 0.07 * ripple + 0.44 * cracks + 0.26 * frost_rim + 0.04 * (fine - 0.5), 0.16, 0.82)
    return albedo, height, normal_rg, rough


def gen_layer_leaves(size: int, seed: int = 801):
    """Layer 8: Stylized fallen leaf litter & woodland humus floor."""
    rng = np.random.default_rng(seed)

    # Rich dark forest humus base
    soil_macro = periodic_fbm(size, 6, 4, 0.55, rng)
    soil_med = periodic_fbm(size, 24, 3, 0.5, rng)
    soil_fine = periodic_fbm(size, 96, 3, 0.5, rng)

    height = 0.16 + 0.18 * soil_macro + 0.08 * soil_med + 0.04 * soil_fine
    soil_dark = np.array([0.22, 0.17, 0.12], dtype=np.float32)
    soil_warm = np.array([0.34, 0.26, 0.18], dtype=np.float32)
    albedo = soil_dark[None, None, :] * (1.0 - soil_macro[..., None]) + soil_warm[None, None, :] * soil_macro[..., None]
    albedo = np.clip(albedo + (soil_fine[..., None] - 0.5) * 0.05, 0.0, 1.0)
    rough = np.clip(0.84 + 0.08 * (soil_med - 0.5) + 0.04 * (soil_fine - 0.5), 0.72, 0.96)

    # Painterly fallen leaf palette (warm amber, russet, golden ochre, dried olive, dark umber)
    palette = np.array(
        [
            [0.54, 0.34, 0.16],  # russet brown
            [0.64, 0.43, 0.18],  # warm golden amber
            [0.46, 0.31, 0.17],  # deep oak brown
            [0.58, 0.47, 0.20],  # dried ochre
            [0.39, 0.38, 0.18],  # mossy olive leaf
            [0.67, 0.37, 0.17],  # autumn copper
        ],
        dtype=np.float32,
    )

    # Stamp ~1400 seamless-wrapping painterly pointed leaves in layers from bottom to top
    n_leaves = 1400
    scale_factor = size / 2048.0
    for i in range(n_leaves):
        cx = int(rng.integers(0, size))
        cy = int(rng.integers(0, size))
        length = float(rng.uniform(34.0, 74.0) * scale_factor)
        width = length * float(rng.uniform(0.36, 0.56))
        angle = float(rng.uniform(0.0, 2.0 * math.pi))
        rad = int(math.ceil(length * 0.65)) + 2

        yy, xx = np.mgrid[-rad : rad + 1, -rad : rad + 1].astype(np.float32)
        ca = math.cos(angle)
        sa = math.sin(angle)
        # Local leaf coordinates: u along length [-1, 1], v across width [-1, 1]
        u = (xx * ca + yy * sa) / (length * 0.5)
        v = (-xx * sa + yy * ca) / (width * 0.5)

        # Pointed oval leaf silhouette with slight natural curve
        v_curved = v - 0.14 * (u * u - 0.4)
        half_w = np.clip(1.0 - u * u, 0.0, 1.0) ** 0.72
        dist_edge = np.abs(v_curved) / np.maximum(half_w, 1e-4)
        inside = (np.abs(u) < 0.99) & (dist_edge < 1.0)
        if not np.any(inside):
            continue

        # Soft edge alpha and gentle dome + central rib relief
        mask = np.clip((1.0 - dist_edge) * 5.0, 0.0, 1.0) * np.clip((1.0 - np.abs(u)) * 6.0, 0.0, 1.0)
        dome = np.sqrt(np.clip(1.0 - dist_edge * dist_edge, 0.0, 1.0)) * (1.0 - 0.35 * u * u)
        vein = np.exp(-((v_curved * 7.5) ** 2)) * 0.14
        leaf_layer_h = 0.34 + 0.52 * (i / float(n_leaves)) + 0.09 * dome + 0.03 * vein

        base_col = palette[int(rng.integers(0, len(palette)))] * float(rng.uniform(0.84, 1.16))
        # Subtle tonal shading across leaf dome and midrib
        shade = 0.86 + 0.22 * dome - 0.08 * vein + 0.08 * u
        leaf_rgb = np.clip(base_col[None, None, :] * shade[..., None], 0.0, 1.0)
        leaf_r = float(rng.uniform(0.82, 0.94))

        iy = (cy + np.arange(-rad, rad + 1)) % size
        ix = (cx + np.arange(-rad, rad + 1)) % size
        sub_h = height[np.ix_(iy, ix)]
        sub_a = albedo[np.ix_(iy, ix)]
        sub_r = rough[np.ix_(iy, ix)]

        # Blend leaf onto canvas (newer leaves sit on top)
        w_m = mask
        height[np.ix_(iy, ix)] = np.maximum(sub_h, sub_h * (1.0 - w_m) + leaf_layer_h * w_m)
        albedo[np.ix_(iy, ix)] = sub_a * (1.0 - w_m[..., None]) + leaf_rgb * w_m[..., None]
        rough[np.ix_(iy, ix)] = sub_r * (1.0 - w_m) + leaf_r * w_m

    height = np.clip(height, 0.08, 0.96)
    normal_rg = height_to_normal(height, strength=16.0)
    return albedo, height, normal_rg, rough


# ---------------------------------------------------------------------------
# Vectorized BC4 / BC5 / BC7 (Mode 6) Block Compression Encoders
# ---------------------------------------------------------------------------

def encode_bc4_blocks(img_u8: np.ndarray) -> bytes:
    """Encode an HxW uint8 single-channel image into BC4_UNORM blocks (8 bytes / 4x4)."""
    h, w = img_u8.shape
    bw = (w + 3) // 4
    bh = (h + 3) // 4
    pw, ph = bw * 4, bh * 4
    if pw != w or ph != h:
        padded = np.zeros((ph, pw), dtype=np.uint8)
        padded[:h, :w] = img_u8
        if w < pw:
            padded[:h, w:] = img_u8[:, -1:]
        if h < ph:
            padded[h:, :] = padded[h - 1 : h, :]
    else:
        padded = img_u8

    blocks = padded.reshape(bh, 4, bw, 4).transpose(0, 2, 1, 3).reshape(-1, 16)
    a0 = blocks.max(axis=1).astype(np.uint8)
    a1 = blocks.min(axis=1).astype(np.uint8)

    # Ensure 8-value interpolation mode (a0 > a1); flat blocks use a0 == a1 with index 0.
    span = (a0.astype(np.float32) - a1.astype(np.float32))[:, None]
    flat = a0 == a1

    # Map values to 0..7 along [a0 -> a1], then remap to BC4 index order:
    # idx 0 = a0, idx 1 = a1, idx 2..7 = (6*a0+1*a1)/7 .. (1*a0+6*a1)/7
    t = np.where(flat[:, None], 0.0, (a0[:, None].astype(np.float32) - blocks.astype(np.float32)) / np.maximum(span, 1.0))
    q = np.clip(np.rint(t * 7.0), 0, 7).astype(np.uint8)
    # Remap q: 0->0, 7->1, 1->2, 2->3, 3->4, 4->5, 5->6, 6->7
    lut = np.array([0, 2, 3, 4, 5, 6, 7, 1], dtype=np.uint8)
    idx = lut[q]
    idx = np.where(flat[:, None], np.uint8(0), idx)

    # Pack 16 3-bit indices into 6 bytes (48 bits) little-endian
    bits = np.zeros(blocks.shape[0], dtype=np.uint64)
    for i in range(16):
        bits |= idx[:, i].astype(np.uint64) << np.uint64(3 * i)

    out = np.empty((blocks.shape[0], 8), dtype=np.uint8)
    out[:, 0] = a0
    out[:, 1] = a1
    for b in range(6):
        out[:, 2 + b] = ((bits >> np.uint64(8 * b)) & np.uint64(0xFF)).astype(np.uint8)
    return out.tobytes()


def encode_bc5_blocks(rg_u8: np.ndarray) -> bytes:
    """Encode an HxWx2 uint8 image into BC5_UNORM blocks (16 bytes / 4x4)."""
    b_r = np.frombuffer(encode_bc4_blocks(rg_u8[..., 0]), dtype=np.uint8).reshape(-1, 8)
    b_g = np.frombuffer(encode_bc4_blocks(rg_u8[..., 1]), dtype=np.uint8).reshape(-1, 8)
    return np.concatenate([b_r, b_g], axis=1).tobytes()


def encode_bc7_mode6_blocks(rgba_u8: np.ndarray) -> bytes:
    """Encode an HxWx4 uint8 image into BC7 Mode 6 blocks (16 bytes / 4x4).

    Mode 6 gives single-subset 7-bit RGBA endpoints + 1 p-bit per endpoint (8-bit precision)
    and 4-bit per-pixel interpolation indices (16 smooth levels), ideal for smooth painterly
    albedo+height textures.
    """
    h, w, _ = rgba_u8.shape
    bw = (w + 3) // 4
    bh = (h + 3) // 4
    pw, ph = bw * 4, bh * 4
    if pw != w or ph != h:
        padded = np.zeros((ph, pw, 4), dtype=np.uint8)
        padded[:h, :w] = rgba_u8
        if w < pw:
            padded[:h, w:] = rgba_u8[:, -1:, :]
        if h < ph:
            padded[h:, :] = padded[h - 1 : h, :, :]
    else:
        padded = rgba_u8

    # Shape: (N, 16, 4) float32
    pts = padded.reshape(bh, 4, bw, 4, 4).transpose(0, 2, 1, 3, 4).reshape(-1, 16, 4).astype(np.float32)
    n = pts.shape[0]

    # Fast principal-axis endpoint estimation per block (power iteration on 4x4 covariance)
    mean = pts.mean(axis=1, keepdims=True)
    centered = pts - mean
    # Start direction from bbox diagonal
    pmin = pts.min(axis=1)
    pmax = pts.max(axis=1)
    axis = pmax - pmin
    norm = np.linalg.norm(axis, axis=1, keepdims=True)
    axis = np.where(norm > 1e-4, axis / np.maximum(norm, 1e-4), np.array([[0.5, 0.5, 0.5, 0.5]], dtype=np.float32))

    # 3 steps of power iteration on covariance for tight 4D line fit
    for _ in range(3):
        proj = np.einsum("nkc,nc->nk", centered, axis)
        new_axis = np.einsum("nkc,nk->nc", centered, proj)
        nn = np.linalg.norm(new_axis, axis=1, keepdims=True)
        axis = np.where(nn > 1e-4, new_axis / np.maximum(nn, 1e-4), axis)

    proj = np.einsum("nkc,nc->nk", centered, axis)
    t_min = proj.min(axis=1)
    t_max = proj.max(axis=1)

    e0 = np.clip(mean[:, 0, :] + axis * t_min[:, None], 0.0, 255.0)
    e1 = np.clip(mean[:, 0, :] + axis * t_max[:, None], 0.0, 255.0)

    # Quantize endpoints to Mode 6 (7 bits + shared 1-bit p-bit per endpoint)
    # Pick p-bit (0 or 1) that minimizes squared rounding error across the 4 channels.
    def quant_ep(e: np.ndarray):
        q0 = np.clip(np.rint((e - 0.0) * 0.5), 0, 127)
        v0 = q0 * 2.0
        err0 = ((e - v0) ** 2).sum(axis=1)
        q1 = np.clip(np.rint((e - 1.0) * 0.5), 0, 127)
        v1 = q1 * 2.0 + 1.0
        err1 = ((e - v1) ** 2).sum(axis=1)
        use1 = err1 < err0
        q = np.where(use1[:, None], q1, q0).astype(np.uint8)
        p = use1.astype(np.uint8)
        v = np.where(use1[:, None], v1, v0).astype(np.float32)
        return q, p, v

    q0, p0, v0 = quant_ep(e0)
    q1, p1, v1 = quant_ep(e1)

    # Project pixels onto exact quantized segment [v0, v1] -> 4-bit indices 0..15
    seg = v1 - v0
    seg_len2 = (seg * seg).sum(axis=1, keepdims=True)
    alpha = np.where(
        seg_len2 > 1e-4,
        np.einsum("nkc,nc->nk", pts - v0[:, None, :], seg) / np.maximum(seg_len2, 1e-4),
        0.0,
    )
    idx = np.clip(np.rint(alpha * 15.0), 0, 15).astype(np.uint8)

    # Anchor bit constraint for Mode 6: pixel 0 index MSB must be 0 (idx[:, 0] < 8).
    swap = idx[:, 0] >= 8
    if np.any(swap):
        q0_s = np.where(swap[:, None], q1, q0)
        q1_s = np.where(swap[:, None], q0, q1)
        p0_s = np.where(swap, p1, p0)
        p1_s = np.where(swap, p0, p1)
        idx = np.where(swap[:, None], np.uint8(15) - idx, idx)
        q0, q1, p0, p1 = q0_s, q1_s, p0_s, p1_s

    # Pack 128-bit blocks into two uint64 words (lo: bits 0..63, hi: bits 64..127)
    lo = np.full(n, 0x40, dtype=np.uint64)  # Mode 6: bit 6 = 1
    lo |= q0[:, 0].astype(np.uint64) << np.uint64(7)
    lo |= q1[:, 0].astype(np.uint64) << np.uint64(14)
    lo |= q0[:, 1].astype(np.uint64) << np.uint64(21)
    lo |= q1[:, 1].astype(np.uint64) << np.uint64(28)
    lo |= q0[:, 2].astype(np.uint64) << np.uint64(35)
    lo |= q1[:, 2].astype(np.uint64) << np.uint64(42)
    lo |= q0[:, 3].astype(np.uint64) << np.uint64(49)
    lo |= q1[:, 3].astype(np.uint64) << np.uint64(56)
    lo |= p0.astype(np.uint64) << np.uint64(63)

    hi = p1.astype(np.uint64)  # bit 64 -> bit 0 of hi
    hi |= (idx[:, 0].astype(np.uint64) & np.uint64(7)) << np.uint64(1)  # 3-bit anchor at bits 65..67
    for i in range(1, 16):
        hi |= (idx[:, i].astype(np.uint64) & np.uint64(15)) << np.uint64(4 + (i - 1) * 4)

    out = np.empty((n, 2), dtype="<u8")
    out[:, 0] = lo
    out[:, 1] = hi
    return out.tobytes()


# ---------------------------------------------------------------------------
# Mipmap chain generation
# ---------------------------------------------------------------------------

def srgb_to_linear(c: np.ndarray) -> np.ndarray:
    return np.where(c <= 0.04045, c / 12.92, np.power((c + 0.055) / 1.055, 2.4))


def linear_to_srgb(c: np.ndarray) -> np.ndarray:
    c = np.clip(c, 0.0, 1.0)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1.0 / 2.4) - 0.055)


def downsample_box2(arr: np.ndarray) -> np.ndarray:
    h, w = arr.shape[:2]
    nh, nw = max(1, h // 2), max(1, w // 2)
    if nh == h and nw == w:
        return arr
    if arr.ndim == 2:
        return arr.reshape(nh, h // nh, nw, w // nw).mean(axis=(1, 3))
    return arr.reshape(nh, h // nh, nw, w // nw, arr.shape[2]).mean(axis=(1, 3))


def encode_layer_mips(albedo_srgb: np.ndarray, height: np.ndarray, normal_rg: np.ndarray, rough: np.ndarray, levels: int):
    """Build mip chain and encode one full layer into (bc7_bytes, bc5_bytes, bc4_bytes)."""
    alb_lin = srgb_to_linear(albedo_srgb.astype(np.float32))
    h_cur = height.astype(np.float32)
    # Unpack normals to [-1, 1] XYZ for proper renormalized mip downsampling
    nx = normal_rg[..., 0].astype(np.float32) * 2.0 - 1.0
    ny = normal_rg[..., 1].astype(np.float32) * 2.0 - 1.0
    nz = np.sqrt(np.clip(1.0 - nx * nx - ny * ny, 0.0, 1.0))
    n_cur = np.stack([nx, ny, nz], axis=-1)
    r_cur = rough.astype(np.float32)

    bc7_parts, bc5_parts, bc4_parts = [], [], []
    for lv in range(levels):
        alb_srgb_lv = linear_to_srgb(alb_lin)
        rgba = np.empty((h_cur.shape[0], h_cur.shape[1], 4), dtype=np.uint8)
        rgba[..., :3] = np.clip(np.rint(alb_srgb_lv * 255.0), 0, 255).astype(np.uint8)
        rgba[..., 3] = np.clip(np.rint(h_cur * 255.0), 0, 255).astype(np.uint8)

        n_len = np.sqrt(np.maximum((n_cur * n_cur).sum(axis=-1, keepdims=True), 1e-8))
        n_unit = n_cur / n_len
        n_u8 = np.clip(np.rint((n_unit[..., :2] * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)
        r_u8 = np.clip(np.rint(r_cur * 255.0), 0, 255).astype(np.uint8)

        bc7_parts.append(encode_bc7_mode6_blocks(rgba))
        bc5_parts.append(encode_bc5_blocks(n_u8))
        bc4_parts.append(encode_bc4_blocks(r_u8))

        if lv + 1 < levels:
            alb_lin = downsample_box2(alb_lin)
            h_cur = downsample_box2(h_cur)
            n_cur = downsample_box2(n_cur)
            r_cur = downsample_box2(r_cur)

    return b"".join(bc7_parts), b"".join(bc5_parts), b"".join(bc4_parts)


def main():
    ap = argparse.ArgumentParser(description="Generate Ceus stylized ground .cgt texture arrays.")
    ap.add_argument(
        "--out-dir",
        type=Path,
        default=Path(__file__).resolve().parents[2] / "runtime" / "remaster" / "ground",
        help="Output directory containing existing .cgt files (default: runtime/remaster/ground)",
    )
    ap.add_argument(
        "--keep-layers",
        type=int,
        default=6,
        help="Number of existing layers to preserve byte-for-byte (default: 6)",
    )
    ap.add_argument(
        "--preview-dir",
        type=Path,
        default=None,
        help="Optional directory to write 512x512 PNG previews of newly generated layers",
    )
    args = ap.parse_args()

    out_dir = args.out_dir
    t0 = time.time()
    (w, h, levels), raw_alb = read_cgt_layers(out_dir / "albedo_height.cgt", FMT_BC7_SRGB, args.keep_layers)
    (w2, h2, lv2), raw_nrm = read_cgt_layers(out_dir / "normal.cgt", FMT_BC5_UNORM, args.keep_layers)
    (w3, h3, lv3), raw_rgh = read_cgt_layers(out_dir / "roughness.cgt", FMT_BC4_UNORM, args.keep_layers)
    if (w, h, levels) != (w2, h2, lv2) or (w, h, levels) != (w3, h3, lv3):
        raise ValueError("Existing .cgt files do not share identical dimensions/levels")
    if w != h:
        raise ValueError(f"Expected square ground textures, got {w}x{h}")

    print(f"Preserving {args.keep_layers} existing layers ({w}x{h}, {levels} mips) byte-for-byte...")

    new_specs = [
        (6, "snow", gen_layer_snow),
        (7, "ice", gen_layer_ice),
        (8, "leaves", gen_layer_leaves),
    ]

    alb_chunks = [raw_alb]
    nrm_chunks = [raw_nrm]
    rgh_chunks = [raw_rgh]

    for idx, name, fn in new_specs:
        ts = time.time()
        alb, hgt, nrm, rgh = fn(w)
        if args.preview_dir is not None:
            args.preview_dir.mkdir(parents=True, exist_ok=True)
            im = Image.fromarray(np.clip(np.rint(alb * 255.0), 0, 255).astype(np.uint8))
            im.resize((512, 512), Image.Resampling.LANCZOS).save(args.preview_dir / f"layer{idx}_{name}_albedo.png")
        b7, b5, b4 = encode_layer_mips(alb, hgt, nrm, rgh, levels)
        alb_chunks.append(b7)
        nrm_chunks.append(b5)
        rgh_chunks.append(b4)
        print(f"  Generated layer {idx} ({name}) in {time.time() - ts:.2f}s")

    total_layers = args.keep_layers + len(new_specs)
    write_cgt(out_dir / "albedo_height.cgt", FMT_BC7_SRGB, w, h, total_layers, levels, b"".join(alb_chunks))
    write_cgt(out_dir / "normal.cgt", FMT_BC5_UNORM, w, h, total_layers, levels, b"".join(nrm_chunks))
    write_cgt(out_dir / "roughness.cgt", FMT_BC4_UNORM, w, h, total_layers, levels, b"".join(rgh_chunks))

    sizes = [
        (out_dir / fn).stat().st_size
        for fn in ("albedo_height.cgt", "normal.cgt", "roughness.cgt")
    ]
    total_mib = sum(sizes) / (1024.0 * 1024.0)
    print(
        f"Wrote {total_layers} layers ({w}x{h}, {levels} mips) in {time.time() - t0:.2f}s: "
        f"albedo_height={sizes[0]/1048576:.2f} MiB, normal={sizes[1]/1048576:.2f} MiB, "
        f"roughness={sizes[2]/1048576:.2f} MiB (total {total_mib:.2f} MiB)"
    )


if __name__ == "__main__":
    main()
