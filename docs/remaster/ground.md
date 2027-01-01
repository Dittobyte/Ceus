---
title: Stylized ground and rocks
---

# Stylized ground and rocks

Ceus can replace selected terrain layers and loose rock surfaces with stylized
color, normal, height, and roughness maps in the Vulkan renderer. The feature is
experimental and requires the main **Graphics remaster** switch, which is off by default.

All textures are our own work, drawn by scripts from fixed seeds. They contain no
game textures and nothing downloaded. Only average colors were matched to the game.

```ini
remaster = 1
remaster_ground = 1
```

Use **Settings > Remaster > Stone and path textures** in the game or in Dittobyte
Launcher. It is on by default once the main switch is on. When `remaster_ground`
is off, or where no replaced material has weight on screen, terrain and rock
draws stay pixel-equal to the original output (and to the painted grass ground
when `remaster_grass` is enabled).

## How it works

Terrain replacement runs inside the wrapped `ground.frag.glsl` fragment shader
after the translated game shader finishes. Loose rock replacement wraps the
deferred standard material vertex and fragment pair (`rock.vert.glsl` and
`rock.frag.glsl`) only when the draw's albedo texture hash matches an allowlisted
rock material.

- **Layer selection**: Materials are selected strictly by area ID and terrain
  splat slot (never by color matching). Holes, wetness flags, and unreplaced
  layers stay intact.
- **Triplanar and height blending**: Cliff layers and loose boulders use
  world-space triplanar projection with explicit derivatives so vertical faces
  and stretched mesh UVs stay sharp. Replaced borders blend by height so raised
  pebbles and rock edges peek through sand and soil instead of fading softly.
- **Anti-repetition and distance filtering**: Each surface blends smoothly from
  its near tile to a rotated 2.75x far tile between 14 m and 48 m, with subtle
  macro tone variation and distance normal attenuation to prevent shimmering in
  motion.
- **Normal and roughness output**: World-space normals are re-packed into the
  deferred G-buffer's 12-bit octahedral format alongside per-pixel roughness.
  The game's own lighting lights the ground; source textures carry no baked sun
  direction or shadows.

## Replaced materials

| Array layer | Material | Target | Projection | Near tile |
| --- | --- | --- | --- | --- |
| 0 | Cliff & boulder blocks | Fieldlands & Mirelands cliffs (~60% base) & gray boulders (~72%), with moss on Fieldlands steep rock | Triplanar | 5.0 m / 4.0 m |
| 1 | Dirt path | Fieldlands slot 7 | Planar | 2.5 m |
| 2 | Sandy gravel | Fieldlands slot 6 | Planar | 2.5 m |
| 3 | Sand | Coastlands slot 6 | Planar | 3.0 m |
| 4 | Cliff & boulder combined | Fieldlands & Mirelands cliffs (~40% steep stretches) & gray boulders (~28%) | Triplanar | 5.0 m / 4.0 m |
| 5 | Wet mud & earth | Mirelands slots 2, 5 & 6 | Planar | 2.5 m |

## Texture arrays and memory budget

The runtime loads three compressed 2D texture arrays from `ground/` (under
`CEUS_REMASTER_DIR` or `runtime/remaster/ground/`), each with a full mip chain
and up to 16x anisotropic filtering:

- `albedo_height.cgt` (`BC7_SRGB`: sRGB color in RGB, linear height in A)
- `normal.cgt` (`BC5_UNORM`: tangent-space XY normal, OpenGL +Y up)
- `roughness.cgt` (`BC4_UNORM`: linear roughness)

At 2048x2048 with 12 mip levels across 6 layers, the three arrays total about
80.0 MiB of video memory (well below the 130 MiB budget). If any file is
missing, the renderer logs a fallback message and keeps the original terrain
and rock shaders.

## Remaining materials by area

Only the materials above are replaced so far. The remaining terrain
layers and loose rock groups to cover in later passes are:

- **Jubilife Village (`area 0`)**: cliff (`cliff01`, 49.5%), shore/path sands (`sand01`, `sand03`, 2.5%), gravel paths (`gravel01`, `gravel02`, 1.9%), plus 14 rock/ground models. (Grass slots 1–2 are handled by `remaster_grass`.)
- **Obsidian Fieldlands (`area 1`)**: secondary cliff (`cliff02`, 1.7%), green/mossy soil (`soil02`, 1.5%), leaf litter (`leaves01`, 2.3%), plus remaining loose rocks and two-layer cliff props (`ground_cliff15`, `ground_cliff19`, etc. — 52 remaining models).
- **Crimson Mirelands (`area 2`)**: two cliffs (`cliff04` 16.1%, `cliff03` 14.1%), two gravels (`gravel01` 9.3%, `gravel02` 9.2%), mud (`mud01`, 13.3%), leaf litter (`leaves01`, 1.2%), plus 27 remaining rock models. (Grass slots 3–4 are handled by `remaster_grass`.)
- **Cobalt Coastlands (`area 3`)**: coastal cliff (`cliff04`, 50.6%), wet/pebble beaches (`beach02` 7.3%, `beach01` 2.8%), two gravels (`gravel01` 8.9%, `gravel02` 2.9%), volcanic rock (`lava01`, 1.2%), plus 17 rock models. (Grass slot 2 is handled by `remaster_grass`.)
- **Coronet Highlands (`area 4`)**: two cliffs (`cliff01` 13.1%, `cliff02` 12.0%), two soils (`soil01` 14.4%, `soil02` 1.2%), two gravels (`gravel01` 12.5%, `gravel02` 5.2%), highland grass (`glass02`, 34.5%), snow (`snow01`, 7.2%), plus 22 rock models.
- **Alabaster Icelands (`area 5`)**: two mountain rocks (`mountain02` 30.7%, `mountain01` 9.5%), two snows (`snow01` 25.5%, `snow02` 29.2% across slots 3 and 6), frozen ground (`ground02` 2.9%, `ground01` 1.1%), ice (`ice`, 1.1%, 512x512), plus 28 rock/ice models.
