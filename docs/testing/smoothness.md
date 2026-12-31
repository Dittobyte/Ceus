---
title: Smoothness analysis
parent: Testing
nav_order: 5
---

# Smoothness analysis (`smoothness.py`)

`tools/playtest/smoothness.py` measures frame-to-frame motion and visual artifacts across a consecutive burst of PNG screenshots. It is designed to check 60 FPS T/I pacing and midpoint smoothing (see [60 FPS mode](../frame-rate.md)) against a 30 FPS baseline.

## Dependencies

Unlike the rest of `tools/playtest/` (standard library only), `smoothness.py` requires **NumPy**, **SciPy**, and **Pillow**.

## Usage

```bash
python tools/playtest/smoothness.py <folder> --out <dir> [options]
```

### Options

| Option | Default | What it does |
|---|---|---|
| `folder` | *(required)* | Directory containing consecutive numbered PNG frames (the last run of digits in each filename stem is the frame number). |
| `--out DIR` | *(required)* | Output directory for `smoothness.json` and `worst.jpg` (created if needed). |
| `--glob PATTERN` | `*.png` | Glob pattern selecting images inside `folder`. Selected files must form a contiguous sequence of at least 2 frame numbers. |
| `--csv FILE` | *(none)* | Optional CSV file (such as from `CEUS_SMOOTH60_CSV`) providing frame phases and world-space positions. |
| `--first {T,I,all-T}` | `T` | Fallback phase pattern when neither `--csv` nor filename suffixes (`_T` / `_I`) label the frames. Use `T` for `T, I, T, ...`, `I` for `I, T, I, ...`, or `all-T` for 30 FPS captures. |
| `--roi X0 Y0 X1 Y1` | `0.38 0.48 0.5 0.88` | Four image-fraction coordinates (`0.0`–`1.0`) defining the character region of interest. Pixels inside measure `character_px`; pixels outside measure `background_px`. |

### CSV input format

`--csv` accepts the file written by `CEUS_SMOOTH60_CSV` (UTF-8, BOM-safe). Only `frame` and `phase` (`T` or `I`) are required:

- Optional `drop_i` (`0` or `1`) is copied into each step record.
- Optional 3D coordinates `cam_x/y/z` (or `camera_x/y/z`), `player_x/y/z`, and `bone_x/y/z` are measured as Euclidean per-frame step distances under `camera`, `player`, and `bone`. Extra columns (such as `cam_fx/fy/fz` or `vfx_cam_x/y/z`) are ignored.
- Every selected image frame number must have a matching row in the CSV when `--csv` is given.

## Example

```bash
# 60 FPS capture with CSV from CEUS_SMOOTH60_CSV
python tools/playtest/smoothness.py build/shots60 --csv build/smooth60.csv --out build/report60

# 30 FPS baseline without CSV
python tools/playtest/smoothness.py build/shots30 --first all-T --out build/report30
```

## Output

### Terminal summary

`smoothness.py` prints a short summary with median per-frame steps grouped by destination phase (`T` vs `I`), their `I/T` ratio, and any flagged frames:

```text
Frames 900..1020 (destination phase, median steps)
background_px T 4.120 I 4.085 I/T 0.992
character_px T 1.840 I 1.812 I/T 0.985
camera T 0.082 I 0.082 I/T 1.000
player T 0.095 I 0.095 I/T 1.000
bone T 0.041 I 0.040 I/T 0.976
Alternating color False, recurring flicker False
```

- In healthy 60 FPS motion, `I/T` is close to `1.0`.
- `(step/hold)` is appended to `background_px` or `character_px` when one phase moves over `0.5 px` while the other is below `15%` of it (the classic 30 FPS double-frame signature).
- `Alternating color True` flags a consistent brightness/color shift between T and I frames (canceling linear fades with a second difference).
- `recurring flicker True` flags when half or more of the interior frames trip the `flicker` detector.

### Output files (`--out DIR`)

- **`smoothness.json`**: full machine-readable report containing `first`, `last`, `roi`, `analysis_scale`, `movement` (per-metric `T`, `I`, `I_over_T`, and optional `step_hold`), `rgb_T_minus_I`, `brightness_T_minus_I`, `alternating_color`, `recurring_flicker`, and `steps` (one object per transition with `frame`, `phase`, `drop_i`, `mae`, `background_tiles`, `background_px`, `character_tiles`, `character_px`, optional `camera`/`player`/`bone`, `artifacts`, and `flags`).
- **`worst.jpg`**: contact sheet showing up to the 4 highest-scoring flagged frames, each as a 3-frame strip (`frame-1`, `frame`, `frame+1`) labeled with its frame number, phase, and flags.

### Flags (review cues, not diagnoses)

| Flag | What triggered it |
|---|---|
| `repeat` | Current frame is pixel-identical to the previous frame. |
| `near_repeat` | Mean absolute pixel difference (`mae`) is below `0.25`. |
| `flicker` | Local A–B–A brightness/color change where `frame-1` and `frame+1` match closely (`< 8`) while `frame` diverges (`> 18` over a half-tile). |
| `ghost` | Middle frame pixels lie midway between strongly differing neighbors (`> 30`) across `> 9%` of a tile. |
| `stretch` | Transient change in horizontal vs vertical edge balance (`> 0.42`) on a single frame. |
| `background_reversal` / `character_reversal` | Over 60% of moving tiles in that region reversed flow direction compared to the previous step. |
| `<metric>_jump` | Single-frame step exceeded `3x` the median moving step for `background_px`, `character_px`, `camera`, `player`, or `bone`. |

## Limits

- **Contiguous frames and fixed size:** fails if frame numbers have gaps, duplicates, fewer than 2 images, or a resolution change mid-burst.
- **Downscaling for speed:** images wider than 768 px are bilinearly downscaled for optical flow (reported in `analysis_scale`), while `repeat` compares full-resolution pixels.
- **Phase correlation blind spots:** flat/untextured tiles (sky, solid menus) are skipped (`valid` requires correlation peak `> 0.12` and tile std `> 2`), and fast motion larger than half a tile can alias.
- **Review cues only:** flags highlight frames to inspect in `worst.jpg`; intentional camera cuts, fades, or fast UI animations can legitimately trigger `*_jump`, `flicker`, or `stretch`.
