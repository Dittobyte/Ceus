# Ambient Particles

The graphics remaster includes a unified ambient particle system that adds subtle, painted atmospheric motion across all outdoor regions and reacts to player movement on land and in water. Falling leaves are drawn with the [painted trees](trees.md) and share this setting.

## Setting

- **Menu label:** `Ambient particles`
- **Config key:** `remaster_particles`
- **Range:** `0–200%` (step `5%`, default `100%`)
- **Description:** *"Falling leaves, seeds, fireflies and splashes. Zero turns them off."*
- **Behavior:** Only active when the main graphics remaster switch is enabled. At `0%`, no particle buffers, pipelines, or draw calls are created or submitted, and the rendered frame is unchanged.

## Effects

### Regional Atmosphere
- **Obsidian Fieldlands:** A few dandelion seeds drifting over meadows in the grass wind (about 7 on screen by day at 100%, 2 or 3 at night, none within 4.5 m of the camera; Jubilife Village has the same seeds, fewer still); tiny warm sunlit motes under trees in clear daylight (visible against the light).
- **Crimson Mirelands:** Soft low mist drifting over wet ground; sparse, calm mud bubbles that swell and pop.
- **Cobalt Coastlands:** Fine salty spray drifting inland along the shoreline wave band; fine sand skimming along beaches in the wind.
- **Coronet Highlands:** Wind-blown dust and small grass bits sweeping along ridges and slopes.
- **Alabaster Icelands:** Spindrift snow blowing off ridges; subtle glittering ice specks catching direct sunlight.

### Everywhere
- **Falling leaves:** Deciduous tree shedding and gust bursts carried by the shared grass wind, resting briefly on valid ground and rejected over roofs, water, and holes.
- **Fireflies:** Warm yellow-green fireflies in loose groups just above the grass tips and near trees or water at dusk and night in calm weather, each with slow wandering flight and its own gentle pulse cycle.
- **Flower petals:** Soft painted petals drifting from nearby flower patches in the wind. The flower-position source is isolated behind a provider callback (`remaster_particles_set_flower_provider`) so future dedicated flower models can supply exact positions and colors without shader changes.
- **Waterfall mist:** Soft rising mist wisps at the foot of waterfalls.
- **Kicked-up ground bits:** Small grass blades, dust, sand, mud, or snow kicked up behind the player or mount when running or riding on dry ground, matched to the surface type.
- **Water splashes:** Expanding foam splash ring and ballistic water droplets when walking, running, or riding through water, triggered only where feet actually contact the water surface and scaled by movement speed (walking capped around knee height; higher bursts reserved for running and water entry).

## Visual Rules

- **Painted and calm:** All particle shapes are procedural painted forms (plus the remaster's own leaf atlas for falling leaves), kept subtle with plenty of quiet moments. Nothing resembles item pick-up sparkles, creatures, or UI markers.
- **Shared wind and lighting:** Wind heading, strength, and gust waves match the painted grass and trees. Every non-firefly particle takes the scene's sun, sky, and distance/height fog (no glowing seeds in shade, no bright white snow at night). Only fireflies are self-lit.
- **Depth occlusion and soft fade:** Particles render into the main HDR scene target after water with hardware depth testing (hidden by geometry in front of them), near-camera fade, and soft depth fade where they intersect terrain or surfaces.

## Architecture & Performance

- **Single instanced draw call:** One graphics pipeline and one `vkCmdDraw(4, instanceCount, 0, 0)` call per frame cover all regional and universal ambient particles, water splashes, and kicked-up ground bits.
- **Fixed upper bound, zero per-frame allocation:** Ambient particle positions, drift, gust response, and fade cycles are evaluated deterministically in the vertex shader from a small UBO and a 97×97 terrain patch SSBO (uploaded only when the camera moves to a new grid cell). Only reactive player events (water splashes and footstep bursts) are queued into tiny fixed-size ring buffers on the CPU.
- **Budget target (1080p at 100%):** At most `0.30 ms` GPU and `0.10 ms` CPU in the worst-case scene.
- **Measured cost (1080p):**
  - In-game night field scene (`3,072` instances, view-cone density): **`0.012 ms` GPU** (`0.011–0.012 ms`) and **`0.062 ms` CPU** (`0.039–0.077 ms`) at **100%** (prior daytime `2,304`-instance baseline: `0.011 ms` GPU / `0.014 ms` CPU at 100%, `0.016 ms` GPU / `0.013 ms` CPU at 200%).
  - Standalone worst-case stress benchmark (`64` shedding deciduous trees + all ambient, splash, and footstep slots = `14,592`+ instances): **`0.120 ms` GPU p50** at **100%**; **`0.224 ms` GPU p50** at **200%**.
  - At **`0%`**: no pipeline, buffers, or draws are created or submitted (`0.000 ms`).

## Checking the seeds and the motion

```sh
python tools/test_remaster_particles.py           # checks
python tools/test_remaster_flowers.py             # petal sources and the clock's wrap, among others
python tools/test_remaster_particles.py --print   # shows the numbers
python tools/test_remaster_particles.py --print --shader old.vert.glsl --falling old_falling.inc  # another version
```

The test compiles the seed code of `particles.vert.glsl` as C++ (it needs `g++` or `clang++`, or `CXX`) and counts what a camera sees over a minute, from eight places and directions. It prints the seeds on screen, how many stand out, the tallest in pixels at 1080p, the nearest in metres and their total ink, and covers day, night, the village, 50%, 200%, 0%, storms, and the clock steps of 30, 45 and 60 FPS. Its ground is flat and empty, so the game, where grass and trees hide some, shows fewer. It does not run the fragment shader.

It then follows every ambient particle for two minutes at 60 Hz in each area with a camera that walks and turns, and counts particles that jump more than 0.5 m, appear or vanish in one frame, or slide back against the wind while they can be seen. The falling leaves of `falling.inc` are followed the same way. All must be 0. What keeps it so:

- Every life ends faded out, and every cell or square around the camera is faded out before it changes sides.
- A gust adds a bounded push (`driftTime`). It never scales the whole distance travelled, or old particles slide back as it passes.
- Each petal source keeps its slot, and changes flowers only while faded out (`remaster_particles_place_flowers`).
- All particles fade out for 2 s on each side of the field clock's restart, every 8,192 s (2 h 16 min).
- The gust phase wraps after 100 turns, and all its factors have two decimals, so that wrap does not show. Keep it so.

Seeds are a function of the remaster clock and the place only: nothing is spawned or stored, so they cannot pile up, and painted grass and flowers do not add any. To make them denser or thinner change `seedProb`, not `maxN` (a lower `maxN` empties whole strips of the meadow).

## Known Limits

- Existing weather particles (rain, falling snow, storms, fog) are left to the game's native effect system rather than duplicated; ambient particles instead thin out or adapt during rain and storms.
- Flower petal origins currently use a lightweight meadow-cell provider until dedicated remaster flower models publish exact per-flower positions.
- Waterfall mist uses per-area plunge-pool zones rather than live mesh extraction, so mist is limited to major outdoor waterfalls.
- Ground-material selection for kicked-up bits currently combines area and elevation heuristics; finer per-tile material maps can be plugged into the same surface flags without changing the shader interface.
