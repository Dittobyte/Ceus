---
title: Painted water
---

# Painted water

In **Settings > Remaster**, enable **Graphics remaster** and set **Water** to **Painted**. The effect is experimental and can show visual faults. Start the game with it enabled to get movement rings and tracked contacts. Switching it on during play can leave those two effects unavailable until the next start. Switching back restores the original water.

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

Add the values for the effects you want. All seven give 254 or `0xFE`. Zero shows a flat, opaque intermediate colour with the scene lighting and fog. To disable the replacement, change Water in Remaster.

| Layer | Value | What to look for |
| --- | ---: | --- |
| 1 | 2 | The bed shows through at the edge. Colour and opacity change together with vertical depth. |
| 2 | 4 | A thin white edge follows the bank. Broken lines of foam roll in towards it. Rocks and wading bodies get a stronger white collar. |
| 3 | 8 | Glints gather towards the sun. The flow map moves strokes along the current. |
| 4 | 16 | Large soft patches shift between cooler and warmer colours. |
| 5 | 32 | Look along the water to see more of the sky and reflected scenery. |
| 6 | 64 | A moving body leaves expanding rings that tilt reflections. |
| 7 | 128 | Small patches of warm light move over the bed in sunny shallows. The pattern fades out before the foam begins. Enable layer 1 to see through the surface. |

For a step-by-step comparison use 2, 6, 14, 30, 62, 190 and 254. This shows the bed light before adding movement. See [Comparing remaster captures](shots.md) for repeatable captures.

## Starting colours and scale

[areas.ini](../../runtime/remaster/areas.ini) supplies the colours, opacities and effect sizes. The half depth is the vertical distance where the colour is halfway between shallow and deep.

| Area | Shallow | Deep | Foam | Half depth | Shore opacity | Deep opacity |
| --- | --- | --- | --- | ---: | ---: | ---: |
| Default, Fieldlands and Coastlands | `#35dac1` | `#124f83` | `#f4fffc` | 1.05 m | 0.30 | 0.98 |
| Village including Prelude Beach | `#65c0b7` | `#124f83` | `#f4fffc` | 0.85 m | 0.24 | 0.98 |
| Mirelands | `#a9ad4a` | `#23301a` | `#eef0c8` | 0.40 m | 0.42 | 0.97 |
| Highlands and Icelands | `#8fb4bd` | `#16243f` | `#ffffff` | 0.80 m | 0.24 | 0.98 |

Every area starts with a 9 cm contact edge, 1.2 m of outer foam at strength 0.6, broad patches at 5.6 m, bed pattern scale 5.4 m, reflection strength 0.89, glints at 1 and bed light at 0.6. The village uses a paler lagoon colour to keep the sand visible in strong light.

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

This selects a smaller noise calculation, fewer detail samples and simpler reflection ripples. It skips the extra smoothing across underwater ledges and relies on the shadow already in the bed colour. Remove the line to restore full detail. Ceus does not automatically detect a handheld.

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

## Measurements and test coverage

At Prelude Beach on a Radeon RX 9060 XT, the interval covering the preceding depth pass and the two water draws averaged 0.568 ms with the 480 × 270 depth copy and 0.607 ms with the 1920 × 1080 copy. The increase averaged 0.040 ms across 16 paired frames. These timings compare the depth options during tuning. They include work outside the water shader and exclude the rest of the frame.

In a separate 1080p test with full depth, the two water draws averaged 0.565 ms before adding the incoming foam lines and new bed pattern. With 1.2 m of outer foam, strength 0.6 and bed light 0.6, they averaged 0.740 ms before the sampling fix and 0.779 ms afterwards. Each figure covers 16 samples from the same camera position. Water coverage, hardware and resolution affect the cost.

During a slow 30 FPS turn, the estimated frame-to-frame jitter in the worst measured foam patch fell from 2.53 to 0.31 pixels RMS. The two patches of light on the bed measured 0.09 and 0.12 pixels after the fix. Fast turns and thin banks can still show some movement. The estimates include changes in the shape of moving foam.

All 11 shader variants passed offline Vulkan 1.3 compilation and SPIR-V validation at both quality levels. Game captures covered Prelude Beach, the Fieldlands coast and river mouth, and the Coastlands shore and lagoon. Rain was visible during the weather override. Setting the clock to night changed the shadows but left the scene bright. The current direction and reflection fallback were checked with synthetic inputs.
