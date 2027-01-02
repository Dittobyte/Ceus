# Tree placement and ground details

**Verified offline on the supported 1.1.1 data.** Tree density counts ordinary terrain trees. At 100% the game receives its original terrain tree records. Logs and rocks has a separate 0–200% scale. At 0 both solid props and small visual details are absent. Disable Trees and restart to remove all additions. No placement data goes into the save. A player can still save a position beside or on top of a new object. Use clear ground before changing settings.

Set **Trees** to Painted, choose **Tree density** from 100% to 160% and restart. At 125%, for example, the Fieldlands gain 345 trees. Ceus rounds the requested increase to the nearest tree and stops when it runs out of suitable grass. It fills openings first, then adds trees around existing woods. Increasing density retains earlier choices.

| Area | 100% | 125% | 150% | 160% | Opening additions at 160% | Woods additions at 160% |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Obsidian Fieldlands | 1,379 | 1,724 | 1,942 | 1,942 | 34 | 529 |
| Crimson Mirelands | 1,974 | 1,996 | 1,996 | 1,996 | 3 | 19 |
| Cobalt Coastlands | 789 | 795 | 795 | 795 | 0 | 6 |
| Coronet Highlands | 736 | 846 | 846 | 846 | 0 | 110 |
| Alabaster Icelands | 614 | 614 | 614 | 614 | 0 | 0 |

Jubilife Village stays at 60. These are placement counts. Streaming, visibility, distance and the current scene determine what is drawn.

## Grass and paths

Every new trunk, including a companion tree or a hand-placed opening, must clear the same terrain and scripted path checks. Ceus checks the ground texture in the trunk cell and all eight neighbours, roughly a metre in each direction. Each cell needs at least 192 combined grass weight and less than 40 combined path weight on the terrain’s 0–255 scale. This allows faint background blending and excludes the transition where lawn coverage starts fading toward roads. Leaves, snow and grass blade models cannot qualify a site. The Icelands render their grass-labelled layer as frozen gravel.

This rule applies independently of the grass graphics setting. It leaves original trees in place even if they stand beside or on a road. It checks terrain data and blocked paths, so a mod that changes only the appearance of grass can still make a site look different.

## Placement test

Run from the repository root with GCC and pthreads in a POSIX shell or MSYS2 UCRT64. No game files or arguments are needed.

```sh
gcc -std=c11 -O2 tools/test_remaster_tree_placement.c runtime/remaster/remaster_tree_density.c -lpthread -o tree-placement-test.exe
./tree-placement-test.exe
```

The test prints `Tree placement checks passed` on success. It exercises synthetic grass, mixed terrain, blocked paths, all nine cells around the trunk and the Icelands exception. It checks both insertion routes. The table above comes from a separate offline run on unmodified terrain at all four settings, comparing original transforms and checking each added trunk against the texture maps. Neither check measures in-game visibility or movement.

## How sites work

**Verified static.** The generator reads resolved terrain, collision, navigation and placement files. It appends matrices to existing terrain batches. Within woods it uses a deterministic order and the same cell and type as a local tree. Opening sites may use a nearby batch across a cell boundary. A cross-cell instance depends on its source batch for loading. The original navigation meshes, map artwork, encounters, item trees and event objects are unchanged.

The compiled list in `runtime/remaster/remaster_tree_sites.inc` contains new transforms and lookup information. Coordinates are world metres, +Y up, +X right and +Z down on a top-down map. Angles are degrees. Y for an opening or a small piece is bare ground. Scenery has a separate fitted origin. All three skip an entry if resolved ground differs from its recorded height by more than 10 cm.

* `Opening` records contain the area number, source tile X + 16 × tile Z, model basename, X, Y, Z and yaw. Array order gives priority within an area. File Z runs opposite to world Z. A matching ordinary terrain batch and a known upright body are needed.
* `Scenery` records contain the area, minimum Logs and rocks percentage, zero-based donor row, model basename, position, Euler angles, uniform scale and expected ground. A passive local donor supplies the model and collision link. The new row has a separate ID. The generator verifies the complete original payload and every original row offset before publishing.
* `Low` records contain area, minimum percentage, painted model basename, X, Y, Z and yaw. These small pieces have no collision. A local slope fit tilts the basis using nine samples. Fifteen contact samples check clearance and burial. The renderer can query instances outside the camera view.

To add a group, choose a clear site and a matching local donor, then append records with a common threshold for coordinated props. Keep the original list order stable. Avoid active or harvestable models. Check all story variants, paths, camps, item points, spawners, concealment grass, water, cliffs, existing obstacles and navigation edges over the full footprint. Ground height alone cannot identify a bridge or roof. The opening list limits each circle of radius 60 m to six new opening trees. The woodland generator leaves a 4.30 m lane between trunk surfaces except inside isolated pairs. Single companions have at least 3.05 m between centres. Check both sliders at maximum together before accepting a site.

**Verified runtime for individual specimens.** Added ordinary trees and native props can block movement. Passes near a few trunks do not establish that every wild Pokémon can navigate around every added object. Test riding and pursuit from both sides, revisit after travel, and check shadows and distant scenery. Missing water or mountains can indicate a failed resident member load. Uncompressed members need a zero compression level and type.
