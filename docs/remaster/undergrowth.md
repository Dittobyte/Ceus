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

## Placement and rendering

The Fieldlands, Mirelands and Coastlands use the same terrain detail layers as short grass. The other areas keep the original ground cover. At field load, the tree generator records eligible one-meter cells in a bit mask. It excludes hiding grass and its neighbors, paths, steep slopes, protected events, item and NPC sites, water and rejected terrain. The renderer leaves the game's plant records, collision, navigation and saves untouched.

The renderer queries nearby tree instances, including extra scenery trees. A tree's stable ID seeds independent groups, with low plants close to the trunk, smaller companions around larger shrubs and fewer companions at the edge. At a clearing, the first group tries other directions around the trunk if its original side has no grass. Roots still need eligible ground. Raising the amount enables more groups without rerolling existing ones. The renderer checks each root against the mask and interpolated ground. It bins visible matrices by model for instanced draws. The outer half uses separate seeds. Density just outside the inner half is about a fifth to a quarter of the inner average per square meter and tapers to zero at the rim. A grid of nearby trunks prevents outer plants from appearing in another tree’s inner half. Both halves follow the amount setting. The renderer considers the nearest 512 trees. If more than 4,096 plants are visible, the nearest roots take priority.

The first painted grass draw in each camera pass supplies the view and depth state. The first material can change between frames. Undergrowth always uses the short grass lighting category so its shaded color stays consistent. The plants reuse the grass wind, gusts, foot trails and camera distance settings. They fade near tracked actors and the camera. A shrub can also fade if it crosses the sightline to an actor up to five meters behind it. The tree shader supplies the shared leaf texture, relief and pigment, and the game resolves shadows, fog and lighting. Plants receive shadows but cast none. Moving actors beyond the grass tracking limit and objects outside known placement tables may briefly overlap a plant.

## Small logs and rocks

With painted trees enabled, **Logs and rocks** sets the amount of low scenery separately from the undergrowth. It defaults to 100% and ranges from 0 to 200% in steps of 5. The settings key is `remaster_debris_amount`. Zero disables the extra pieces. This setting also works with the original grass. It can add details in open fields.

The placement service supplies grounded transforms for short logs, branches, flat rocks and small stones. These pieces use the camera passes only and fade from 32 to 40 meters. The draw accepts three models of each kind, at most 512 instances per frame. Each uses the tree vertex format with the second column's W set to -1 for the wood and stone shader. Keep new models below 35 cm and add the name to the allowed list in the renderer and placement service. These pieces do not block movement and cannot be collected.

## Make a plant

The undergrowth uses six CVM1 files in `runtime/remaster/painted/trees`. See [Painted trees and flowers](trees.md) for the format. Most plants stay between 22 and 61 cm. Some briers reach 1 m, with gaps between the branches so you can see through them. Bracken, dock and sedge use curved strips. The oldest bracken and dock fronds spread across the slope with their bases below ground. Their lighting follows local height, with a softer transition near the soil. The tallest sedge reaches 83 cm including the seed heads. Sedge adds a few light seed heads. The three briers have separate stems and leaf fans. The low and upright shrubs use existing scenery meshes. No atlas is rewritten. To add another plant, add a model file, register the basename and measured height in `remaster_undergrowth.c`, update the type count in the header, and select it in the group loop. Use meters with Y up and the origin at soil level. Keep low plants below knee height and the largest shrubs around waist height. Check every camera direction, hillside contact, the edge of hiding grass and the clearance around items.

## Check placement

Run `python tools/test_remaster_undergrowth.py` from the project root. The test uses synthetic trees and terrain. It checks all amount and distance steps, repeatable roots and colors, blocked and steep ground, a changing coverage map, the open field case, actor clearance and unsupported areas.

## Compare shots

For development, set `CEUS_UNDERGROWTH_COMPARE` to the path of a text file containing two integers, for example `100 12`. The renderer checks every eight eligible frames. Change it to `0 6` or `200 6` to compare the same view. Invalid or missing files restore the settings. `CEUS_VEG_TRACE=1` logs the visible count and placement time every 30 frames. `CEUS_GPUPROF_AT` marks the additional GPU draws in a selected frame. Use the [capture guide](shots.md) to compare matched viewpoints.
