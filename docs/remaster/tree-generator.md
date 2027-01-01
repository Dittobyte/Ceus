---
title: Trees grown from a seed
---

# Trees grown from a seed

With **Trees** set to Painted, Ceus grows the ordinary trees itself while an area loads. Each kind of tree has a recipe. A recipe and a seed number give one tree: trunk, branches, roots and leaf cards. No tree model files are shipped for these kinds.

Bare trees, poles, stumps and shrubs still use the painted model files in [Painted trees and flowers](trees.md). Trees that take part in the game are never replaced: trees that shake, trees with items or events, and the king trees.

## Kinds

| Kind | Replaces |
|---|---|
| `oak` | `plants_area01_tree01`, `plants_tree04`, `plants_tree05` |
| `round` | `plants_area01_tree02`, `plants_area02_tree01` |
| `birch` | `plants_tree02`, `plants_tree03` |
| `pine` | `plants_tree01`, `plants_area04_tree01`, `plants_area04_tree02` |
| `snowfir` | `plants_area05_tree01` |
| `snowcrown` | `plants_area05_tree03` |
| `rowan` | `plants_area02_tree02` |
| `spire` | `plants_area02_tree09` |
| `slim` | `plants_area02_tree06` |

Each kind has 12 fixed seeds: three young trees, seven grown and two old. Players therefore all see the same trees.

## Which tree stands where

The choice depends only on the position, rounded to millimetres. It does not change between visits, saves or PCs.

- Old trees stand at least 60 m apart. Small groups and the edge of a wood have more young trees.
- Maps or places that are not in the tree list, such as story maps, use young and grown trees by position only.
- An ordinary tree next to a special one takes a variant narrow enough to leave it free. If none fits, the narrowest one shrinks, down to 30 %.
- Only young trees stand under a king tree.
- On a slope the tree sits deeper, at most 1.2 m, so that no root hangs in the air.

Collision stays as the game has it. A trunk can be wider or narrower than the part that blocks the player.

## Loading

1. At boot `remaster_variety_places` reads the tree list of each area and stores the choice for every place.
2. When the game opens the files of an area, a worker thread starts to grow the kinds that stand there.
3. The render thread uploads finished kinds, at most about 8 MB per frame.
4. A kind is shown once all its 12 trees are on the graphics card. Until then the game's original trees are drawn.
5. In the next area, kinds that do not stand there are removed from graphics memory.

If a kind cannot be grown, the log says so and the original trees stay. Turning Trees on while playing works at once. Extra trees, the free space around special trees and the larger draw bounds need a restart if Trees was off when Ceus started.

On the development PC a tree takes 6 to 8 ms and all 108 take 0.8 s on one thread. They use 215 MB together. An area uses at most four kinds, about 25 MB each.

## Distance and shadows

The picture has four levels, at 25, 55 and 110 m. Shadows use a separate, lighter model with three levels, at 30 and 70 m. These steps are in `veg_steps` in `vegetation.inc` and do not follow `look29` in `trees.ini`.

Trees that come close to the camera lose single leaf cards instead of whole branches. The sun, wind, palettes and bark come from the same shaders as the other painted trees. Falling leaves and particles start at the leaves of the tree that is drawn.

## Draw bounds

The game hides a tree when its original box leaves the screen. `painted/trees/bounds.tsv` holds larger boxes and the places in the game's model files where they go. Each `B` line has the area, the model, the member, its size and the number of meshes, then the box, the sphere and the byte offsets. Make the boxes larger if a recipe or seed grows past them. The change is in memory only.

## Files

| File in `runtime/remaster/` | Content |
|---|---|
| `remaster_treegen.h` | `treegen_make(kind, seed, &result)` and `treegen_free` |
| `remaster_treegen.c` | recipes, levels and the finished model in memory |
| `remaster_treegen_grow.c` | growth of trunk and branches |
| `remaster_treegen_wood.c` | wood surfaces and roots |
| `remaster_treegen_leaves.c` | leaf cards and crowns |
| `remaster_treegen_num.h`, `remaster_treegen_tree.h` | portable maths and shared types |
| `remaster_tree_variety.c` | kinds, seeds, choice per place and the worker thread |

The models use the CVM1 layout from [Painted trees and flowers](trees.md). The leaves use cells in the right column and bottom row of `leaf.rgba`. Keep the bottom-left cell, which holds the falling leaves.

The generator has its own `sin`, `exp` and `log` and is built with `-ffp-contract=off`. Without that flag a compiler may join a multiplication and an addition, and the same seed would give a different tree.

## Change or add a tree

- **Another seed:** change the entry in `variants` in `remaster_tree_variety.c`. Keep the order young, grown, old. The second test below reports a wrong age or reach.
- **Another shape:** change the recipe. This changes every seed of the kind, so check the 12 reach values and the draw bounds again.
- **Another game model:** add it to `replaced` and give it `B` lines in `bounds.tsv`.

## Tests without the game

Run from the repository root in a POSIX shell.

```sh
clang -O2 -std=gnu11 -march=x86-64-v3 -ffp-contract=off -Iruntime -Iinclude -o build/test_treegen \
  tools/test_remaster_treegen.c runtime/remaster/remaster_treegen*.c runtime/remaster/remaster_mesh.c -lm
build/test_treegen 1 20

clang -O2 -std=gnu11 -march=x86-64-v3 -ffp-contract=off -Iruntime -o build/test_variety \
  tools/test_remaster_variety.c runtime/remaster/remaster_tree_variety.c runtime/remaster/remaster_treegen*.c -lm -lpthread
build/test_variety
```

The first test grows seeds 1 to 20 of every kind and reads them with the game's own reader. With a folder as third argument it also writes the files. The second test checks the choice per place, the worker thread and the seed table.
