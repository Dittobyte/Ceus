---
title: Painted trees and flowers
---

# Painted trees and flowers

This experimental Vulkan path reads artist-made meshes. The ordinary trees
have no mesh files. They are [grown from a seed](tree-generator.md) while an
area loads. Draw matching covers 34 scenery tree and shrub families and five
solid timber models. The six outdoor maps contain 32 of these families. Two additional shrubs occur in separate map layouts. Harvests, hidden encounters,
story trees and collision stay under the game's control. Missing models keep
the original draw. Model and shader changes take effect after restarting Ceus.

## Controls

To try the trees, enable Graphics remaster and choose Painted under Trees.
The tree switch defaults to Original. The developer flower hook is off.
It requires a separate flower asset set and has no menu entry in this build.

```ini
remaster = 1
remaster_trees = 1
remaster_flowers = 0
remaster_tree_density = 100
remaster_tree_sway = 100
remaster_debris_amount = 100
remaster_undergrowth_amount = 100
remaster_undergrowth_distance = 12
remaster_falling_leaves = 1
remaster_particles = 100
```

Tree density ranges from 100 to 160 percent and takes effect at restart.
100 keeps the original placement. Each area stops at its last validated
site, so the actual increase can be smaller. Each new tree is added through
the game's normal placement file, including its trunk collision. Mods that
replace a required archive take priority. Changes stay in memory.

The Logs and rocks slider ranges from 0 to 200 percent, with 100 as the default.
Small pieces change immediately and can be walked through. Large pieces
are solid and change at restart. At 0 the original scenery placement table
is left untouched. See [Tree placement](tree-placement.md) for site limits.

With both painted grass and trees enabled, Undergrowth controls shrubs and
tufts from 0 to 200 percent. Distance from trees sets the radius around
trunks from 2 to 20 metres. Both controls update while playing. At the default
100 percent and 12 metres, plants cluster within 6 metres of a trunk. Smaller
plants become sparser over the next 6 metres. They do not change collision.

Falling leaves belong to the [Ambient particles](particles.md) slider. They need
painted trees. At 0 percent no leaves fall. Set `remaster_falling_leaves` to 0
to stop only the leaves and keep the other particles.

## Artist files

The shipped tree assets live in `painted` beside the executable or in the
app resources. Development builds also search `runtime/remaster/painted`
in the source checkout. Flower files default to `runtime/remaster`.
`CEUS_TREE_MODELS` and `CEUS_FLOWER_MODELS` override the roots containing
`trees/` and `flowers/`. Use one `name.cvm` per model, plus `leaf.rgba`
in the same directory. The latter is two little-endian unsigned 32-bit integers
(width and height, each 1 to 4096), then exactly width × height linear RGBA8
pixels with straight alpha, top row first. The renderer builds the mip chain.
Trees also require `trees/leaf_nrm.rgba` in the same format and UV layout.
Supply opaque tangent normals with positive X toward increasing U and positive
Y down the sheet. Encode signed XYZ as linear RGB, with (128,128,255) flat.
The shader normalizes the filtered result. Missing textures keep originals.

`CEUS_TREE_LOOK` selects the directory with `trees.ini` and
`shaders/tree.vert.glsl`, `tree.frag.glsl`, `tree_common.glsl` and
`vegetation_light.glsl` under `shaders/`. `CEUS_FLOWER_LOOK` does the same
for `flowers.ini` and the flower shaders. Both use the tree lighting include.

CVM1 stores little-endian data without padding. The file starts with ASCII
`CVM1`, then three unsigned 32-bit integers giving the level count (1 to 4),
vertex stride (64) and a reserved zero. For each level write four unsigned
32-bit counts for vertices, wood indices, filler indices and leaf indices.
Then write that level's vertices followed by the three ranges of unsigned
16-bit indices, local to this level. Each range is a triangle list. Up to
65,535 vertices per level and 32 MiB per file are supported.

Each vertex has 16 floats. Use meters, Y up and a local origin at the root.
Write XYZ position, XYZ spray root or filler centre, UV, tip weight, palette
number, XYZ outward normal, two random values and role (0 wood, 1 filler,
2 leaf). Wood UV measures distance around and up the trunk in meters.
Filler uses horizontal and vertical radii in place of the random values.
All indices in a range must point to vertices with its own role. Flowers
use the same ranges for stem, filler and cutout petals.

## Look and distance

Each INI has a `[default]` section and optional overrides named
`[fieldlands]`, `[mirelands]`, `[coastlands]`, `[highlands]`, `[icelands]`
and `[village]`. Use four space-separated floats per entry. The palette
keys are deep, middle, bright and wood with suffixes 0 through 7. The
remaining keys are sun, sky, fog, wind and numbered look vectors.

`look29 = 35 80 140 .10` sets tree distances in meters and the full blend
width as a fraction of each distance. The first crossfade runs from 33.25 to
36.75 meters. Color and main depth use complementary coverage. Tree shadows
use a single level. Trees grown from a seed have their own distances. Near trees cast shadows from wood and alpha-tested leaf
cards, with solid filler used for distant trees or crowns without cards.

The trees use a fixed green shade for oak and fir. The first value of
`look13 = 0 .72 .77 .64` is reserved for runtime undergrowth bush wind shake
gain (populated by `remaster_veg_frame`). The second and third
values control bark and leaf relief. Use zero to disable either. The bark
normal flattens at grazing angles and where the pixel footprint is wider
than the groove. Leaf detail eases out with distance and mip level. The fourth
value controls the fraction of close oak sprays omitted from shadows.
The game lights trees without additive fill at every hour.

## Weather-reactive wind sway and bush shake

Painted trees and undergrowth bushes share a 3-tier procedural wind sway system
in `tree.vert.glsl` driven by coherent world-space traveling gusts
(`treeGust`) and calm lulls synced with the grass field:

1. **Tier 1 — Trunk and crown cantilever bend** (all roles: wood, filler, leaf
   cards, and cast shadows in `REMASTER_PASS == 1`): strictly pinned for
   `localPos.y <= 0` so trunks never slide off game colliders, bending along a
   `pow(clamp(localPos.y / 16.0, 0.0, 1.0), 2.0)` cantilever with
   arc-length-preserving vertical drop (`L * (cos(theta) - 1)`). Scenery props
   (logs, stumps, rocks with `world[1].w < 0`) never sway.
2. **Tier 2 — Secondary branch and bough flex** (all roles and passes): radial
   distance `length(localPos.xz)` drives smooth out-of-phase horizontal flex
   and vertical limb bobbing gated above the trunk root.
3. **Tier 3 — Leaf spray flutter and undergrowth bush shake**: leaf cards
   (`role == 2`) flutter with gust-synced multi-harmonic motion and calm lulls;
   `UNDERGROWTH` shrubs and tufts stay pinned at `localPos.y <= 0` while adding
   gust-synced lean and storm leaf rustle on top of meadow displacement and
   actor contact pushing.

Every clock in the shader starts over after 100 whole turns. A speed is therefore
always a multiple of 0.01 and goes through `turned()`, or the trees jolt each time
a clock starts over.

### Big trees are stiff

Each tree has one stiffness from its height in the world: the highest point of the
whole model times the scale of its place. Trunk thickness is not used, because all
seeded trunks are held within 0.52 m. Up to 6 m the stiffness is 0 and the tree
moves as `sway` says. From 20 m on it is 1 and the wood looks still, with a slow,
small stir at the ends of the leaf sprays. Between the two it follows a smoothstep,
so there are no size classes.

`remaster_tree_stiffness` works it out and `veg_stiffen` in `vegetation.inc` puts it
in the last cell of the instance matrix. Wood, filler, leaf cards, cast shadows and
all detail levels read that one number, so no part can come loose from another.
Falling leaves start at the resting crown and do not follow the sway. Undergrowth
plants have their own shake and are not affected.

Movement to each side of the middle, at the trunk top, the wood of a bough at half
height, and the leaf card at its end (Tree sway 100%):

| Tree height | Before, sunny | Now, sunny | Now, rainstorm |
| :--- | :--- | :--- | :--- |
| 8 m (young) | 6, 16, 17 cm | 6, 15, 16 cm | 9, 26, 26 cm |
| 15 m (grown) | 19, 26, 28 cm | 6, 9, 10 cm | 11, 15, 16 cm |
| 24 m (old) | 19, 27, 31 cm | 0.7, 1.9, 2.1 cm | 1.5, 3.2, 3.7 cm |

Seeded young trees are 7 to 12 m high, grown ones 10 to 20 m and old ones 16 to
24 m, times the scale of the place. `python tools/test_remaster_tree_sway.py
--report` prints the movement again after a change.

Weather multiplies wind strength via `remaster_trees_weather_wind(weather)`:

| Weather | Multiplier |
| :--- | :--- |
| Fog, Drought | `0.65x` |
| Sunny (default) | `1.00x` |
| Cloudy | `1.25x` |
| Rain, Snow | `1.40x` |
| Rainstorm, Snowstorm | `1.75x` |

A new weather takes a few seconds to reach the trees.

### Controls and `trees.ini` tunables

- **Tree sway** (`remaster_tree_sway` in **Settings → Remaster**, `0%–300%`,
  step `10%`, default `100%`, live — no restart): scales tree and branch sway
  amplitude live (`0%` = off, `100%` = normal, `200%–300%` = exaggerated). It
  multiplies the movement of every size, so big trees stay calmer than small ones.
- `CEUS_TREE_SWAY` (float, clamped `[0.0, 4.0]`): optional environment override
  for the global sway multiplier (takes precedence over `remaster_tree_sway`
  when set).
- `CEUS_REMASTER_STILL=1`: freezes animation time, wind phases, and all sway
  uniforms strictly to `0.0` so still captures remain 100% deterministic.
- `trees.ini` supports a four-float `sway` entry in `[default]` or any area
  section (default `sway = .30 .18 1.0 1.0`): trunk bend metres at 16 m height,
  branch flex metres, leaf flutter gain, and undergrowth bush shake gain.
  At runtime `remaster_veg_frame` pipes these into `veg.look[31].y` (trunk),
  `veg.look[31].w` (branch), `veg.wind.x` (leaf flutter), and `veg.look[13].x`
  (undergrowth bush shake).
- `sway_size = 6 20`: the height in metres up to which a tree is fully lively, and
  the height from which it counts as massive. The second must be larger.
- `sway_massive = .04 .08 .45 .55`: what a massive tree keeps of the trunk bend, the
  branch flex, the leaf flutter and the speed, each from 0 to 1. `1 1 1 1` gives
  every tree the same gains, as before.

The game adds a rim light where a normal turns away from the camera. Seen
from below, a crown would be white in the sun and cyan in the shade. For the
Fieldlands trees, `limitRim` in `tree.frag.glsl` turns leaf and wood normals
until they face the eye by at least 0.40. It keeps as much of their direct
sun as it can. At midday the shaded leaves also get a warmer green.

`oldBark` adds ridges, furrows, fibres and light and dark patches to wood with
U from 32 to 48. The bark relief follows the same pattern.

## Tree sizes

Ordinary trees, weathered bare trees, poles and stumps are grown from a seed and
come in 12 sizes and shapes per kind. See
[Trees grown from a seed](tree-generator.md). Trunk chest radii stay within
0.52 m (and tighter root flares) so trunks stay aligned with the game's original
trunk colliders (up to 0.50 m). Collision itself stays under the game's control.

## Wood and crown colours

`look16` through `look23` control pale wood, oak, smooth wood, fir, blossom,
snow, dead wood and shrubs in order. Their first three numbers scale wood
RGB and the last controls crown brightness. `look24` and `look25` tint
Fieldlands green and Highlands red foliage separately. `look26` applies to
the blue-green shrub, `look27` to the green Mirelands tree and `look28` to
its golden neighbor. These five tints use RGB for foliage and W for wood.
`look14` controls the share of sprays skipped in close birch, amber, lime
and golden shadows. `look15` controls crown brightness for the two birches
and two round hill trees. Pigment is constant at every distance.

Flower levels switch at 8 and 18 meters, including the petals in shadows. The original pass controls
visibility and clipping. The renderer keeps the last level if fewer exist.

Under `[debug]`, use `layers = 2046` for all ten layers and `mode = 0`
for normal color. Modes 1 through 4 show pink, tip weight, flat color
or part identity. The level display (mode 5) is reserved for integration.

## First runtime check

Start with the tree switch on and `CEUS_VEG_TEST=capture`. It leaves the
original vegetation visible and logs candidate draws and light samples.
Use `CEUS_VEG_TEST=pink` to restrict the tree test to the first fir and
show it in pink. Pink flowers use their first detail level. Set
`CEUS_VEG_TRACE=1` to log candidate draws, lighting rows and target masks
during replacement. Unset both variables for normal operation.


## Matched views and offline checks

For developer comparisons set `CEUS_TREE_COMPARE` to an absolute path to a
small text file. Write a single `0` for original trees or `1` for painted.
Keep Trees enabled. The renderer checks this file every eight frames when
the variable is set. A missing file follows the menu. Wait for the tree
pipelines to warm up before capturing. This changes drawing only. It does
not move trees or change collision. Unset the variable for timing tests.

From the repository root in a POSIX shell, compile the small mesh test and
pass one or more CVM paths. The last line should say `mesh checks passed`.

```sh
cc -std=c11 -O2 tools/test_remaster_trees.c runtime/remaster/remaster_mesh.c -lm -o build/tree-test
build/tree-test runtime/remaster/painted/trees/*.cvm
```

The test checks file boundaries, invalid indices, orientation, scale,
transition edges, shadow levels and fallback during pipeline warmup. It
requires no game data and does not measure rendering speed.

To verify the wind-sway vertex shader SPIR-V variants (`REMASTER_PASS = 0, 1, 2`,
`UNDERGROWTH = 0, 1`, `SEEDED = 0, 1`), weather wind multipliers, `CEUS_TREE_SWAY`,
and `CEUS_REMASTER_STILL=1` freeze behavior, run the script below. It also compiles
the real shader as C++ (needs clang) and follows points on trees of 3 to 30 m frame
by frame: no jump where a clock starts over, when the grass is switched or when the
weather changes, and no large movement on big trees.

```sh
python tools/test_remaster_tree_sway.py
```
