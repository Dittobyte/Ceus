---
title: Painted light
---

# Painted light

Changes the mood of the open world, not its models or textures: cool shade instead of dark shade, a clear blue sky at
noon, a golden low sun against violet shade at dusk, and soft layers of air over the distance. The game's own clouds,
characters, Pokémon and HUD keep their look. Off by default.

## Setting

**Settings > Graphics > Light**: `Original` or `Painted`. It needs the **Graphics remaster** switch. In `ceus.ini`:

```ini
remaster = 1
remaster_light = 1
```

| Key | Values | Default |
|---|---|---|
| `remaster_light` | `0` the game's light, `1` painted light | `0` |

You can switch it during play. If **Graphics remaster** was off when Ceus started, restart once: the part that knows the current
area is only installed at the start.

## When it runs

| Place or time | What you get |
|---|---|
| Open areas and the village, morning to dusk | The painted light |
| Night | The game's light, unchanged (no look has been chosen yet) |
| Rain, fog, snowstorm | The cool shade stays, the distance takes the game's own bad-weather color |
| Caves, rooms and other sub-areas (`ha_area03_s02`...) | The game's light, unchanged |

The time of day is read from the sun's color and strength, not from the clock, so the look follows the game's own
changes of light. The game's own fog is off while it runs; the value is put back before the game reads it again.

## How it works

1. `runtime/hle/light_values.c` hooks the function that fills the game's light values each frame. It copies the sun, sky
   light and fog, decides how much of the look to show, and turns the fog down by that much.
2. `runtime/nvn/vulkan/light.inc`, after the game's lighting pass: `light_sun.frag.glsl` divides the lit image by the
   albedo. What is left is how much sun each pixel got, with the game's shadows, also on the ground and the grass.
3. After the game's tone map and before the HUD: `light_look.frag.glsl` paints shade, sun, sky and distance.

Nothing in the game's code or shaders is changed, and the game code is not rebuilt (`GAMELIB_ID` stays the same).
Handheld mode and Dynamic resolution fill only a part of the images; the passes cover just that part.

## Cost

0.13 ms of GPU time per frame at 1080p on a Radeon RX 9060 XT, noon and dusk (median of 15 frames, settings switched every
240 frames in one run). Nothing runs while it is off. `CEUS_GPUPROF_AT=<frame>` lists the two passes as `painted light: ...`.

## Switches for testing

| Variable | Meaning |
|---|---|
| `CEUS_LIGHT_DEBUG=<n>` | 1 sun share, 2 distance (a repeating ramp every 50 m), 3 characters, 4 what water or effects cover, 5 the picture without the look (the game's fog still off), 6 the sun patches of dusk |
| `CEUS_LIGHT_STRENGTH=<0..1>` | Strength of the look (default 1) |
| `CEUS_LIGHT_LOG=<n>` | Writes the light values every `n` frames to `logs/Ceus.log` |
| `CEUS_REMASTER_DIR=<folder>` | Reads the shaders from that folder instead of the built-in ones |

Example, a hidden run that shows only the sun share: `CEUS_LIGHT_DEBUG=1` with `remaster_light = 1`, then take a
screenshot with the [screenshot tool](shots.md). The log says `[light] on: lighting <shader>, 1920x1080, filled 1.000 x 1.000`
once the lighting pass is found. Without that line the look is not running.

## Limits

- Pokémon Legends: Arceus 1.1.1 with the Vulkan renderer (Windows and Linux) only.
- The sun share is measured from the picture, so very dark paint gives a rougher value. Neighboring pixels are averaged.
- Dusk lets the low sun through in large soft patches. They move slowly with the sun.
- Water keeps its own colors and gets only a light tint far out.
