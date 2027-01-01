---
title: Ambient occlusion
---

# Ambient occlusion

Soft shadows in corners, under roofs and where things touch the ground. Pokémon Legends: Arceus contains this effect but
never turns it on. Ceus can, without changing game files or rebuilding the game code (`GAMELIB_ID` stays the same).

## Setting

**Settings > Graphics > Ambient occlusion**: `Off` or `On`, off by default. It works on its own, with or without the
**Graphics remaster** switch, and changes at once during play. In `ceus.ini`:

```ini
game_ao = 1
```

| Key | Values | Default |
|---|---|---|
| `game_ao` | `0` off, `1` on | `0` |

It replaces the older `ambient_occlusion` and `ambient_occlusion_strength` rows, which had no effect in this game. The old
keys may stay in `ceus.ini`.

## What you get

- Only the indirect light gets darker. Direct sunlight keeps its strength.
- Strength and reach are fixed at a soft value: strong enough to ground a bench or a post, weak enough to stay free of grain.
- Where the game sets its own strength for a scene, Ceus keeps it.
- Terrain and painted grass do not receive these shadows: the game lights them another way.

## Cost

About 0.06 to 0.14 ms of GPU time per frame at 1080p on a Radeon RX 9060 XT (median, depending on the GPU's clock). While it
is off, none of its passes run.

## How it works

`runtime/hle/light_values.c` flips the game's own switch for the effect and supplies a strength where the game has none. The
value is put back before the game reads it again. Everything else is the game's own code.

## Limits

- Pokémon Legends: Arceus 1.1.1 on Windows and Linux. The row is hidden where the hooks are not installed
  (`CEUS_GAME_HOOKS=0`).
- The shadows are made at half the internal resolution. At 50% resolution or in handheld mode they are coarser.
