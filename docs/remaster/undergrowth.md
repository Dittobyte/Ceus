---
title: Undergrowth
---

# Undergrowth

Open **Settings > Graphics** and turn on the graphics remaster, painted trees and painted grass. Both sliders apply during play.

| Setting | Key in `ceus.ini` | Default | Range |
| --- | --- | --- | --- |
| Undergrowth | `remaster_undergrowth_amount` | 100% | 0–200% by 5. Zero turns it off. |
| Distance from trees | `remaster_undergrowth_distance` | 12 m | 2–20 m by 1. Horizontal distance from the trunk to a plant's root. |

Use numbers without units. For example, set the first key to 50 and the second to 3 for smaller, sparser patches. Saved distances from 2 through 12 still work. At the default 12 meters, the first 6 meters keep the original groups. The outer 6 meters add mostly single ferns, sedges and low leaves, with an occasional pair. Leaves can extend beyond a root.

## Painterly bushes (all 6 areas)

Rounded multi-dome leafy bushes (`bush_lush_0`, `bush_lush_1`, `bush_lush_2`) scatter across all six outdoor areas: Obsidian Fieldlands (1), Crimson Mirelands (2), Cobalt Coastlands (3), Coronet Highlands (4), Alabaster Icelands (5) and Jubilife Village (6).

- **Clusters of 2–4 shrubs:** Rather than isolated dots, bushes grow in overlapping clusters of one hero mound plus 1–3 lower cushion companions around original and procedurally generated tree bases, outward-facing forest edges and clearing margins, and boulder/rock/fallen-log debris anchors.
- **Zero extra texture VRAM:** All three bush meshes (~132–164 triangles each) reuse the shared tree leaf atlas (`leaf.rgba` + `leaf_nrm.rgba`), with smooth outward dome normals for painterly light/shade wrap and `y == 0` pinned bases (`tip == 0`) so gusts shake them cleanly from the ground up.
- **Biome palettes (`tree.frag.glsl`):**
  - *Fieldlands & Jubilife Village:* sunlit summer emerald and warm olive highlights with deep cool shaded bellies.
  - *Mirelands:* fiery autumn crimson, burnt orange and warm golden-amber clusters with per-cluster hue cohesion.
  - *Coastlands:* coastal deep green and warm sage scrub.
  - *Highlands:* russet and golden-olive alpine scrub.
  - *Icelands:* dark boreal evergreen shrubs with crisp snow-frosted upper caps driven by dome normal, height and world-space cloud breakup.
- **Environment toggle:** Set `CEUS_UNDERGROWTH_BUSHES=0` to disable the procedural bushes while keeping the original woodland ferns, sedges and briers in areas 1–3 (default `1` whenever undergrowth is active).

## Placement and rendering

The Fieldlands, Mirelands and Coastlands use the short-grass and hiding-grass detail masks published at field load, excluding hiding grass and its border, paths, steep slopes, protected events, item and NPC sites, water and rejected terrain. All six areas enforce terrain rejection, 4-point perimeter footprint clearance, gentle slope limits (`n.y >= 0.91`) and actor proximity/sightline fading so bushes never block roads, stealth patches, items, NPCs or cameras. Areas 4–6 use their published mask when available and fall back safely to terrain-reject plus 4-point ground/slope clearance otherwise. The renderer leaves the game's plant records, collision, navigation and saves untouched.

The renderer queries nearby tree instances (including extra scenery trees) and boulder/rock/log debris anchors. A tree's stable ID seeds independent groups, with low plants close to the trunk, smaller companions around larger shrubs, cohesive bush clusters hugging trunks, forest edges and boulders, and fewer companions at the edge. At a clearing, the first group tries other directions around the trunk if its original side has no grass. Roots still need eligible ground. Raising the amount enables more groups and clusters monotonically without rerolling existing ones. The renderer checks each root against the mask and interpolated ground, then bins visible matrices by model for instanced draws. The outer half uses separate seeds. Density just outside the inner half is about a fifth to a quarter of the inner average per square meter and tapers to zero at the rim. A grid of nearby trunks prevents outer plants from appearing in another tree's inner half. Both halves follow the amount setting. The renderer considers the nearest 512 trees and 256 boulder/log anchors. If more than 4,096 plants are visible, the nearest roots take priority.

The first painted grass, terrain or non-shadow tree camera draw in each camera pass supplies the view and depth state; shadow-map depth arrays are always skipped. Undergrowth always uses the short grass lighting category so its shaded color stays consistent. Plants reuse the grass wind, gusts, foot trails and camera distance settings. They fade near tracked actors and the camera, and shrubs/bushes also fade when crossing the sightline to an actor up to five meters behind them. The tree shader supplies the shared leaf texture, relief, rim limiting and biome pigment, and the game resolves shadows, fog and lighting. Plants receive shadows but cast none.

## Small logs and rocks

With painted trees enabled, **Logs and rocks** sets the amount of low scenery separately from the undergrowth. It defaults to 100% and ranges from 0 to 200% in steps of 5. The settings key is `remaster_debris_amount`. Zero disables the extra pieces. This setting also works with the original grass. It can add details in open fields.

The placement service supplies grounded transforms for short logs, branches, flat rocks and small stones. These pieces use the camera passes only and fade from 32 to 40 meters. The draw accepts three models of each kind, at most 512 instances per frame. Each uses the tree vertex format with the second column's W set to -1 for the wood and stone shader. Keep new models below 35 cm and add the name to the allowed list in the renderer and placement service. These pieces do not block movement and cannot be collected.

## Make a plant

Run Node from the repository root (defaults to `tools/remaster/trees` and `runtime/remaster/painted/trees`):

```sh
node tools/remaster/undergrowth.mjs
```

Explicit paths are also supported:

```sh
node tools/remaster/undergrowth.mjs tools/remaster/trees runtime/remaster/painted/trees
```

The script writes nine CVM1 files: `bracken`, `dock`, `sedge`, `brier_0..2` and `bush_lush_0..2`. Most small plants stay between 22 and 61 cm; briers reach 1 m with open gaps between branches; `bush_lush_0..2` are normalized to 1 m height with `y == 0` pinned bases, outward dome normals and 132–164 triangles each. Bracken, dock and sedge use curved strips. The three briers have separate stems and leaf fans. The low and upright shrubs use existing scenery meshes. No atlas is rewritten. To add another plant, add a seeded call to the generator, register the basename and measured height in `remaster_undergrowth.c`, update the type count in the header, and select it in the group loop.

## Check placement

Run `python tools/test_remaster_undergrowth.py` from the project root. The test checks `bush_lush_0..2.cvm` mesh integrity, validates `tree.frag.glsl` across all passes with `glslangValidator -V` when available, and runs the standalone C placement suite covering all amount and distance steps, all 6 areas, boulder-anchored clusters, zero overlap with paths/hiding grass/protected cells, `CEUS_UNDERGROWTH_BUSHES=0`, actor sightline clearance and unsupported areas.

## Compare shots

For development, set `CEUS_UNDERGROWTH_COMPARE` to the path of a text file containing two or three integers: `amount radius [bushes]`, for example `100 12` or `100 12 0`. The renderer checks every eight eligible frames. Change it to `0 6`, `200 12`, or `100 12 0` vs `100 12 1` to compare the same view. Invalid or missing files restore the settings. `CEUS_VEG_TRACE=1` logs the visible plant and bush counts and placement time every 30 frames. `CEUS_GPUPROF_AT` marks the additional GPU draws in a selected frame. Use the [capture guide](shots.md) to compare matched viewpoints.
