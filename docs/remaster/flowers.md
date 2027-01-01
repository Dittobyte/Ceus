---
title: Painted flowers
---

# Painted flowers

Painted flowers replace decorative meadow, garden, stalk, and alpine wildflowers with original procedural painted clusters that sway in step with the painted grass wind and feed real flower positions into the ambient petal particle emitter.

Interactive and collectible plants (herbs, Apricorns, berries, crops, and pickup items) are never replaced and always keep their original models so they remain unmistakable during play.

## Controls

Enable **Graphics remaster** and set **Flowers** to **Painted** under **Settings > Remaster**, or configure `ceus.ini`:

```ini
remaster = 1
remaster_flowers = 1
```

Environment overrides for development and matched captures:

| Variable | Effect |
| --- | --- |
| `CEUS_REMASTER_FLOWERS=0` / `1` | Force painted flowers off or on without editing `ceus.ini`. |
| `CEUS_FLOWER_COMPARE=<path>` | Poll a text file (`0` = original, `1` = painted) every 8 frames for matched A/B shots. |
| `CEUS_REMASTER_STILL=1` | Freeze flower wind sway and wave phase cleanly at `t = 0`. |

## Procedural flower kinds and budgets

All flower geometry and the 128×128 painted petal/leaf brushstroke texture are generated procedurally at runtime (`runtime/remaster/remaster_flower_mesh.c`) with zero external asset files and zero third-party or game-derived art.

| Kind | Catalog families | LOD 0 (< 14 m) | LOD 1 (>= 14 m) | Height | Palettes |
| --- | --- | --- | --- | --- | --- |
| `meadow` | `plants_flower03/04/05`, `plants_wildflower04`, area detail sets | 144 verts / 87 tris | 80 verts / 40 tris | 0.33 m | 5 (cream daisy, wild rose, buttercup, lavender, forget-me-not) |
| `garden` | `plants_gardenflower03` | 164 verts / 92 tris | 64 verts / 32 tris | 0.45 m | 4 (peony blush, marigold apricot, cream camellia, wisteria violet) |
| `stalk` | Decorative flowering `plants_grass*` / `plants_area01..03_grass*` | 149 verts / 79 tris | 58 verts / 28 tris | 0.66 m | 4 (foxglove rose, wild lupine, meadowsweet cream, goldenrod) |
| `alpine` | `plants_area04_flower*`, `plants_area04/05_grass*` | 125 verts / 75 tris | 80 verts / 40 tris | 0.24 m | 4 (edelweiss ivory, gentian blue, heather pink, mountain avens gold) |

- **Total mesh memory (all 4 kinds × 2 LODs):** 58,134 bytes (56.8 KiB) CPU/GPU.
- **Procedural painted atlas:** 128×128 RGBA8 with full mip chain (~85 KiB GPU).
- **Vertex layout:** 64-byte `FlowerVertex` matching `CVM_STRIDE`, paired with a 64-byte per-instance `FlowerInstance` stream (`pos_scale`, `rot_tilt`, `petal_base`, `petal_tip`).
- **Deterministic variety:** World coordinates `(wx, wz)` and area ID deterministically select scale (`0.78..1.28`), yaw (`0..2π`), organic tilt (`±0.14 rad`), subtle luminance jitter (`0.90..1.10`), and patch-grouped color palettes so meadows never look uniform or flicker across frames.

## Wind, lighting, and still mode

- `runtime/remaster/painted/shaders/flower.vert.glsl` uses the same 4-wave travelling gust field (`warp`, `swell`, `blot`, `fringe`), heading, strength, gust size, phase, and player foot-push contacts as `runtime/remaster/shaders/grass_common.glsl`.
- Displacement is anchored at the stem base (`y = 0`, `tip = 0`) and bends smoothly along `tip * (0.35 + 0.65 * tip)` at 30, 45, and 60 FPS.
- When `CEUS_REMASTER_STILL=1` is set, `remaster_flower_frame()` and `remaster_flower_wind()` freeze time, wind strength, and wave phase cleanly at `0`.
- `runtime/remaster/painted/shaders/flower.frag.glsl` includes `vegetation_light.glsl`, harmonizes stem greens with the active painted grass palette, applies `paintShoulder()` rolloff, and writes linear GBuffer albedo under the short-grass lighting category (`3u`) so Ceus's deferred lighting handles sun, shade, dusk, and night without flowers glowing in the dark.

## Real-flower petal spawning

- During the main color pass (`REMASTER_PASS == 0`), `runtime/nvn/vulkan/flowers.inc` records active decorative flower world positions and petal color IDs (`0=cream, 1=pink, 2=yellow, 3=lavender`) into a 256-slot deduplicated render-thread ring buffer (`remaster_flowers_record_spot()`).
- `remaster_particles_resolve_flowers()` in `runtime/remaster/remaster_particles.c` queries `remaster_flowers_pick_spots()` first so drifting wind petals spawn directly from real visible flowers.
- When no decorative flowers are recorded in view (or when painted flowers are turned off), petal spawning falls back cleanly to the existing meadow heuristic.

## Decorative-only guarantee

`remaster_flowers.c` only matches the 38 explicitly cataloged decorative Detail/wildflower draw signatures (shader pair + index count + albedo hash + optional vertex hash). `flowers_prepare_draw()` also verifies `remaster_flower_is_decorative_model(model)`. Interactive/pickupable plants never appear in the catalog and keep their original game geometry.

## Offline tests

Run the unit and SPIR-V shader verification suite from the repository root:

```sh
python tools/test_remaster_flowers.py
```

This compiles and runs `tools/test_remaster_flowers.c` (mesh budgets, NaN/bounds checks, deterministic variety, decorative-only matching, still mode, spot pool & particle fallback), validates `flower.vert.glsl` and `flower.frag.glsl` across all three render passes with `glslangValidator -V`, and verifies LF line endings.
