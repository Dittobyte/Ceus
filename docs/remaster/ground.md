---
title: Stylized ground and rocks
---

# Stylized ground and rocks

Ceus can replace terrain layers and loose rock surfaces across all six main
outdoor areas with stylized color, normal, height, and roughness maps in the
Vulkan renderer. The feature is experimental, off by default, and requires the
main **Graphics remaster** switch.

```ini
remaster = 1
remaster_ground = 1
```

There is no launcher UI toggle for this developer switch. When `remaster_ground`
is off, or where no replaced material has weight on screen, terrain and rock
draws stay pixel-equal to the original output (and to the painted grass ground
when `remaster_grass` is enabled).

## How it works

Terrain replacement runs inside the wrapped `ground.frag.glsl` fragment shader
after the translated game shader finishes, covering terrain variants `165`
(Fieldlands, Mirelands, Coastlands, Highlands, Icelands), `161` (Jubilife
Village), and `157` (Jubilife sub-area). Loose rock replacement wraps the
deferred standard material vertex and fragment pair (`rock.vert.glsl` and
`rock.frag.glsl`) when the draw's albedo texture hash matches an allowlisted
rock material.

- **Layer selection**: Materials are selected strictly by terrain variant,
  runtime area ID (`1` Fieldlands, `2` Mirelands, `3` Coastlands, `4` Highlands,
  `5` Icelands, `6` Jubilife Village), and terrain splat slot (never by color
  matching). Holes, wetness flags, grass slots, and unreplaced layers stay
  intact.
- **Triplanar and height blending**: Cliff layers, alpine mountain faces, rocky
  coastal beaches, and loose boulders use world-space triplanar projection with
  explicit derivatives so vertical faces and stretched mesh UVs stay sharp.
  Replaced borders blend by height so raised pebbles, stones, leaves, and snow
  drifts peek through neighboring layers instead of fading softly.
- **Anti-repetition and distance filtering**: Each surface blends smoothly from
  its near tile to a rotated 3.0x far tile between 15 m and 40 m, with subtle
  macro tone variation and distance normal attenuation to prevent shimmering in
  motion.
- **One tile size per layer and area**: where two materials share a layer (the
  village's two gravels), both use the same tile size. The texture coordinate is
  the world position over the tile size, so a size blended by the splat weights
  squeezes dozens of repeats into the blend and draws contour rings of squashed
  pebbles (0.32.0 to 0.32.2).
- **Soft relief on flat ground**: planar layers level steep normals off at about
  33 degrees. Gentle ripples keep their slope, and pebbles get a soft shaded side
  instead of black specks when the sun is low.
- **Normal and roughness output**: World-space normals are re-packed into the
  deferred G-buffer's 12-bit octahedral format alongside per-pixel roughness.
  The game's own lighting lights the ground; source textures carry no baked sun
  direction or shadows.
- **Loose rocks and two-layer overlays**: `rock.frag.glsl` tints triplanar
  stone to match each area's cliffs (keeping Fieldlands and Village boulders at
  the original neutral brightness) while preserving upward-facing mossy/grassy
  tops on two-layer cliff pieces and mossy mounds, snow caps in Highlands and
  Icelands, and glossy glacial ice outcrops in Icelands.

## Texture array layers

| Array layer | Material | Primary targets | Projection | Near tile |
| --- | --- | --- | --- | --- |
| 0 | Cliff & boulder blocks | All area cliffs & mountain faces (~60% base) and loose boulders (~72%), with moss on Fieldlands steep rock and frost dusting on Icelands ledges | Triplanar | 4.0–5.0 m / 4.0 m |
| 1 | Dirt path & soil | Fieldlands `soil01`/`soil02`, Highlands `soil01`, Icelands `ground02`, Village sub-area soils | Planar | 2.2–2.5 m |
| 2 | Gravel & scree | Village `gravel01`/`gravel02`, Fieldlands `gravel01`, Mirelands `gravel01`/`gravel02`, Coastlands `gravel01`/`gravel02`, Highlands `gravel01`/`gravel02`, Icelands `ground01` | Planar | 2.2–2.75 m |
| 3 | Sand | Coastlands `sand01` (unchanged brightness) & damp `beach01`, Village `sand01`/`sand03` | Planar | 3.0 m |
| 4 | Cliff combined & basalt | All area cliffs (~40% steep stretches), loose boulders (~28%), Coastlands volcanic `lava01` | Triplanar / Planar | 4.0–5.0 m / 4.5 m |
| 5 | Wet mud & damp earth | Mirelands `mud01`, Highlands `soil02` | Planar | 2.5 m |
| 6 | Packed snow & drifts | Highlands `snow01`, Icelands `snow01`/`snow02`, alpine rock snow caps | Planar | 6.0–6.5 m |
| 7 | Glacial ice | Icelands `ice` (glossy fractured ice, roughness ~0.20–0.28), Icelands ice outcrops | Planar / Triplanar | 6.0 m / 4.5 m |
| 8 | Fallen leaf litter | Fieldlands `leaves01`, Mirelands `leaves01`, Village sub-area `leaves01` | Planar | 1.5–1.6 m |

## Coverage by area

- **Jubilife Village (`area 0`, runtime ID `6`, variants `161` & `157`)**:
  `cliff01` (layers 0/4), Prelude Beach `sand01` and shore/path `sand03`
  (layer 3), `gravel01` and `gravel02` paths (layer 2), plus sub-area
  `cliff01`/`cliff02`, `soil01`/`soil02`, `leaves01`, and `gravel01`. Grass
  slots remain handled by `remaster_grass`.
- **Obsidian Fieldlands (`area 1`, variant `165`)**: `cliff01` & `cliff02`
  (layers 0/4, unchanged), mossy `soil02` (layer 1 tinted olive), `leaves01`
  (layer 8), `gravel01` (layer 2, unchanged), `soil01` (layer 1, unchanged).
  Grass slots 2–3 remain handled by `remaster_grass` (with steep-wall mossy
  rock promotion unchanged).
- **Crimson Mirelands (`area 2`, variant `165`)**: `cliff04` & `cliff03`
  (layers 0/4, warm mire ochre-brown), damp `gravel01` & `gravel02` (layer 2,
  darkened wet mire gravel), wet `mud01` (layer 5), and autumn `leaves01`
  (layer 8). Grass slots 3–4 remain handled by `remaster_grass`.
- **Cobalt Coastlands (`area 3`, variant `165`)**: coastal `cliff04` and rocky
  `beach02` (layers 0/4), `gravel01` & wet `gravel02` (layer 2), dark volcanic
  `lava01` (layer 4 basalt), bright `sand01` (layer 3, brightness unchanged),
  and damp shore `beach01` (layer 3). Grass slot 2 remains handled by
  `remaster_grass`.
- **Coronet Highlands (`area 4`, variant `165`)**: `cliff01` & `cliff02`
  (layers 0/4, cool highland granite/slate), `soil01` (layer 1) & damp `soil02`
  (layer 5), `gravel01` & `gravel02` scree (layer 2), and `snow01` (layer 6).
  Highland grass (`glass02`, slot 4) is kept unreplaced and height-blended with
  adjacent layers.
- **Alabaster Icelands (`area 5`, variant `165`)**: `mountain02` & `mountain01`
  (layers 0/4, cold alpine slate with upward-ledge frost dusting), frozen
  `ground02` (layer 1) & `ground01` (layer 2), `snow01` & `snow02` across slots
  3, 5, and 6 (layer 6), and glossy fractured `ice` (layer 7).

## Texture arrays and memory budget

The runtime loads three compressed 2D texture arrays from `ground/` (under
`CEUS_REMASTER_DIR` or `runtime/remaster/ground/`), each with a full 12-level
mip chain and up to 16x anisotropic filtering:

| File | Format | Dimensions | Layers | Size on disk / VRAM |
| --- | --- | --- | --- | --- |
| `albedo_height.cgt` | `BC7_SRGB` (RGB sRGB albedo, A linear height) | 2048x2048, 12 mips | 9 | 50,331,912 B (48.00 MiB) |
| `normal.cgt` | `BC5_UNORM` (tangent XY normal, OpenGL +Y up) | 2048x2048, 12 mips | 9 | 50,331,912 B (48.00 MiB) |
| `roughness.cgt` | `BC4_UNORM` (linear roughness) | 2048x2048, 12 mips | 9 | 25,165,968 B (24.00 MiB) |
| Dynamic canopy-litter map | `R8_UNORM` (per-area tree leaf carpet, binding 31) | 512x512, 1 mip | 1 | 262,144 B (0.25 MiB) |
| **Total** | | | **9 + 1** | **126,091,936 B (120.25 MiB)** |

Total video memory is **120.25 MiB**, staying well within the **130 MiB**
budget (zero extra `.cgt` array layers are added; the fallen-leaves carpet
reuses layer 8). If any `.cgt` file is missing or fails validation, the
renderer logs a fallback message and keeps the original terrain and rock
shaders.

## Fallen leaves carpet & drifting autumn leaves

When `remaster_ground` is enabled, standing trees across all six outdoor areas
automatically lay down a biome-tinted fallen-leaves carpet on the forest floor
and shed richer drifting autumn leaves into the air:

- **Runtime toggle (`CEUS_LEAF_CARPET=0/1`)**: Enabled by default (`1`) when
  `remaster_ground` is on. Setting `CEUS_LEAF_CARPET=0` binds a 1x1 zero
  fallback texture to set 1 binding 31 (`groundLeafCarpet`) and disables lawn
  height thinning, guaranteeing exact zero contribution for clean before/after
  comparison. From 0.32.0 to 0.32.4 the map was never bound at all: the carpet
  was missing, or red leaves flickered over all grass ground.
- **Canopy-litter baking (`remaster_tree_generate.c`)**: At field load,
  `publish_leaf_carpet()` bakes a 512x512 `uint8_t` density map (256 KiB VRAM)
  for all 6 areas (`0..5`) by splatting organic lobed Gaussian discs around
  every standing tree (original, procedurally added, hand-placed opening, and
  special/king trees). Deciduous, autumn, rowan, birch, oak, and round crowns
  deposit thick carpets while conifers deposit lighter pine-needle scatter and
  dead/bare poles deposit none. The map is strictly masked to zero over water,
  holes, steep slopes, prop footprints, and active roads/paths (`path >= 110`).
  Published thread-safely via `remaster_tree_leaf_carpet()`.
- **Height-blended shader carpet (`ground.frag.glsl` + `exec.c`)**: Samples
  `groundLeafCarpet` at set 1 binding 31 (respecting
  `maxPerStageDescriptorSamplers` with a 1x1 zero fallback when disabled or
  unavailable), breaks up canopy disc borders using 3-octave domain-warped
  world-space FBM plus layer 8 `sLeaves.height`, suppresses cliffs/gravel/sand/
  ice/lava, and height-blends biome-matched tints:
  - **Obsidian Fieldlands / Jubilife Village**: warm woodland ochre-olive &
    chestnut leaves.
  - **Crimson Mirelands**: rich autumn gold, burnt amber & fiery crimson
    leaves.
  - **Coronet Highlands**: autumn rust & golden birch leaves.
  - **Cobalt Coastlands / Alabaster Icelands**: subtle dry pine needles and
    muted frost-rimmed conifer litter.
- **Natural grass thinning (`remaster_lawn.c`)**: Under heavy leaf carpets,
  universal lawn blade height is gently modulated to `0.60..0.90x` per tuft so
  fallen leaves remain clearly visible between sparse forest-floor grass tufts.
- **Expanded drifting autumn leaves (`falling.inc`)**: Rowan, birch, round,
  spire, oak, slim, and conifer crowns shed biome-colored drifting leaves
  (fiery crimson/amber/gold in Mirelands, rust & gold in Highlands, warm ochre
  & green in Fieldlands/Village, frosted needles in Icelands) with traveling
  gust-synced flutter and thermal lift, strictly frozen at `t = 0` under
  `CEUS_REMASTER_STILL=1`.

## Procedural texture generator

`tools/remaster/gen_ground.py` preserves existing layers 0–5 byte-for-byte from
the existing `.cgt` files and synthesizes layers 6–8 (`snow`, `ice`, `leaves`)
using 100% original, deterministic procedural NumPy generators (periodic
domain-warped FBM, Worley fracture cells, and painterly stamped leaf litter),
compressed to BC7 Mode 6, BC5, and BC4 with full mip chains.

```sh
python tools/remaster/gen_ground.py
```

Optional arguments:

- `--out-dir PATH`: directory containing existing `.cgt` files (default:
  `runtime/remaster/ground`).
- `--keep-layers N`: number of existing layers to preserve byte-for-byte
  (default: `6`).
- `--preview-dir PATH`: write 512x512 PNG previews of the newly generated
  layers.

## Weather-reactive surfaces

When `remaster_ground`, `remaster_grass`, or `remaster_trees` is active, outdoor
surfaces react procedurally to live game weather read from `fl + 0x285c4` with
**0 extra texture VRAM** and **0 extra GPU cost when clear** (all weather paths
branch out immediately when `rain_wetness == 0 && snow_dust == 0`):

- **Slewed surface weather state (`RemasterGrass.weather`, `veg.look[12]`)**:
  Exposes `vec4(rain_wetness, puddle_fill, snow_dust, storm_intensity)` in
  `0..1`:
  - **Rain (`3`)**: `rain_wetness = 0.78`, `puddle_fill = 0.65`, `storm = 0.45`
  - **Rainstorm (`7`)**: `rain_wetness = 1.00`, `puddle_fill = 1.00`, `storm = 1.00`
  - **Snow (`4`)**: `snow_dust = 0.65`, `storm = 0.35`
  - **Snowstorm (`8`)**: `snow_dust = 1.00`, `storm = 1.00`
  - **Clear / Cloudy / Drought / Fog (`1, 2, 5, 6`)**: smoothly dry and melt
    back to exact `0.0` (snapping instantaneously on area load or under
    `CEUS_REMASTER_STILL=1`).
- **Wet dirt roads & sky-reflecting rain puddles (`ground.frag.glsl`)**: On
  gentle dirt/path/gravel/mud/sand surfaces (`baseN.y > 0.90`, non-cliff,
  non-snow, non-ice), rain darkens porous soil albedo, lowers roughness for a
  damp sheen, and carves organic height-based puddles in road ruts with dark
  waterlogged halos, mirror-smooth roughness (`0.04`), upward-flattened normals,
  Fresnel-weighted cool overcast sky reflections, and subtle concentric
  raindrop ripples (frozen deterministically at `t = 0` under
  `CEUS_REMASTER_STILL=1` and distance-faded past 38 m for zero shimmer).
- **Wet stone, grass & progressive snow dusting (`ground.frag.glsl`,
  `rock.frag.glsl`, `grass.frag.glsl`, `lawn.frag.glsl`, `tree.frag.glsl`)**:
  - Rain darkens boulders and cliffs while lowering roughness on upward-facing
    stone planes (`baseN.y > 0.45`), and subtly deepens wet grass, bark, and
    foliage.
  - Snow and blizzards frost grass turf, upper blade tips, upward-facing
    boulder and cliff ledges, and upper bush/tree canopy crests while frosting
    road verges and scattered soil pockets so warm muddy center ruts remain
    visible.
- **Developer / QA switches**:
  - `CEUS_WEATHER_SURFACES=0|1` (default `1`): setting `0` forces
    `weather = vec4(0)` for exact before/after comparisons.
  - `CEUS_FORCE_WEATHER=clear|rain|storm|snow|blizzard`: overrides live game
    weather deterministically without waiting for RNG weather changes.

## Offline tests

Run the ground and weather-surface validation suites from the repository root
(no game files required; needs Python 3, `moderngl`, `glslangValidator`, and
Clang):

```sh
python tools/test_remaster_grass_ground.py
python tools/remaster/test_remaster_ground.py
python tools/test_weather_surfaces.py
```

`tools/remaster/test_remaster_ground.py` validates:

- Tile sizes in `ground.frag.glsl` are plain numbers, never blended by weight.
- Every texture the ground and rock shaders read is written in `stage_set()`
  (`exec.c`). A forgotten one is undefined in Vulkan, so it can look right on one
  graphics card and wrong on the next. In the game it reads black and the log
  says `[remaster] texture binding N has no texture`.
- Vulkan SPIR-V compilation (`glslangValidator -V`) of `ground.frag.glsl`
  across variants `157`, `161`, and `165` (`REMASTER_GROUND=1`,
  `REMASTER_LEAF=0/1`), `rock.vert.glsl`, and `rock.frag.glsl`.
- Live GPU routing (ModernGL) across all 56 `(variant, area, slot)` terrain
  cases and 4 rock overlay cases (plain boulder, mossy top, snow cap, glacial
  ice).
- C loader unit tests compiled directly against `runtime/remaster/remaster_ground.c`,
  checking `remaster_ground_load()`, `remaster_ground_expected_bytes()`, layer
  bounds, `.cgt` header/payload integrity, 130 MiB VRAM cap, and rock hash
  helpers.

## Remaining limits

- **Highlands grass (`glass02`, area 4 slot 4)**: intentionally kept unreplaced
  until dedicated highland grass styling is added to `remaster_grass`.
- **Additional loose rock & two-layer cliff model hashes**: `rock.frag.glsl`
  already supports area-matched rock tinting and two-layer moss/snow/ice top
  preservation, while `remaster_ground.c` currently allowlists the verified
  single-layer gray boulder shader pair (`0xdbf848f4d642d46a` /
  `0x783993cba1089371`) and four gray boulder albedo hashes
  (`ground_rock12/13/14/16_gray`). Additional rock texture hashes and
  two-layer `ha_standard` cliff shader pairs can be added to
  `remaster_rock_pair()` and `remaster_rock_texture()` as they are captured
  in-game without changing the shader logic.
