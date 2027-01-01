# Tree placement and ground details

**Verified offline on the supported 1.1.1 data.** Tree density counts ordinary terrain trees. At 100% the game receives its original terrain tree records. Logs and rocks has a separate 0–200% scale. At 0 both solid props and small visual details are absent. Disable Trees and restart to remove all additions. No placement data goes into the save. A player can still save a position beside or on top of a new object. Use clear ground before changing settings.

Density adds the nearest whole number of trees to the requested percentage of the original count, up to each area's limit. The 160% upper setting rounds the largest limit up to the next five. First come scattered groups in openings, then trees around existing woods. Increasing a setting retains the earlier choices.

| Area | 100% | 125% | 150% | 160% | Opening additions | Woods additions | First thicker woods | Actual limit |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Obsidian Fieldlands | 1,379 | 1,724 | 2,069 | 2,195 | 59 | 757 | 105% | 159.17% |
| Crimson Mirelands | 1,974 | 2,274 | 2,274 | 2,274 | 39 | 261 | 103% | 115.20% |
| Cobalt Coastlands | 789 | 986 | 1,032 | 1,032 | 22 | 221 | 103% | 130.80% |
| Coronet Highlands | 736 | 920 | 1,057 | 1,057 | 18 | 303 | 103% | 143.61% |
| Alabaster Icelands | 614 | 768 | 854 | 854 | 71 | 169 | 112% | 139.09% |

Jubilife Village stays at 60. These are placement counts. Streaming, visibility, distance and the current scene determine what is drawn.

## How sites work

**Verified static.** The generator reads resolved terrain, collision, navigation and placement files. It appends matrices to existing terrain batches. Within woods it uses a deterministic order and the same cell and type as a local tree. Opening sites may use a nearby batch across a cell boundary. A cross-cell instance depends on its source batch for loading. The original navigation meshes, map artwork, encounters, item trees and event objects are unchanged.

The compiled list in `runtime/remaster/remaster_tree_sites.inc` contains new transforms and lookup information. Coordinates are world metres, +Y up, +X right and +Z down on a top-down map. Angles are degrees. Y for an opening or a small piece is bare ground. Scenery has a separate fitted origin. All three skip an entry if resolved ground differs from its recorded height by more than 10 cm.

* `Opening` records contain the area number, source tile X + 16 × tile Z, model basename, X, Y, Z and yaw. Array order gives priority within an area. File Z runs opposite to world Z. A matching ordinary terrain batch and a known upright body are needed.
* `Scenery` records contain the area, minimum Logs and rocks percentage, zero-based donor row, model basename, position, Euler angles, uniform scale and expected ground. A passive local donor supplies the model and collision link. The new row has a separate ID. The generator verifies the complete original payload and every original row offset before publishing.
* `Low` records contain area, minimum percentage, painted model basename, X, Y, Z and yaw. These small pieces have no collision. A local slope fit tilts the basis using nine samples. Fifteen contact samples check clearance and burial. The renderer can query instances outside the camera view.

To add a group, choose a clear site and a matching local donor, then append records with a common threshold for coordinated props. Keep the original list order stable. Avoid active or harvestable models. Check all story variants, paths, camps, item points, spawners, concealment grass, water, cliffs, existing obstacles and navigation edges over the full footprint. Ground height alone cannot identify a bridge or roof. The opening list limits each circle of radius 60 m to six new opening trees. The woodland generator leaves a 4.30 m lane between trunk surfaces except inside isolated pairs. Single companions have at least 3.05 m between centres. Check both sliders at maximum together before accepting a site.

**Verified runtime for individual specimens.** Added ordinary trees and native props can block movement. Passes near a few trunks do not establish that every wild Pokémon can navigate around every added object. Test riding and pursuit from both sides, revisit after travel, and check shadows and distant scenery. Missing water or mountains can indicate a failed resident member load. Uncompressed members need a zero compression level and type.
