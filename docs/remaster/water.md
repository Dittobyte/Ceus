---
title: Painted water
---

# Painted water

In Graphics, enable **Graphics remaster** and set **Water** to **Painted**. The effect is experimental and can show visual faults. Start the game with it enabled to get movement rings and tracked contacts. Switching it on during play can leave those two effects unavailable until the next start. Switching back restores the original water.

The shader changes how the surface looks. It keeps the mesh, waves, depth test and gameplay. Waterfalls keep their original shading. Splash particles and distant scenery can also use separate effects.

Along Prelude Beach and the coasts of the Obsidian Fieldlands and Cobalt Coastlands, waves of foam roll toward shore. Their color follows Water vibrance. The outer lines fade over deeper water and when you look along the surface. The swell is part of layer 2 and has no separate switch. Rivers, ponds, lakes and swamps keep their usual painted water.

In `ceus.ini`, the two switches are `remaster` (default 0) and `remaster_water` (default 1). Both must be 1 for painted water. Set `remaster_water = 0` to keep the other remaster options active and use the original water.

**Water vibrance** adjusts the saturation of the shallow and deep colours in 5% steps from 0% to 200%. The default is 70%. 100% shows the area colours unchanged. At 0% the water tint turns grey, but the bed, sky and reflections still contribute their own colours. The setting is saved as `remaster_water_vibrance = 70` in `ceus.ini`.

## Try one layer

Run these commands in PowerShell from the Ceus checkout with a Vulkan build and the game installed. Use the path to your own build if it differs.

```powershell
$env:CEUS_REMASTER_DIR = (Resolve-Path .\runtime\remaster).Path
$env:CEUS_REMASTER_DEBUG = '0'
$env:CEUS_REMASTER_LAYERS = '6'
.\build\remaster\Ceus.exe --play
```

With painted water enabled, this shows depth colour and foam. The developer folder contains [areas.ini](../../runtime/remaster/areas.ini) and the [shaders](../../runtime/remaster/shaders). Save a change there to reload it. From the checkout, `CEUS_DEV=1` also enables developer mode. The explicit folder takes priority.

Environment overrides last until you remove them and restart. To change layers and views while playing, omit those overrides and edit the existing section in [areas.ini](areas.md).

```ini
[debug]
mode = 0
layers = 254
```

## Choose effects

Add the values for the effects you want. The seven standard layers give 254 or `0xFE`, which also enables procedural riverbed pebbles and shallow water clarity. Add bit 0 (`+1`, giving `255` or `0xFF`) to suppress riverbed pebbles and shallow clarity while keeping all other layers active for an instant before/after comparison. Zero shows a flat, opaque intermediate colour with the scene lighting and fog. To disable the replacement, change Water in Graphics.

| Layer | Value | What to look for |
| --- | ---: | --- |
| 0 | 1 | Kill switch: when set (for example `layers = 255` or `CEUS_REMASTER_LAYERS=255`), suppresses procedural riverbed pebbles, curved-dome caustics and shallow water clarity while keeping every other layer unchanged. |
| 1 | 2 | The bed shows through at the edge. Colour and opacity change together with vertical depth. |
| 2 | 4 | A thin white edge follows the bank. Broken lines of foam roll in towards it. Rocks and wading bodies get a stronger white collar. |
| 3 | 8 | Glints gather towards the sun. The flow map moves strokes along the current. |
| 4 | 16 | Large soft patches shift between cooler and warmer colours. |
| 5 | 32 | Look along the water to see more of the sky and reflected scenery. |
| 6 | 64 | A moving body leaves expanding rings that tilt reflections. |
| 7 | 128 | Small patches of warm light and sharpened caustic filaments move over the bed in sunny shallows, paired with layered riverbed pebbles when layer 1 is enabled and bit 0 is clear. |

For a step-by-step comparison use 2, 6, 14, 30, 62, 190 and 254. Toggle `254` vs `255` (`CEUS_REMASTER_LAYERS=254` vs `255`) for an exact before/after riverbed pebble comparison. See [Comparing remaster captures](shots.md) for repeatable captures.

## Riverbed pebbles, refracted caustics and shallow clarity

In clear shallow water (`0.02 m` to `2.2 m` depth, pixel footprint `px < 0.14 m`), the full painted water shader evaluates a 2-layer procedural rounded Voronoi riverbed directly on the reconstructed world riverbed position `bed`, smoothly refraction-warped by the surface wave normal (`n.xz * min(depth, 0.6) * 0.14`):

- **Layer 1 (Cobbles)** and **Layer 2 (Fine gravel / small pebbles)** form oval, water-worn 3D pebble domes with convex normal shading, dark wet-sand crevice occlusion, natural river-bar density patches, subtle wet-stone sunlit sheen, and occasional mossy cobble crowns. Layer 2 skips pixels already covered by a cobble crown and fades out smoothly with distance (`px`) so distant water has zero shimmer or aliasing.
- **Refracted underwater caustics** project sharpened dancing caustic filaments along the sun direction and bend them across the curved pebble domes (`pb.normal.xz`). Caustics follow `sunAtBed` (cloud shadows + cascaded shadow map), sun elevation, and sun radiance so they disappear cleanly in deep shade and at night. Under `CEUS_REMASTER_STILL=1`, water time freezes cleanly at `t = 0` so ripples, refraction, and caustic filaments are 100% deterministic.
- **Strict silhouette and object guards** suppress riverbed pebbles on steep underwater walls (`steep`), piers/bridges/boats/boulders (`pigment - depth` and reverse depth-discontinuity guards), foreground depth silhouettes, and the full interior and collar of every tracked wading player or Pokémon (`signedBody`), so pebbles never project onto characters or structures.
- **Shallow water clarity** lowers mid-angle turbidity in shallow water (`depth < 1.45 m`) while preserving grazing-angle sky/scene reflections (`eye.y <= 0.08`), shoreline contact foam, and deep-water richness (`depth >= 1.45 m`).

### Biome mineral palettes

| Area | Riverbed stone & sand character | Mossy cobbles |
| --- | --- | --- |
| Default, Fieldlands and Village | Cool wet river slate, warm buff sandstone and pale quartz cobbles over wet river sand (more open coastal sand on Prelude Beach) | Moderate |
| Mirelands | Warm dark umber, olive-ochre and buff cobbles nestled in dark marsh silt | High |
| Coastlands | Bright sunlit coastal sand with smooth sea-pebble and bleached shell/quartz clusters | Low |
| Highlands | Canyon ochre/russet sandstone and cool mountain slate cobbles | Low |
| Icelands | Cold glacier blue-grey slate, pale granite and icy quartz river stones | Minimal |

## Starting colours and scale

[areas.ini](../../runtime/remaster/areas.ini) supplies the colours, opacities and effect sizes. The half depth is the vertical distance where the colour is halfway between shallow and deep.

| Area | Shallow | Deep | Foam | Half depth | Shore opacity | Deep opacity | Bed light |
| --- | --- | --- | --- | ---: | ---: | ---: | ---: |
| Default and Fieldlands | `#35dac1` | `#124f83` | `#f4fffc` | 1.05 m | 0.30 | 0.98 | 0.78 |
| Coastlands | `#35dac1` | `#124f83` | `#f4fffc` | 1.15 m | 0.22 | 0.98 | 0.82 |
| Village including Prelude Beach | `#65c0b7` | `#124f83` | `#f4fffc` | 0.95 m | 0.19 | 0.98 | 0.80 |
| Mirelands | `#a9ad4a` | `#23301a` | `#eef0c8` | 0.40 m | 0.34 | 0.97 | 0.65 |
| Highlands | `#8fb4bd` | `#16243f` | `#ffffff` | 0.92 m | 0.19 | 0.98 | 0.80 |
| Icelands | `#8fb4bd` | `#16243f` | `#ffffff` | 0.80 m | 0.20 | 0.98 | 0.72 |

Every area starts with a 9 cm contact edge, 1.2 m of outer foam at strength 0.6, broad patches at 5.6 m, bed pattern scale 5.4 m, reflection strength 0.89 and glints at 1. The village uses a paler lagoon colour to keep sand and river cobbles visible in strong light.

The contact edge fades through the last centimetre of water. Two broken lines roll towards the shore at about 7.5 cm per second. Their reach varies with the slope. They fade at abrupt depth changes, where the shader cannot reliably estimate distance to shore. Tracked bodies get a short arc and retain 55% of the solid contact foam between breaks.

Each ring travels 1.8 m in 1.4 seconds. Up to eight contacts and eight rings can appear at once. Glints skip adjacent rows and fade as the camera footprint grows. Shallow patches use 17% of the full variation so the whole beach stays close to its starting colour while the lines on the bed move.

## Tune another area

Start with the developer folder enabled and both debug environment variables unset. Keep the camera fixed so you can compare the same part of the bank as you save changes.

1. In the existing `[debug]` section, set `mode = 3`. Check where the bed falls away. Switch back to `mode = 0` and set `layers = 2` to judge the colour alone.
2. Edit the existing area section. For example, try the following values in the Coastlands. A smaller half depth brings the deep blue closer to shore. Lower shore opacity exposes more of the bed.

   ```ini
   [coastlands]
   shallow = #65c0b7
   half_depth = 0.85
   shore_opacity = 0.24
   ```

3. Use `layers = 6` to set `foam_width` for the white edge, then `outer_foam_width` and `outer_foam_strength` for the incoming lines. Check a gently sloping bank and a steep rock. Use `layers = 30` to tune glints and patches, then `layers = 62` for the low-angle reflection.
4. Restore `layers = 254`. Watch the same view for at least 12 seconds to catch changes in the patches and bed light. Turn the camera and walk along the edge to check rings and contact foam.

Remove the example lines to inherit the default again. See [Change the water colours](areas.md) for all parameter names, ranges and file rules.

## Inspect the inputs

Set `mode` or `CEUS_REMASTER_DEBUG` to one of these numbers.

| Mode | View |
| ---: | --- |
| 0 | Painted water with the selected layers |
| 1 | Solid pink where Ceus recognizes water, including the waterfall sheets used for diagnostics |
| 2 | Alternating black and white stripes, each one metre wide along the world X axis |
| 3 | Vertical depth from black at the edge to white at three metres |
| 4 | Estimated distance to the bank or nearest contact, from black at contact to white at one metre |
| 5 | World-space reflection normal encoded as RGB |
| 6 | Reflected colour alone |

## Shader options and limits

Ceus supplies `REMASTER_VARIANT` for each recognized program and expands the single include in [water.frag.glsl](../../runtime/remaster/shaders/water.frag.glsl). The layer mask is evaluated at draw time. No shader rebuild is needed to change it.

The normal path is the default on every device. To try the cheaper path on a handheld or a slower GPU, put this line at the top of the developer copy of [common.glsl](../../runtime/remaster/shaders/common.glsl) and save it.

```glsl
#define WATER_FAST
```

This selects a smaller noise calculation, fewer detail samples and simpler reflection ripples. It skips the extra smoothing across underwater ledges, skips procedural riverbed pebbles and shallow clarity, and relies on the shadow already in the bed colour. Remove the line to restore full detail. Ceus does not automatically detect a handheld. To compile without riverbed pebbles while keeping full-quality reflections and ledge smoothing, define `WATER_NO_PEBBLES` instead, or toggle bit 0 at runtime (`CEUS_REMASTER_LAYERS=255`).

Reflections use a scene reflection where available and the environment cube elsewhere. The cube cannot show every nearby object. The scene colour copy is lower resolution than the final view, so thin contacts can lose detail. On surfaces without a scene copy, bed light is an additive approximation. In the distance fine foam and glints fade out and the surface blends towards the original material colour.

The depth view measures the vertical distance from the surface to the visible point on the bed along the camera ray. Tilting the camera can reveal a different point on a slope. The full shader samples 12 nearby depths to soften sudden drops and blend thin submerged objects towards the surrounding water colour. Foam and the projected light pattern still use the original depth. Reflections fade towards the bank so wet sand shows between waves. Very flat banks can show fine dots in the contact line. Steep submerged faces can still look turquoise at some angles.

### Full-resolution depth

Painted water captures depth at the scene's render resolution just before the first water surface each frame. Only painted surfaces sample this copy. Scene colour and other shaders keep their usual inputs. Unsupported depth targets and allocation failures fall back to the regular depth texture. Turning painted water off stops the copies and releases the extra image after the GPU finishes using it.

Start Ceus with `CEUS_REMASTER_DEPTH=0` to compare against the regular low-resolution depth texture. Restart with the variable unset or set to `1` for the default. Compare the edges of submerged posts in debug mode 3 from the same camera position. With `CEUS_GPUPROF_AT` set to a comma-separated list of frame numbers, the `remaster water depth` row reports the time to end the pass, synchronize and copy the image.

### Check depth sampling

The sampler can round a coordinate to a texel centre while the shader still computes its weights from the previous pair of texels. A tiny change in camera angle can then move the depth lookup by a whole texel. Dividing that depth difference by the slope of a flat bank magnifies the error in the foam. To keep the two calculations in step, `gatherBed` chooses the neighbours and weights in texel space, then asks the GPU for the four values at their shared corner.

For a matching full-resolution depth copy, use the actual fragment centre and depth. Reconstruct the surface point and pixel footprint from the camera ray at the height supplied by the wave mesh. This avoids subtracting two large interpolated world coordinates to find a tiny change in slope. Scaled copies and offset viewports keep the original projection and use the same rule for sampling neighbours. No previous frame is blended in.

Run the [depth sampling test](../../tools/test_water_depth.py) from the checkout on a machine with Python, ModernGL and a standalone OpenGL 4.3 context.

```powershell
python tools/test_water_depth.py
```

The test takes no options. It runs the shader's actual depth lookup on a sloped texture at 771 offsets around a texel centre. It prints the largest error and fails if any sample differs from the expected slope by 0.0001 or more. It needs no game files. Check camera motion and shoreline geometry separately in the game.

Run the [riverbed pebble and caustic test](../../tools/test_water_pebbles.py) to validate offline Vulkan 1.3 SPIR-V compilation across all 11 water shader variants (`full`, `WATER_FAST`, `WATER_NO_PEBBLES`, and `REMASTER_STILL=1`), the 22-case silhouette/depth/steep/body/distance guard matrix, 2-layer dome normals and crevice AO across all 5 biome palettes, `t = 0` caustic determinism, and the bit-0 layer kill switch.

```powershell
python tools/test_water_pebbles.py
```

## Measurements and test coverage

At Prelude Beach on a Radeon RX 9060 XT, the interval covering the preceding depth pass and the two water draws averaged 0.568 ms with the 480 × 270 depth copy and 0.607 ms with the 1920 × 1080 copy. The increase averaged 0.040 ms across 16 paired frames. These timings compare the depth options during tuning. They include work outside the water shader and exclude the rest of the frame.

In a separate 1080p test with full depth, the two water draws averaged 0.565 ms before adding the incoming foam lines and new bed pattern. With 1.2 m of outer foam, strength 0.6 and bed light 0.6, they averaged 0.740 ms before the sampling fix and 0.779 ms afterwards. Each figure covers 16 samples from the same camera position. Water coverage, hardware and resolution affect the cost.

Procedural riverbed pebbles and sharpened refracted caustics use **0 extra texture VRAM** and **0 extra texture fetches** (reusing the existing `sceneColor`, `sceneDepth`, cloud map and cascaded shadow map lookup). Because distant water (`px >= 0.14 m`), deep water (`depth >= 2.2 m`), opaque foam, `WATER_FAST`, and `layers = 255` early-exit before Voronoi evaluation, the extra ALU cost is limited to visible shallow water pixels (estimated ~0.25–0.35 ms on shallow river scenes at 1080p).

During a slow 30 FPS turn, the estimated frame-to-frame jitter in the worst measured foam patch fell from 2.53 to 0.31 pixels RMS. The two patches of light on the bed measured 0.09 and 0.12 pixels after the fix. Fast turns and thin banks can still show some movement. The estimates include changes in the shape of moving foam.

All 11 shader variants passed offline Vulkan 1.3 compilation and SPIR-V validation across full, `WATER_FAST`, `WATER_NO_PEBBLES`, and `REMASTER_STILL=1` configurations (55 combinations). Game captures covered Prelude Beach, the Fieldlands coast and river mouth, and the Coastlands shore and lagoon. Rain was visible during the weather override. Setting the clock to night changed the shadows but left the scene bright. The current direction and reflection fallback were checked with synthetic inputs.
