---
title: Painted grass
---

# Painted grass

## Player controls

In the game, open **Settings > Graphics**. Turn on **Graphics remaster**
and choose **Grass > Painted**. The eight controls below Grass take effect
during play. The launcher has only the main switch. It keeps your in-game
choices when saving. Use numbers without units in the file.

| Setting | Key in `ceus.ini` | Default | Range and step | Effect |
| --- | --- | --- | --- | --- |
| Wind | `remaster_grass_wind` | 0.3x | 0–2 by 0.05 | Controls bending and moving highlights. |
| Gust size | `remaster_grass_gust` | 1750 cm | 300–2000 by 50 | Sets the width of each gust. |
| Gust speed | `remaster_grass_speed` | 72 cm/s | 0–300 by 2 | Sets how fast gusts cross the grass. |
| Grass distance | `remaster_grass_distance` | 32 m | 8–36 by 1 | Sets where blades finish fading. |
| Grass height | `remaster_grass_height` | 225% | 50–500 by 5 | Scales short grass while leaving hiding grass alone. |
| Grass color | `remaster_grass_colour` | Meadow | `fresh`, `meadow`, `late_summer`, `dry` | Sets the palette for blades and painted ground. |
| Grass vibrance | `remaster_grass_vibrance` | 100% | 0–200 by 5 | Sets the color intensity of the selected palette. |
| Painted ground | `remaster_grass_ground` | 1 | 0 or 1 | Turn this off to keep the original ground under painted blades. |
| Universal grass | `remaster_grass_universal` | 1 | 0 or 1 | Grow living painted grass blades on every grass-textured terrain surface (no bare painted lawns). Overridable via `CEUS_UNIVERSAL_GRASS=0/1`. |

Fade starts at 67% of the chosen distance. At 32 m that is 21.44 m.
The game can hide a tile sooner. Through 200%, the short grass height limit is 54 cm before
bending. Above 200%, this limit increases with the slider. Hiding grass
keeps its own height and cooler colour. Changing
gust speed affects the next step of the wind without replaying elapsed time.

The area file specifies wind and fade values at the default slider positions.
The game multiplies each by the player value divided by its default. For
example, at a distance of 16 m both fade distances are halved. The spare
components of the colour vectors carry the short height scale in `shade.w`,
the original-ground switch in `sunny.w` and wind phase in `blade_shade.w`.

Each colour preset adjusts the warmth and saturation of green pigments
while keeping their luminance. The area palette still controls frost and soil.
The `variation` values in `grass.ini` control large patches, smaller groups and
individual tufts. Blades sample the same patches as the ground before bending,
so the pattern stays in place as the wind moves the tips. Tuft variation
fades between 9 and 23 metres. Cooler patches use a smaller hue shift and
up to 11% less saturation than the rest of their palette. At zero vibrance
all three strengths are zero.

## Shader selection and mesh replacement

The [draw table](../../runtime/remaster/remaster_shaders.c) matches a vertex
and fragment pair. The first fragment texture distinguishes plants that share
that pair. Its cached upload hash is checked against the `species` table.
Kinds 1 and 2 select short and tall grass. Kind 3 keeps the original plant.
Kind 4 selects ground. Unknown texture hashes, including changed texture mods,
keep the original mesh in normal play. The Highlands and Icelands keep their
original plants while their ground layers are unmapped.

Modes 1 and 4 mark the original geometry. Mode 1 paints the plant draws pink.
Mode 4 marks short grass cyan, tall grass magenta, other known detail cards
yellow, unknown detail cards red and ground orange. The full terrain mask is
visible in this diagnostic. Normal ground shading uses the grass coverage
mask. The separate world and single-plant diagnostics mark shader variants
49, 70 and 69 yellow, magenta and red respectively.

For blades, Ceus keeps the game's first instance, instance count, patch
culling and depth state. It binds a two-sided triangle list with no vertex
streams. The vertex offset is zero. Each tuft occupies 96 vertex IDs. The
two 16-bit index lists can each address up to four tufts per plant. The current
table uses three. At low quality, or when every plant in the draw is at least
12.5 m away horizontally, the renderer submits only the reduced list. In a
mixed draw the vertex shader handles distance per tuft. Indirect draws and
transform feedback keep the original geometry.

Depth and colour share the same pair and index selection. Ceus waits for a
frame with all observed mesh pipelines ready before switching. Replaced grass
is skipped in the square D32 floating-point shadow cascade array. A depth-only
draw against the main scene still draws the blades.

### Flower movement

In painted areas, **Wind** also scales the sway of identified flowers,
ferns and other small plants. Zero removes wind motion, 0.3 applies 30%
of the game's wind amplitude, and values of 1 or more keep the full game
wind. The plants keep their own gust timing and direction. Gust speed
and size control the painted blades.

The renderer checks the shader pair and first fragment texture in the
colour and shadow passes. It binds a private copy of the vertex constants
with only the wind amplitude changed. The original mesh, shading and foot
pressure stay in use. Trees, shrubs and unknown textures keep their own
wind. To check the selection, set `CEUS_COPY_TRACE` to a frame number and
look for `[ct] flower` lines with the vertex and texture hashes and the
amplitude before and after scaling.

For a motion check, stand beside the fallen log in Prelude and let the
lighting settle. Record six seconds from a stationary camera at Wind 0,
0.3 and 1. Track a single flower head against the log. At zero the stem
should stay still. At 0.3 its travel should be smaller than at 1. Check the
same albedo in the shadow and colour draws for equal gain, and watch a
nearby shrub to confirm it still moves at zero.

### Ground shader

Ground keeps its vertex shader. The fragment file can include
`"original.glsl"` immediately after the version line. The loader supplies the
current translation as `originalGround()` so the material blending and holes
still apply. With enough sampler slots,
`REMASTER_LEAF` enables set 1 binding 25. Otherwise the shader uses procedural
leaves. The leaves are built into the executable. In developer mode the loader
reads `grass_leaf.r8` from the developer root instead, once per boot, so restart
after changing it.

## Scene data and contacts

Start the game with the graphics remaster and painted grass enabled to see
blades part around the player. Water can stay off. Switching both effects
off at startup skips the shared character observers. In that case, restart
after enabling grass to get character trails.

Grass uses the same clock, area and camera as water. Each frame can hold
16 contacts. The player and ride have priority, followed by nearby characters
that report a position. The renderer receives copies of those positions in
metres. It never moves the characters or changes where the game lets you hide.

Each trail follows the feet with a 0.19-second time constant for immediate
parting, while a 16-entry persistent trail ring buffer stamps player and ride
positions every 0.35 metres with travel direction and a 3.6-second base
recovery window. In the shader, each clump and blade rebounds with staggered
recovery timing (roughly 2.2–5.5 seconds) while ambient wind continues blowing
around the trail. Loading a map, teleporting more than four metres in one
update, or enabling `CEUS_REMASTER_STILL=1` clears the trail ring buffer. Use
debug mode 5 to check pressure while walking. The game also supplies a
displacement texture for nearby plants; persistent player trail stamps layer
on top of it so footsteps linger and rebound smoothly instead of snapping back.
Some creatures may appear only in that texture.

## Blades and wind

The [vertex shader](../../runtime/remaster/shaders/grass.vert.glsl) reads each
plant's position and scale from the game's instance list. The plant stays in
world space as the camera turns. Each tuft has four fans of 8, 5, 7 and 4
blades. Each blade uses two triangles with a root, two points at the fold
and a tip. The height coordinate is 0, 0.45 and 1 respectively.

Three or four tufts fill a sparse plant cell. For example, 36 × 36 cells
in a 16 m square with three tufts per cell give about 15.2 tufts per square
metre at full coverage. The game still selects which cells grow grass.
The shader samples the height map at each tuft and blade vertex. The
per-tuft width factor is 0.91–1.40. Short blades vary by 0.41–1.78 times
the scale derived from visible plant height. The short blade cap is 54 cm
through 200% and rises proportionally to 135 cm at 500%.
The default is 225%. Short plants spread their
roots wider and taper the outer blades from 22 to 43 cm from the plant
centre. This softens isolated plants along paths. The vertex shader has
no path mask.

Hiding grass uses a cooler palette and the original plant's height. Its
two outer tufts use 98% of the centre scale. Each shorter blade gains
55% of the difference between its tip and the tallest tip in the mesh.
This fills the band of cover around the player without adding vertices.
Within 2.25 metres of the camera, both kinds of grass gradually shorten and
narrow until the blades fold into their roots at 0.8 metres. This uses
the distance to the tuft, so turning in place leaves its size unchanged.
The lower fold receives less light. A fixed factor per blade keeps some
strokes darker as the wind moves them. The height slider changes only
short grass. None of these adjustments change where the player can hide.

The [index lists](../../runtime/remaster/grass_tuft.h) select 24 blades
per tuft up close and 13 at low quality. From 8 to 12 m, alternate blades
in each fan narrow to zero while the remaining folds widen to 1.7 times
their original width, and widen slightly further from 12 to 26 m to preserve
ground coverage and colour continuity without subpixel shimmer. High-frequency
per-blade tip flutter attenuates smoothly to zero by 14.5 m while the
coherent traveling gust wave continues to `fade_end`. At quality 0 the
reduced list is used throughout.

Blades hug terrain slopes via local height-map normals and taper down on steep
rocky banks (`slopeN.y < 0.72`) and low-scale path edges so grass neither
forms hard walls along roads nor pokes through rocks. Wind waves advance as
directional traveling gust fronts with brief calm lulls, staggered per-clump
rebound, and arc-length preserving cantilever bending (roots pinned at
`y = 0`). The G-buffer shading normal dynamically tilts with the terrain slope
and bent blade orientation so sweeping wind waves catch directional sun crests
and darker troughs, while warm rim translucency applies only to thin backlit
blade edges in linear albedo (never emission) so tree and terrain shadows
suppress the bright backlit edge and preserve cool sky-light ambient fill.

| Tufts per plant | Full vertices / triangles | Reduced vertices / triangles |
| --- | --- | --- |
| 3 | 288 / 144 | 156 / 78 |
| 4 | 384 / 192 | 208 / 104 |

### Layers

The [shared functions](../../runtime/remaster/shaders/grass_common.glsl)
use centimetres and linear RGB. Instance positions, terrain, camera and
body data use metres. The shader converts distances at the function calls.
Use bit *n* in the layer mask to switch `LAYER(n)`. For example, set
`layers = 0x37E` under `[debug]` to leave everything except wind on.

| Bit | Effect |
| --- | --- |
| 1 | Ground and blade patches at 4.8, 0.62 and 12.5 m, plus the ground leaf pattern |
| 2 | Draw the folded blades |
| 3 | One upward normal across the field. Disable to compare blade directions |
| 4 | Cool roots and warm tips. From 9 to 23 m, contrast shifts from individual blades to larger groups |
| 5 | Shared direction and height for neighbouring tufts, with a 12 cm low cut by default |
| 6 | Receive shadows. The game applies sky light, sun and fog in later passes |
| 7 | Four travelling waves drive both bending and highlights. Wider waves carry more of the light at distance. Defaults are 17.5 m gusts at 0.72 m/s |
| 8 | Part blades around feet by up to 25 cm. The game's displacement map takes priority. Missing maps or fewer than eight samples per metre use tracked bodies |
| 9 | Stagger sinking by up to 3 m over the configured range. Sink 88 cm or farther for tall blades |

The [fragment shader](../../runtime/remaster/shaders/grass.frag.glsl)
writes the interpolated colour, packed normal, material flags and object
identifier. Blades are opaque. The same positions are used when the
renderer masks out colour writes.

### Shader inputs and diagnostics

Ceus sets `REMASTER_VARIANT` for the original program and `REMASTER_VERTEX`
for the stage. `REMASTER_KIND` selects short (1) or tall (2) blades and
`REMASTER_TUFTS` sets the tuft count. `REMASTER_FLIP_X`, `REMASTER_FLIP_Y`
and `REMASTER_DEPTH_MINUS_ONE` match the draw's clip space.
`REMASTER_DEPTH=1` omits colour exports for standalone depth checks.
Normal draws use 0. Binding 24 holds the shared frame data, with the
effective plant height in metres in `debug.w`.

Use mode 1 to find grass in pink, 2 to see the black-to-white root-to-tip
gradient and 3 to check metres on the ground. Mode 4 marks short grass
cyan and tall grass magenta. Mode 5 shows pressure in red. Mode 6 shows
the travelling highlights in grey, with mid-grey for still air. These
views set the material colour before the game's lighting.

## Universal grass blades on grass-textured terrain

Many hills, meadows, and village lawns use a painted grass ground texture where
the original game placed no short-grass detail cards. With
`remaster_grass_universal = 1` (the default when Graphics remaster and Painted
grass are enabled), Ceus fills every eligible grass-textured surface across all
six outdoor areas—including Coronet Highlands (`glass02`, slot 4) and Jubilife
Village—with living painted grass blades that match the height variation,
colour, wind waves, bent-blade normals, backlit translucency, and foot trails
of normal painted grass.

- **Coverage & exclusion**: At field load, `remaster_tree_generate.c` computes
  a 1024 × 1024 coverage density map from each area's terrain grass splat
  layers (`grass` / `glass`) minus existing short-grass detail card density so
  cells already covered by original short grass are not double-drawn. Stealth
  hiding grass (plus a 1 m border), steep cliffs, terrain holes, water, dirt
  roads/gravel/sand paths, and protected camp/NPC/item sites are excluded, with
  a smooth height taper along road and rock verges.
- **Rendering**: `runtime/nvn/vulkan/lawn.inc` injects one instanced draw
  (full 24-blade tufts up to 12.5 m, widened 13-blade tufts beyond, capped at
  4,096 instances with nearest-first priority) into the main G-buffer
  and depth prepass on the first outdoor terrain or grass draw, skipping shadow
  cascades. Blade grounding evaluates exact terrain tangent planes directly
  from the published heightfield without extra height-map texture fetches.
- **Distance**: every tuft has one fixed place and a fixed rank. About 37% of
  the tufts always stand, up to the Grass distance fade. The rest thicken the
  meadow near the camera: each grows from its own foot over 6 m of approach,
  the first from 19 m and the last reaching full size at 6 m, so no ring of new
  grass appears ahead of a walking player. Quality 0 draws only the first 37%.
  `INFILL_NEAR`, `INFILL_FAR` and `GROW_SPAN` in `remaster_lawn.c` set the band.
- **Distinct tall hiding grass**: Tall stealth grass (`REMASTER_KIND == 2`)
  remains strictly separate with a darker, richer forest-emerald/teal palette
  (`tall_shade`, `tall_sunny`, `tall_blade` in `grass.ini`), taller height
  (`tall_height = 1.15`), broader blades (`1.32x` width), tighter thicket
  clustering, fuller arching tips, and deeper interior shadows so stealth
  patches stand out immediately at a glance against the surrounding meadow.
- **Switches**:
  - `remaster_grass_universal = 1` in `ceus.ini` (0 disables universal lawn
    blades while keeping original replaced grass draws).
  - `CEUS_UNIVERSAL_GRASS=0/1` overrides the setting at runtime.
  - `CEUS_UNIVERSAL_GRASS_DENSITY` (`0.25`–`1.5`, default `1.0`) scales grid
    density.
  - `CEUS_LAWN_TRACE=1` logs near/far instance counts and CPU build time every
    30 frames.
  - Debug mode 4 (`CEUS_GRASS_DEBUG=4`) colours universal lawn blades lime
    green to distinguish them from cyan original short grass, magenta tall
    hiding grass, and orange terrain.
  - `CEUS_REMASTER_STILL=1` freezes universal lawn wind and trails cleanly at
    `t = 0`.

## Ground and area colours

### Editing the colours

The executable includes [grass.ini](../../runtime/remaster/grass.ini). In a developer
build, start with `CEUS_DEV=1` to read the checkout file, or point
`CEUS_REMASTER_DIR` at the folder containing `grass.ini`. Save the file to
reload it within a quarter second of game time. Missing, empty or oversized
files (32 KiB or more) restore the embedded settings.

Keep one `[default]` section. Each area inherits any omitted or invalid key
from it. Use lowercase keys, one per line. A semicolon starts a comment.
Area changes blend over two seconds. Loading a new scene starts directly with
its own palette. Quality changes immediately.

| Section | Starting palette |
| --- | --- |
| `[default]`, `[fieldlands]` | Summer |
| `[mirelands]`, `[highlands]` | Autumn |
| `[coastlands]`, `[village]` | Spring |
| `[icelands]` | Winter |

The original palette washes out to mint under the game’s lighting. The shared
brightness and tint keep the yellow-green highlights and visible blade detail.
The Icelands use neutral tint so the frost stays cool.

For a new look, edit the three short-grass colours together in an existing
section. Each colour takes three space-separated linear RGB values from 0 to 4.
Winter uses values above 1. Start with a dark patch and a sunny patch, then
make the darkest blade a little lighter than the dark patch. Check a path edge
in sun and shade. Keep the tall palette cooler so hiding places remain clear.

```ini
[fieldlands]
shade = .056 .279 .100
sunny = .230 .773 .151
blade_shade = .061 .284 .099
```

| Key | Meaning | Range |
| --- | --- | --- |
| `albedo` | Shared brightness multiplier for the game’s deferred lighting | 0–2 |
| `tint` | Linear RGB multipliers applied to all six colours after brightness | 0–4 each |
| `ground_red` | Red multiplier for the darkest ground patches | 0–2 |
| `shade`, `sunny` | Dark and light ground patches | RGB |
| `blade_shade` | Short blades in dark patches | RGB |
| `tall_shade`, `tall_sunny`, `tall_blade` | Tall equivalents in the same order | RGB |
| `tall_height` | Multiplier on the tall plant height | 0.1–4 |
| `width` | Blade width multiplier | 0.1–4 |
| `heading` | Wind direction in degrees from +X towards +Z | −360–360 |
| `strength` | Wind and moving highlights | 0–2 |
| `speed` | Gust travel in cm/s (`CEUS_GRASS_WIND_SPEED` override) | 0–1000 |
| `gust_size` | Gust length in cm | 1–10000 |
| `bend` | Wind bend amplitude multiplier (`CEUS_GRASS_BEND` override) | 0–3 |
| `translucency` | Warm backlit thin-edge translucency strength (`CEUS_GRASS_TRANSLUCENCY` override) | 0–2 |
| `low_cut` | Height reduction in low groups, cm | 0–100 |
| `press` | Maximum sideways push from feet, cm | 0–100 |
| `fade_start`, `fade_end` | Sinking starts and finishes at these distances in metres. Start must be smaller. The game can cull plants sooner. | 0–199 and 1–200 |
| `quality` | Reduced detail or normal detail | 0 or 1 |

The external `[debug]` section accepts `mode` (0 normal, 1 pink plants,
2 height, 3 metre grid, 4 draw colours, 5 foot pressure, 6 wind light)
and `layers` (decimal or hexadecimal, bit *n* for layer *n*, all nine
enabled with `0x3FE`). `CEUS_GRASS_DEBUG` and `CEUS_GRASS_LAYERS` override
these keys. The executable ignores the embedded debug section.

### Terrain and leaves

The ground shader runs the original material first. It reads the fraction
covered by grass, keeps the original colour up to 15% coverage and blends
to the painted colour by 95%. It recognises specific terrain materials in
the Fieldlands, Mirelands, Coastlands, Highlands (`glass02`, slot 4) and village.
Other materials, including the Icelands terrain, keep their original colours. The terrain
keeps its own normals and material flags. Switching off layer 6 clears shadow
reception where grass covers most of a pixel. The game lights both surfaces,
so a slope can receive different light from an upright blade.

The leaf painting repeats every four metres. `make` builds
`runtime/remaster/grass_leaf.r8` into the executable. Developer mode reads
`grass_leaf.r8` once at startup from the same folder as `grass.ini`. Restart
after replacing it and look for `[remaster] grass_leaf.r8 ready` in the log.
If the graphics card has too few texture slots, the shader draws small fans by
formula, or uses their average brightness at low quality.
To pack your own 1024 × 1024 greyscale image, install Python 3 and Pillow
9.1 or newer, then run from the checkout root

```sh
python tools/remaster/pack_grass_leaf.py grass-ground.jpg runtime/remaster/grass_leaf.r8
```

The two arguments are the source and destination. The command overwrites
the destination and prints its size. `-h` shows help. The file contains
11 tightly packed R8 images, largest first, with no header. The first level
keeps the decoded pixels and the rest use box filtering down to 1 × 1.
The shader converts the sampled grey to linear light.

### Offline checks

Run these from the repository root. Neither needs game files or arguments.

```sh
python tools/test_remaster_grass_config.py
python tools/test_remaster_grass_ground.py
python tools/test_remaster_grass_motion.py
python tools/test_remaster_lawn.py
```

The first uses Python 3 and Clang (or `CC`) to compile the C reader in a
temporary directory and test overrides, reload, blending and invalid input.
The second uses Python 3, ModernGL and an OpenGL 4.3 driver. It checks
synthetic terrain weights, material alpha and the lit base colour with a
neutral leaf and tip tint disabled. The third verifies the persistent trail
ring buffer in C plus GPU shader checks for arc-length preserving wind waves,
bent-blade octahedral normals, shadow-suppressed backlit translucency, and
staggered clump rebound. All three print a summary on success.
These checks do not measure in-game lighting, performance or actual map coverage.

## Settings and testing

In the game under **Settings > Graphics**, turn on the master switch and choose **Grass > Painted**.
Choose **Original** to keep the original grass while leaving the water choice alone.
In `ceus.ini`,
`remaster_grass = 1` is the default. It takes effect only with `remaster = 1`.
The master defaults to 0. Turning it off preserves both choices.

Run `python tools/test_settings.py`, `python tools/test_settings_api.py` and
`python tools/test_remaster_config.py` from the repository root with Python and
Clang on PATH. These tests use temporary settings and need no game data. They
check parsing, saving, disabled rows and independent changes to grass and water.
See [Grass comparisons](shots.md#grass-comparisons) for capture instructions.

For a repeatable path edge on the early beach tutorial save, start at
(417.975, 60.596, 644.935) and push the left stick up for 88 ticks at 30 FPS.
Wait four seconds. In the test run the player stopped at (431.350, 60.666, 639.998).
The patch beside the fallen log at (441, 60.796, 642) has short grass and flowers.
The colour test marked the grass cyan and left the flowers unchanged.

At 12:30 with weather 2, compare heights of 100%, 150% and 200% beside the
log and at the path. Keep the camera fixed and the painted ground enabled.
Then turn off the painted ground at the same height. The three heights
raised the visible tips around the ankles and flowers. The centre of the
path stayed clear in all three views. In the running test the camera
switched to a story scene near (459.507, 60.435, 636.991). Stop before
that point when checking the grass for sudden changes.

### Hiding grass measurements

The test used a dense patch in the Obsidian Fieldlands at (274, 54.484, 189)
in clear weather at 12:30. The game ran at 1920 by 1080 on a Radeon RX 9060 XT
with painted water off, Meadow colours, 225% short grass height, 0.3x wind
and painted ground on. Each original run switched only Grass to Original.

| FPS | Grass | GPU ms/frame | Mean frame gap (ms) | 95th percentile (ms) | Working set (MiB) | Largest gap in first second of grass (ms) |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 30 | Original | 4.10 | 33.332 | 34 | 4443 | 36 |
| 30 | Painted | 4.50 | 33.336 | 34 | 4509 | 35 |
| 60 | Original | 3.69 | 16.666 | 17 | 4408 | 20 |
| 60 | Painted | 3.94 | 16.668 | 17 | 4409 | 21 |

Each row covers four full GPU reporting intervals and 280 or 560 frame gaps
before capture. At 60 FPS the hidden window recorded zero window frames, so
we divided the GPU total by the 120 game frames between reports. The first
second starts at the first grass pipeline in the log. It includes loading
work and does not isolate shader compilation. The working set covers the
whole process. For painted grass at 60 FPS we took the median of four
working set samples in a separate run at the same position. The other rows
use a single sample 60 frames before capture. These short runs cannot
establish a memory cost for grass alone.

### Wind during capture

With the [capture clock](shots.md#wind-timing-in-recordings), 420 frames
advanced the wind by seven seconds at 60 FPS. In normal play, 600 updates
at 30 FPS and 1,200 at 60 FPS each advanced it by 20 seconds to the nearest
millisecond. These measurements use the wind update's elapsed time.

At the fallen log, frames 1802 and 1803 had the same camera and player
positions. In these uncompressed 1080p images the mean absolute RGB
change on a 0 to 255 scale was 0.236 with original grass and 0.345 with
painted grass. In a 420 by 90 grass patch at (175, 640), the changes were
1.171 and 0.966. This measures one stationary pair.

Over the first 120 frames at 60 FPS, the centre of the nearest yellow
flower moved a median of 0.211 pixels per frame with original grass and
0.080 with painted grass at wind 0.30. We tracked the yellow pixels in
a 96 by 78 patch at (830, 908). Wind phase can differ between runs.
