# Depth clamp and the ground near the camera

The game turns NVN's depth clamp on for most of its draws. Vulkan's clamp also turns off clipping at the near plane, so
Ceus only honours it where that is safe (`runtime/nvn/vulkan/depth_clamp.h`):

| Draw | Clamp |
| --- | --- |
| Shadow maps (depth only, or a square depth target) | as the game asks |
| UI and other passes without depth | as the game asks |
| The terrain, in both of its passes | as the game asks |
| Any other mesh on the screen | off: one that reaches behind the camera could spread across the picture |

## Why the terrain is in the list

The terrain is drawn twice from the same vertices: a blurry base that writes depth, then the detailed ground, which only
shows where its depth is equal or nearer. A triangle that reaches behind a low camera used to be cut at the near plane, and
the two passes' cut triangles ended a tiny step apart. The detailed ground then failed its test there, and the blurry base
showed as a large patch with straight edges and a stippled border. It came and went as the camera moved, most visibly in
dialogues, where the camera is close to the ground. With the clamp nothing is cut and both passes agree.

## Switches

| Variable | Effect |
| --- | --- |
| `CEUS_VK_GROUND_CLAMP=0` | the terrain is clipped at the near plane again, to compare |
| `CEUS_VK_CLAMP_COLOR=1` | the clamp in every pass the game asks it for |
| `CEUS_VK_NO_DEPTH_CLAMP=1` | never clamp, shadow maps included |

Example, in a test run: `CEUS_VK_GROUND_CLAMP=0 tools/ceus/perf-win.sh`.

## Test

`clang -std=gnu11 -Wall -Wextra -Werror -Iruntime tools/test_depth_clamp.c -o build/test_depth_clamp && build/test_depth_clamp`
checks the table above. It prints `depth clamp: ok`, or the failing line and exit code 1. It does not draw: whether the two
depths agree can only be seen in the game.

## Limits

- The terrain is recognised by its two vertex shaders (game version 1.1.1).
- A GPU without Vulkan's `depthClamp` feature keeps the old behaviour.
