---
title: Composed-still remaster mode
---

# Composed-still remaster mode

Set `CEUS_REMASTER_STILL=1` to freeze remaster shader animation time at `t = 0`. This produces a deterministic, composed still across painted water, grass, trees, flowers, and field particles—useful for Reduce Motion setups and repeatable visual comparisons. The option is **off by default** and leaves normal remaster visuals and motion unchanged unless explicitly enabled.

## Run with composed-still mode

Run Ceus from PowerShell with `CEUS_REMASTER_STILL=1` enabled alongside your normal graphics remaster settings:

```powershell
$env:CEUS_REMASTER_STILL = '1'
.\build\remaster\Ceus.exe --play
```

Unset the variable or set it to `0` to restore normal animated remaster motion:

```powershell
Remove-Item Env:CEUS_REMASTER_STILL
```

## Options

| Environment variable | Values | Default | Effect |
| --- | --- | --- | --- |
| `CEUS_REMASTER_STILL` | `1` to enable; unset or `0` to disable | Unset (off) | Freezes remaster animation time at `t = 0` (`time.x = 0`, `time.y = 0`), zeroes animated water rings and travelling wind wave phase, snaps area palette blends immediately, and suppresses transient splash/footstep particle bursts. |

## What comes out

When `CEUS_REMASTER_STILL=1` is active:

- **Painted water**: Surface foam, outer incoming lines, broad light patches, glints, bed caustics, and ocean swells render deterministically at `t = 0`. Expanding contact rings (`frame.ring`) are cleared so moving characters do not leave animated ripple rings, while static body contact collars remain active.
- **Grass, trees, undergrowth, and flowers**: The travelling wind phase (`blade_shade.w`, `veg.wind.yz`, `veg.look[31].x`) and shader clock stay at `0`, holding foliage in a static composed posture at time zero. Foot-press trails snap immediately to the current foot position without lag.
- **Field particles**: Ambient particles (fireflies, dandelion seeds, mist, spray, dust, snow, petals, waterfall mist) hold their deterministic `t = 0` positions and phases. Transient player splashes and kicked-up footstep bursts are suppressed.
- **Area transitions**: Water and grass area colour palettes snap immediately to the active area instead of stalling mid-blend while `dt = 0`.

## Verify with automated tests

Run the composed-still runtime and shader compilation test suite from the checkout:

```powershell
python tools/test_remaster_still.py
```

The script compiles and runs C checks for `remaster_still()`, `remaster_config_fill()`, and `remaster_grass_config_fill()`, and compiles all 11 painted water shader variants (both full and `WATER_FAST`), grass, painted light, particles, trees, and undergrowth shaders through `glslangValidator` for Vulkan 1.3.

## Limits

- `CEUS_REMASTER_STILL=1` only freezes motion driven by Ceus's graphics remaster subsystems. The game's own vertex animations, characters, weather transitions, clouds, and original non-remastered water meshes continue to animate normally.
- Because `dt` is frozen at `0` in still mode, live developer hot-reloading of `areas.ini` and `grass.ini` timers that count down by `dt` only load on startup rather than polling every 250 ms.
- This is a developer/comparison environment switch and does not add a separate in-game or launcher toggle.
