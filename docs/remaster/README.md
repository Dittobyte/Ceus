---
title: Graphics remaster
---

# Graphics remaster

Ceus can replace a fragment shader or a vertex and fragment pair in the Vulkan
renderer on Windows and Linux. The feature is experimental and off by default.
Open **Settings > Remaster**, enable **Graphics remaster** and choose which parts to paint.
Once it is on, water, grass, trees, and stone and path textures are painted by default. Painted light is off unless you choose it.
These settings in `ceus.ini` enable all of them.

```ini
remaster = 1
remaster_water = 1
remaster_grass = 1
remaster_trees = 1
remaster_ground = 1
remaster_light = 1
```

Switch a part off during play to restore its original draws. When enabling it
mid-game, restart once for the character contacts and rings that need startup hooks.

## Tools and guides

- [Painted water](water.md) covers the seven layers, the faster shader and the debug views.
- [Painted grass](grass.md) covers plant selection, tufts, ground, settings and tests.
- [Painted trees and flowers](trees.md) covers the vegetation controls and model files.
- [Trees grown from a seed](tree-generator.md) covers the ordinary trees, and [Tree placement](tree-placement.md) the added ones.
- [Undergrowth](undergrowth.md) covers the plants and small scenery around trees.
- [Ambient particles](particles.md) covers seeds, fireflies, falling leaves and splashes.
- [Stylized ground and rocks](ground.md) covers stone, path, sand and mud textures.
- [Painted light](light.md) covers the sky, shade, dusk and distance, its test switches and limits.
- [Ambient occlusion](ambient-occlusion.md) covers the game's own corner shadows, a setting of its own outside the remaster switch.
- [Area colours](areas.md) describes `areas.ini`, live overrides and the layer mask.
- [Comparing captures](shots.md) shows how to run `tools/remaster/shots.py`, trace draws and compare frames.

## Build and edit

In an MSYS2 UCRT64 shell with the [Windows dependencies](../BUILD-windows.md), run
this from the repository root. The explicit architecture and optimisation flags
keep the game library ID consistent with the Windows release.

```sh
make B=build/remaster GENARCH=-march=x86-64-v3 GENOPT="-O1 -DGUEST_VOLATILE" -j4 build/remaster/Ceus.exe
make B=build/remaster remaster-check
```

The [Linux build](../linux.md) uses the same embedding rules. The make target
`remaster-check` needs Python 3 and grep. It checks the generated includes in
`$B/inc` for both default areas and the water, grass, ground and light shader files. It exits with an error if
any are missing. It does not compile the GLSL.

Releases carry the configuration and shaders in the executable. For live editing,
set these variables in the shell that starts Ceus.

```powershell
$env:CEUS_REMASTER_DIR = (Resolve-Path .\runtime\remaster).Path
$env:CEUS_REMASTER_DEBUG = "1"
```

Water mode 1 uses a built-in pink shader, even if the replacement file has a syntax
error. Remove the environment override before starting to change `[debug]` in
`areas.ini` live. Mode 0 shows the painted result, 2 shows metre stripes, 3 depth,
4 shore distance, 5 surface normals and 6 reflections. Both waterfalls keep their
original shaders outside mode 1.

With `CEUS_DEV=1`, Ceus looks for the checkout's `runtime/remaster` folder.
An explicit `CEUS_REMASTER_DIR` takes priority. Put `areas.ini` at its root and
the GLSL files in `shaders/` or directly at the root. The subfolder wins.
Ceus checks for changes about four times per second. Missing files use the
embedded copies. Keep each shader under 1 MiB. Correct the source and save to retry
after a compile error. Check the log for `[remaster]` messages.

## Replace another fragment shader

1. Identify the fragment stage with `shader_stage_hash` in
   [shader_prep.c](../../runtime/nvn/shader_prep.c). It hashes the binary through
   the end of the constants. Use that full hash for each distinct stage. The
   short draw diagnostic hash and the GLSL text hash serve other purposes.
2. Write a new `.frag.glsl` in [shaders](../../runtime/remaster/shaders).
   Start with `#version 460`. Ceus inserts `#define REMASTER_VARIANT <number>`
   after that line and expands one optional `#include "common.glsl"`. There
   is no nested include search. The shared block is `frame` in set 1, binding 24.
3. Keep the inputs and render targets compatible with the original. Use its
   constant buffer and sampler slots from the [GLSL contract](../../runtime/nvn/maxwell/shader.h).
   The renderer retains the translated texture order, scale table and tint data.
   Use only the descriptors you need. Avoid new push constants and descriptor arrays.
4. Add a row to the [replacement table](../../runtime/remaster/remaster_shaders.c).
   For example, this fictitious hash selects variant 2 of a new terrain shader.
   The optional final flag limits a match to the pink diagnostic.

   ```c
   {0x1234567890abcdefull, "terrain", "terrain.frag.glsl", 2, false},
   ```

5. Add the part's toggle to the graphics settings and its published value to
   [remaster_on](../../runtime/remaster/remaster_config.c). Gate it on the master
   switch. Rebuild for new files, hashes or settings. Existing GLSL edits reload live.
6. Check pink first, then the intended view at 30 and 60 FPS. Compare off with
   a baseline capture. Test a bad edit and a correction. Until the replacement
   pipeline is ready, and whenever compilation or binding checks fail, Ceus
   draws with the original. Prepared programs and recorded variants stay original.

## Replace a vertex and fragment pair

Match both full stage hashes in the `plants` table. A shared fragment can be
paired with several vertex layouts. For grass the colour texture selects a
second table row per draw. That row holds the plant kind, number of tufts and
visible height in metres. Keep unknown textures on the original path.

The [grass shader loader](../../runtime/remaster/remaster_shaders.c) expands one
`#include "grass_common.glsl"` after `#version 460`. It defines `REMASTER_VARIANT`,
`REMASTER_KIND`, `REMASTER_TUFTS`, `REMASTER_VERTEX`, `REMASTER_FLIP_X`,
`REMASTER_FLIP_Y`, `REMASTER_DEPTH_MINUS_ONE` and `REMASTER_LEAF`. Use the three
clip flags exactly as the translator does. For a pair shared by the depth and
colour passes, `REMASTER_DEPTH` stays zero in both. Let attachment write masks
control the exports. Keep the same position calculation and depth precision.

The replacement vertex shader builds its vertices from the index and instance
IDs. Declare float vector outputs at explicit locations and use the same widths
and interpolation in the fragment shader. Preserve all original colour targets.
Use set 0 for vertex resources and set 1 for fragment resources. Binding 24 in
both sets carries the same `RemasterGrass` block. The renderer checks offsets,
array lengths, sampler types and descriptor limits before creating the layout.

The renderer keeps the translated binding metadata. Each replacement gets its
own modules, layout and pipelines, looked up after the original cache. Worker
jobs own snapshots of both sources. A failed stage leaves both original stages
and the original mesh in use. Saving an edited shader starts another attempt.
See [mesh replacement](grass.md#shader-selection-and-mesh-replacement) for
the index lists, camera distance rule and shadow pass selection.
