# Painted light and sun shafts

The lighting remaster adds two independent visual effects without modifying any of the game's own shaders:

1. **Painted light** (`remaster_light`): clearer sky, painterly cumulus cloud relief, brooding storm skies, cooler shadows, golden low-sun patches at dusk, and multi-band alpine aerial perspective (`200–1800 m`) that replaces the game's flat fog while active.
2. **Sun shafts** (`sun_shafts`): soft, painterly volumetric light beams streaming through gaps in tree crowns along the game's live sun direction.

Both run in Vulkan via `runtime/nvn/vulkan/light.inc` and the shaders under `runtime/remaster/shaders/light_*.glsl`.

## Pipeline

Painted light and sun shafts share a two-pass full-screen pipeline with **zero extra render passes** and **zero extra VRAM copies** when sun shafts are enabled:

1. **Sun-share & emitter pass** (`light_sun.frag.glsl`) — runs right after the game's lighting pass, before water, effects, and transparents draw. Writes an `RGBA16F` buffer containing:
   - `R`: per-pixel sun share (`0..1`, derived from lit HDR colour divided by albedo, depth-aware 4-neighbour filtered).
   - `G`: character mask (`1` for characters/Pokémon, `0` for world).
   - `B`: distance from camera in metres (`-1` for sky).
   - `A`: sun-shaft emitter mask (`1` for sky gaps between branches/leaves, `0` for foreground/midground occluders and characters, gentle `0..0.45` ramp for distant sunlit ridges past 90 m).
2. **Look & sun-shafts pass** (`light_look.frag.glsl`) — runs after the game's tone-map pass and before the HUD. Applies painted light (when enabled) and, in the same pass, runs a **14-tap exponential-decay radial raymarch** from each pixel toward the projected screen-space sun position using hardware bilinear taps on `sunShare.a`.

When `sun_shafts` is off, the raymarch branch is skipped uniformly (`shaftsStrength == 0`), adding zero GPU cost and producing bit-identical output. Sun shafts can also run independently when painted light is off.

## Settings and switches

| Setting / env var | Default | Description |
| --- | --- | --- |
| `remaster_light` (`Settings > Remaster > Light`) | `0` (Original) | Enables Painted light (`Original` / `Painted`). |
| `CEUS_PAINTERLY_SKY=0\|1` | `1` (when Light is on) | Enables painterly cumulus cloud relief, solar aureole, brooding storm skies, and multi-band alpine aerial perspective inside `light_look`. Set `0` for exact zero effect (reverts to baseline Painted light). |
| `remaster_sun_shafts` (`Settings > Remaster > Sun shafts`) | `0` (Off) | Enables volumetric sun shafts through tree crowns (independent toggle). |
| `CEUS_SUN_SHAFTS=0\|1` | unset | Environment override for `remaster_on("sun_shafts")`. The renderer reads it and the two settings once per frame (`light_note`), so a change shows from the next frame. Never read them per draw: on Windows an environment lookup is slow, and a busy view has over 1500 draws. |
| `CEUS_SUN_SHAFTS_STRENGTH=<0..2>` | `1.0` | Scales sun-shaft intensity (clamped to `[0, 2]`). |
| `CEUS_LIGHT_STRENGTH=<0..1>` | `1.0` | Scales painted-light blend strength. |
| `CEUS_LIGHT_DEBUG=<0..7>` | `0` | Selects a diagnostic view (see below). |
| `CEUS_LIGHT_LOG=<N>` | `0` | Logs live sun/sky/fog/dusk/rain values every `N` frames. |
| `CEUS_REMASTER_STILL=1` | unset | Composed-still mode; sun shafts remain 100% deterministic because sampling jitter is purely screen-coordinate-based. |

## Time-of-day and weather envelope

Both features read the game's live sun direction, sun colour, sky light, and fog range each frame:

- **Morning & dusk (low sun elevation)**: sun shafts are strongest (`tod` approaches `1.0` via `max(dusk, 1 - smoothstep(0.18, 0.65, sun_y))`) with warm golden-amber colour.
- **Noon (high sun elevation)**: sun shafts stay soft and subtle (`~28%` of peak) with a pale warm tint.
- **Sunrise / sunset horizon**: smooth ramp-in over `sun_y` in `[0.02, 0.10]` prevents popping at the horizon.
- **Night & indoors / caves**: completely off (`0.0`) whenever the daylight/open-scene gate is zero.
- **Rain / snow / mist**: attenuated by `1 - 0.85 * rain` so shafts soften naturally behind overcast weather.
- **Camera orientation**: forward-scattering Mie-like phase (`0.35 * cos^3 + 0.65 * cos^10`) plus a smooth camera-facing gate (`smoothstep(0.05, 0.30, dot(cam_fwd, sun))`). Looking away from the sun skips the raymarch completely.

## Painterly Sky, Cumulus Cloud Relief & Multi-Band Alpine Aerial Perspective

When Painted light is enabled and `CEUS_PAINTERLY_SKY` is not `0`, `light_look.frag.glsl` applies three zero-extra-pass, zero-extra-VRAM enhancements (encoded via the sign bit of `pc.range.z`, so `CEUS_PAINTERLY_SKY=0` executes the exact baseline path with zero effect):

- **Stylized cumulus cloud relief (preserving real game cloud silhouettes & night stars):** Identifies real cloud pixels via low chroma and daytime/dusk luminance (`cloudMask`), then sculpts sunlit cloud tops to warm creamy ivory while cooling shaded cloud bellies to airy periwinkle/slate using static world-ray dome relief (`ray.xz / (elev + 0.26)`). Night sky and caves/indoors (`light.v.look <= 0`) are untouched, keeping stars intact.
- **Horizon-to-zenith gradient & subtle solar aureole:** Enriches clear-sky horizon-to-zenith colour transitions and adds a soft warm aureole around the live sun direction (suppressed below the horizon and during storms).
- **Brooding storm skies:** When live `rain > 0`, deepens overhead storm cloud undersides to moody slate-indigo with subtle silver-blue anvil ridge highlights and a cool misty horizon band.
- **Multi-band valley & alpine aerial perspective (`200–1800 m`):** Leaves nearby subjects (`< 200 m`) completely unwashed, layers mid-distance ridges (`200–620 m`) and valley mist cleanly, and wraps distant alpine peaks (`560–1800 m`) in cool luminous atmospheric blue while preserving snow-peak summit contrast.

## Motion stability (30 / 45 / 60 FPS)

Both the painterly sky dome relief (`ray.xz / (elev + 0.26)`) and the 14-tap radial sun-shaft march (`ign(gl_FragCoord.xy)`) have zero time or frame-counter dependency. This eliminates radial banding and temporal shimmer across 30, 45, and 60 FPS modes, and guarantees bit-exact determinism under `CEUS_REMASTER_STILL=1`.

## Debug views (`CEUS_LIGHT_DEBUG`)

| Value | View |
| --- | --- |
| `1` | Sun share (`sunShare.r`) |
| `2` | World distance bands (every 50 m; sky = white) |
| `3` | Character mask (`sunShare.g`) |
| `4` | Water / transparent coverage mask |
| `5` | Untouched game picture (with the game's own fog still suppressed when painted light is on) |
| `6` | Dusk sun-patch noise mask |
| `7` | Raw sun-shafts volumetric mask (`0..1`) |

## Performance budget and limits

- **Painterly sky & alpine haze GPU cost:** Pure ALU inside the existing `light_look` pass (zero extra render passes, zero extra texture fetches, zero extra VRAM); estimated **~0.01–0.03 ms** at 1080p (well within the `<= 0.08 ms` target) and **0.00 ms** when `CEUS_PAINTERLY_SKY=0`.
- **Sun shafts GPU cost**: 14 bilinear scalar-channel taps (`sunShare.a`) per pixel inside the sun's forward cone (`dot(ray, sun) > 0.05`), with no extra render pass or texture copy. Typical GPU cost at 1080p is **~0.10–0.20 ms** (well within the `<= 0.3 ms` budget) and **0.00 ms** when off or facing away from the sun.
- **Limits**:
  - Painted light currently fades out at night (night palette is not yet tuned) and stays off indoors/in caves.
  - Because sun shafts are screen-space radial from the projected sun, beams fade smoothly as the sun moves past ~85° off the camera's forward axis.

## Default recommendation

Keep **`remaster_light` opt-in (`0`)** under `Graphics remaster` for now: it dramatically changes the game's sky, shadows, and atmospheric haze, and still fades back to original lighting at night. Keep **`sun_shafts` opt-in (`0`)** as an independent toggle as well until unified in-game QA across all times of day and weather states signs off on turning it on by default.

## Tests

```sh
python tools/test_remaster_light.py
python tools/test_remaster_config.py
python tools/test_remaster_still.py
```

`tools/test_remaster_light.py` compiles all `light_*.frag.glsl` shaders to Vulkan 1.3 SPIR-V (`glslangValidator` or `glslc`) and builds a standalone C harness that `#include`s `runtime/nvn/vulkan/light.inc` directly to verify sun projection (standard-Z, reverse-Z, handheld/DRS partial viewport), time-of-day/weather/indoor envelopes, `CEUS_SUN_SHAFTS*` overrides, `CEUS_LIGHT_DEBUG=7` push-constant packing, and exact zero-effect when disabled.
