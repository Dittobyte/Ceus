# 45 and 60 FPS modes (developer notes)

Ceus can draw the game at 45 or 60 frames per second while keeping the game world at its original 30 updates per second. All runtime logic lives in [`runtime/frame_rate.c`](../runtime/frame_rate.c) and [`runtime/frame_rate.h`](../runtime/frame_rate.h).

Without 45 or 60 FPS enabled (and without diagnostic switches), Ceus installs no frame-rate hooks and runs identically to 30 FPS mode.

## How it works

### T and I frames

The main loop runs once per picture, and a picture has one of two phases:

- **Frame T (tick):** every game clock slot runs normally (30 times per second). World logic, physics, AI, input, and menus advance by one full 1/30 s tick.
- **Frame I (in-between):** the world and field-object clock slots are set to zero before the job graph runs, so game logic and physics pause while the engine and drawing slot still renders a frame.

60 mode draws T I, two pictures for every tick. 45 mode draws T T I, three pictures for every two ticks.

### The schedule

One small piece of code serves every mode (`schedule_next()`). Game time is counted in 1/180 s: a tick is 6, and a picture goes on by 3 (60 mode), 4 (45) or 6 (30). Each picture moves the shown time on by one step. If that is past the newest tick, the world ticks first (frame T), else it is an extra picture (frame I). Two values of the current picture come out of it, and everything else uses them:

| | 60: T, I | 45: T, T, I |
|---|---|---|
| `frame_rate_blend()`: where the picture lies between the previous tick (0) and the newest (1) | 1/2, 1 | 2/3, 1/3, 1 |
| `frame_rate_step_units()`: game time since the last picture, in 1/180 s | 3, 3 | 4, 4, 4 |
| shown time in ticks | 1/2, 1 | 2/3, 1 1/3, 2 |

In 45 mode the ticks themselves are not even: they start 22 ms and then 44 ms apart, 30 a second on average. The picture doesn't show it, but buttons are read in the same rhythm.

### Smoothing and restoration

Drawing the finished tick twice would still look like 30 FPS. Instead, Ceus renders each picture at its own time between two ticks:

- On **frame T**, Ceus blends the previous tick and the newly finished tick (by `frame_rate_blend()`) for:
  - 3D perspective camera views (position and orientation quaternion, rebuilding the view matrix for all rendering, culling, shadow, and effect passes).
  - Moving mesh transforms (position, rotation quaternion, and scale).
  - Skeleton bone matrices (rebuilding and re-uploading the skinning matrices so limbs, hair, cloth, and held items move smoothly).
  - Particle emitters attached to moving objects or bones (reading the unmixed tick bone matrix first so emitter smoothing never double-blends).
  - Particle effect views (moved into the drawing clock slot so effects use the exact same blended camera as the main scene).
  - World-projected 2D HUD icons (mission waypoints, requests, map pins, satchels, Investigate/Talk prompts, enemy HP/vigilance plates, NPC floating speech popups, battle target plates, and the capture reticle: the brackets around a targeted Pokémon and the level mark in them): Ceus tracks each icon's 3D world position, screen-space offset, and optional vertical clamp across consecutive ticks and re-projects active panes against the active 3D perspective camera before 2D layout build and draw on both frame T and frame I (`runtime/hud_smooth.h`). Moving targets blend on frame T (with a `4.0`-unit warp cut) and snap to the exact tick on frame I; the reticle is one pane for every target, so a new target starts over where it is instead of sliding there from the last one; destroyed panes are evicted immediately and all tracked entries clear on map jumps or resets.
- On **frame I**, Ceus draws the exact finished tick (with the camera turned on by a stick that moved since, see below).
- Before every frame starts, Ceus restores any blended camera views and skeleton bone buffers back to their exact unmixed tick values. Game logic, physics, and collision always read untouched 30 Hz world state.

### The camera follows the stick in every picture

The world ticks 30 times a second, and the game reads the right stick once a tick. The mouse camera is a right stick to the game, so the same goes for the mouse. Frame T already shows the tick's stick: the blended picture contains the turn up to its own time. Without more, a stick that moved just after the tick would wait for the next frame T: one picture (16.7 ms at 60, 22.2 ms at 45).

So before frame I, `cam_turn_now()` reads the stick again. If it changed, it works out the tick's turn a second time from where it began, by the game's own function (`main+193d16c`: speed setting, inverted axes, dead zone, build-up and run-out included). The camera takes the difference for the part of the tick that frame I adds: 1/2 at 60, 2/3 at 45. That is the turn of a game that reads the stick once per picture.

- It changes the game's own camera angle, not only the picture. The next tick goes on from what the player saw, and its blend starts there, so nothing jumps back.
- A stick at rest or held still changes nothing: every picture is the same as without it.
- Only the camera does this. Walking, throws, menus and everything else still read the controller 30 times a second.
- It leaves out cameras that don't take the stick in that tick (story scenes), a camera moving to another mode or being reset, map loads, and the picture after a dropped frame I.
- The camera's wall check has run for the tick and isn't repeated. Beside a wall, one picture can show the camera at most half a tick's turn (1.9° at 60) from where the check left it.
- Replays of `CEUS_RECORD_INPUT` recordings hold what the game read each tick, so the camera can end up turned slightly differently than in the recorded run. `CEUS_SMOOTH60_CAM=0` while recording and replaying avoids it.

`CEUS_SMOOTH60_CAM=0` turns it off.

### Cut rules

Blending is skipped automatically whenever consecutive ticks are not continuous, preventing objects or cameras from sliding across the scene:

- **Map loads and transitions:** all camera, object, skeleton, and emitter history is cleared while a map jump is active.
- **New or recycled entries:** first appearance of a camera view, mesh, skeleton, or emitter (tracked by generation counter / consecutive tick check).
- **Camera cuts:** non-perspective (orthographic) views, projection mode changes, field-of-view or aspect-ratio changes above `0.01`, near-plane changes above `0.05`, camera moves over `3.0` units in one tick, or rotations over `30` degrees in one tick.
- **Object and emitter cuts:** moves over `4.0` units in one tick, rotations over `90` degrees in one tick, or scale changes over `50%` in one tick.
- **Skeleton cuts:** any bone moving over `1.5` units in model space in a single tick.

### Private clocks and render-pass scaling

Parts of the game that advance per drawn frame or need smooth animation are adjusted so they run at the same real-world speed as 30 FPS:

- **Effects and 2D UI layouts:** each receives a private guest-memory clock set to one picture (two after a dropped frame I), so particles and UI animations run smoothly without running fast.
- **Effects in 45 mode:** the game cuts an effect step down to whole 60ths of a second. One picture is 1 1/3 of them, which would play every effect at 3/4 speed. So in 45 mode its clock says one 60th, and a hook behind the cut (scoped strictly to calls from the effect step so direct/other calls are never rescaled) multiplies it by the real 1 1/3 (or 2 2/3 after a dropped frame I).
- **Water, sky, exposure, flash, and screen noise:** per-frame increments for water time, cloud/star scroll, eye-adaptation exposure, flash dimming, and screen noise are scaled to the picture's share of a tick (1/2 in 60 mode, 2/3 in 45). The flash hold is a whole number of pictures: 3 at 30, 6 at 60, 5 at 45 (4.5 rounded up, 11 ms longer).
- **Remaster (water, grass, trees, particles):** `runtime/remaster/remaster_scene.c` counts its clock in the same 1/180 s and blends the bodies in water and grass by the same weight.
- **Dynamic resolution budget:** the game's dynamic resolution controller compares GPU time against a 33.3 ms budget. Ceus passes it twice the GPU time in 60 mode and 1.5 times in 45, on every frame (including during drops), so the controller targets 16.7 or 22.2 ms cleanly without oscillating.
- **Status screen chart:** the status chart normally commits only on world ticks; on frame I, Ceus replays the commit if the status view is still alive (guarded by destructor eviction and vtable/state checks) so the chart does not flicker.

### Pacing

`pace_present()` paces pictures to `frame_rate_period_ns()`: 33.3, 22.2 or 16.7 ms. `frame_rate_vsyncs()` is a whole number for the game's own present interval: `2` in 30 mode, `1` in 45 and 60. Use the period, not this number, for a time budget.

When a frame is late, Ceus leaves out a single frame I, never a tick T: if less than 8 ms (11 ms in 45 mode) remain before the next tick is due, that tick runs instead, and the next frame I is tried again at once. The game's speed stays right. If early for that tick, Ceus sleeps until it is due, so the world never runs faster than real time.

After a dropped frame I, 45 mode shows the next tick at its usual place, two steps on. 60 mode draws that tick unblended, and the frame I after it shows the same again.

A tick that is later than 40 ms in 45 mode (30 ms in 60) counts as a stall: the world goes on from there and doesn't catch up. Anything shorter is caught up by leaving out frames I, so the speed stays right as long as a picture takes less than a tick (33 ms).

**45 on different displays:**

- **VRR (FreeSync / G-Sync / HDMI VRR):** the display follows and every picture stays 22.2 ms. A display whose VRR range starts above 45 Hz uses LFC to show each picture twice (90 Hz), which is just as even.
- **90 Hz / 180 Hz fixed:** exact integer multiples (`2` or `4` refreshes per picture, 22.2 ms each) — completely even.
- **120 Hz fixed without VRR:** 22.2 ms is 2 2/3 refreshes: pictures stay for 3, 3 and 2 refreshes (25.0, 25.0, 16.7 ms — mild 8.3 ms variance).
- **60 Hz fixed without VRR (hardware limit):** 45 FPS produces 3 unique pictures across 4 display refreshes (`45 / 60 = 3 / 4`). By the pigeonhole principle, the only whole-refresh cadence with VSync on is `(1, 1, 2)` refreshes (16.7, 16.7, 33.3 ms) — a 2:1 hold-time ratio every 66.7 ms that produces visible 15 Hz judder. No software pacing cadence can eliminate this without tearing (VSync off) or changing the frame rate, so 30 or 60 is the better choice on fixed 60 Hz non-VRR screens.

Ceus hands the pictures over evenly at 22.2 ms in every case and leaves scanout to the display.

### Auto resolution and no fallback to 30 FPS

There is **no automatic fallback** that lowers the chosen frame rate to 30 FPS. Versions up to 0.30.0 had one, and a single hitch such as closing a menu set it off. Instead, `resolution = dynamic` (**Auto**, `runtime/nvn/output_scale.c`) scales internal resolution while keeping the chosen 30, 45, or 60 FPS target:

- **Faster recovery from the floor:** when a heavy scene ends, Auto probes one step up sooner from the floor (2x wait instead of 3x while backoff is small) and, once a climb from the floor (or two consecutive steps up) holds cleanly without late frames, sheds the doubt multiplier and halves the backoff wait on each step up — recovering from 0.45 to 1.00 in ~30–40 s instead of ~2 min, while keeping full backoff when a probe fails so edge loads never oscillate.
- **Fresh start on area change:** `output_scale_on_area_change()` resets Auto resolution to `1.00` and clears backoff/streaks when a map jump finishes, so a heavy area never carries a lowered scale or long cooldown into a new area.
- **CPU- and display-bound detection without probing:** when Vulkan per-frame wait splits (`DynSplit`: GPU waits `w_slot + w_other`, display waits `w_acquire + w_present`) are available, Auto detects when CPU work alone misses the frame period and exceeds GPU time (or when display wait holds frames back while the GPU already fits the period) and stays at full resolution immediately instead of wasting ~6 s probing a lower resolution first. Backends without `DynSplit` keep the probe-and-undo safety net.
- **Stats line (`pace_label()`):** `pace.c` exposes `pace_label()` returning `"30"`, `"45"`, or `"60"` for the active target so renderer stats lines report the real pacing mode rather than always printing `"pace 30"`.

## Setting

On Windows and Linux x86-64 (including the AppImage), start Ceus with game update 1.1.1. Press **D-pad Up** in the game, open **Settings > Video > Frame rate**, choose **30** (default), **45** or **60** and restart Ceus. This setting is in the game. You won't find it in Dittobyte Launcher. Unsupported builds hide the row and run at 30 FPS.

With Ceus closed, you can also set `frame_rate = 45` in `ceus.ini`. Valid values are `30`, `45` and `60`. Other values select 30.

The mode is read once at startup and cached for the process lifetime. Changing the setting while playing takes effect on the next start so pacing, VSync interval, and dynamic resolution never half-switch mid-run.

Legacy keys from the old 60 FPS mode (`fps60`, `fps60_lock`, `framegen`) are always kept disabled and never turn 60 FPS mode on.

## Environment variables

All frame-rate switches are optional developer overrides. None are required for normal play.

| Variable | Values | What it does |
|---|---|---|
| `CEUS_SMOOTH60` | `1`, `45` or `0` | 60, 45 or 30 FPS. Overrides `frame_rate` from `ceus.ini`. Read once at startup; ignored on unsupported platforms. |
| `CEUS_SMOOTH60_CAM` | `1` (default) or `0` | The camera follows the right stick and the mouse in every picture (`1`), or 30 times a second with the world (`0`). 45 and 60 FPS modes only. Read once at startup. |
| `CEUS_SMOOTH60_HUD` | `1` (default) or `0` | Enables (`1`, default) or disables (`0`) world-projected 2D HUD icon smoothing in 45 and 60 FPS modes. Read once at startup. |
| `CEUS_SMOOTH60_LOG` | `1` | Prints `[smooth60]` summary lines every 10 s and lists frame-I component classes on exit. Works in every mode for A/B comparison. Installs counter hooks only when set. |
| `CEUS_SMOOTH60_NO_DROP` | `1` | Never leaves out frame I. Use for deterministic frame-by-frame screenshot bursts. |
| `CEUS_SMOOTH60_CSV` | `<path>` | Writes one CSV line per drawn frame (zero cost when unset). Works in every mode. |
| `CEUS_SMOOTH60_BONE` | `<index>` | Selects which player skeleton bone index is written to the CSV (default `10`, or the last bone if the skeleton has fewer). |
| `CEUS_SPEED_LOG` | `<seconds>` | Interval in seconds between `[speed]` log lines (default `10`; `0` disables). |
| `CEUS_FORCE_PRESENT` | `1` | Forces real Vulkan swapchain presentation in hidden 45 and 60 FPS test windows (`CEUS_HIDDEN=1`). Normally skipped there (unless `CEUS_WINDOW_SHOT` is set) because 30 Hz virtual displays throttle `vkAcquireNextImageKHR` to 30 Hz even in immediate mode; full GPU rendering and screenshots still run without it. |

### Example: capture 60 FPS metrics and consecutive frames

From Git Bash (Windows) or a shell (Linux), using scratch paths so player saves and settings are untouched:

```sh
CEUS_SMOOTH60=1 \
CEUS_SMOOTH60_LOG=1 \
CEUS_SMOOTH60_NO_DROP=1 \
CEUS_SMOOTH60_CSV=/tmp/smooth60.csv \
CEUS_SCREENSHOT_DIR=/tmp/shots60 \
CEUS_SCREENSHOT_FROM=900 \
CEUS_SCREENSHOT_EVERY=1 \
CEUS_SETTINGS=/tmp/test.ini \
CEUS_SAVE_DIR=/tmp/save-copy \
CEUS_HIDDEN=1 CEUS_NO_AUDIO=1 CEUS_NO_USER_INPUT=1 \
./Ceus PATH/extracted --play
```

For a 30 FPS baseline with the same CSV columns, set `CEUS_SMOOTH60=0` instead of `1`.

### Recording wind

`CEUS_CAPTURE_WIND=1` enables a developer hook for scheduled screenshots
and live shot requests on supported x86-64 Windows and Linux builds.
A requested frame uses 1/30, 1/45 or 1/60 second according to the active mode.
The hook adjusts wind's previous timestamp and leaves the shared renderer
clock alone. The update stores the real timestamp for the next frame.
This avoids accumulating a time debt during slow PNG writes. Frames
after the last shot use elapsed time again, including any remaining
write latency. The hook does not change other animations or force a
frame rate.

`CEUS_WIND_LOG=1` enables the same hook for measurement. Used alone it
only logs the real update. Both switches default to off. Normal play
installs no wind hook. Run `python tools/test_pace.py` for the synthetic
clock checks. See [recording instructions](remaster/shots.md#wind-timing-in-recordings).

## CSV columns (`CEUS_SMOOTH60_CSV`)

The file begins with a header line and emits one row per presented frame from `pace_present()`, using a short FIFO snapshotted at the end of the render job so each row matches the exact frame number written to screenshot filenames.

| Column(s) | Meaning |
|---|---|
| `frame` | Drawn frame number (matches `CEUS_SCREENSHOT_EVERY` numbering). |
| `phase` | `T` (world tick) or `I` (in-between frame). In 30 mode every row is `T`. |
| `drop_i` | `1` if the preceding frame I was dropped; `0` otherwise. |
| `cam_x`, `cam_y`, `cam_z` | Drawn 3D perspective camera world position. |
| `cam_fx`, `cam_fy`, `cam_fz` | Drawn 3D perspective camera forward unit vector. |
| `player_x`, `player_y`, `player_z` | Drawn player mesh world position (zero outside the field). |
| `bone_x`, `bone_y`, `bone_z` | Drawn translation of the tracked player bone in model space (`CEUS_SMOOTH60_BONE`, default `10`). |
| `vfx_cam_x`, `vfx_cam_y`, `vfx_cam_z` | Camera position copied into the primary particle/effect view. |
| `blend` | The picture's weight (`frame_rate_blend()`). Tells the two kinds of T in 45 mode apart. |

Pass this CSV directly to `tools/playtest/smoothness.py --csv` (see [Smoothness analysis](testing/smoothness.md)).

## Reading `[smooth60]` and `[speed]` logs

### `[speed]` (on by default every 10 s)

```text
[speed] 10 s: game time 1.00x real time (300 game frames, 33.3 ms each), 60.0 fps drawn, 60.0 fps on screen, clock 30 ticks / 60 fps (smooth60), present interval 1 (paced), vsync on
```

- **game time vs real time:** should stay near `1.00x` in both 30 and 60 mode (`300` game frames per 10 s).
- **fps drawn:** should read `~60.0` in steady 60 mode and `~45.0` in 45 mode.

### `[smooth60]` (when `CEUS_SMOOTH60_LOG=1`)

Every 10 seconds, two summary lines are printed:

1. **Rates line:**
   - `drawn`, `ticks`, `inter`, `drop_i`: presented frames, world ticks, in-between frames, and dropped frame-I count. In healthy 60 mode expect `drawn ~60/s`, `ticks ~30/s`, `inter ~30/s`, `drop_i 0`; in 45 mode `drawn ~45/s`, `ticks ~30/s`, `inter ~15/s`.
   - Five job-counter pairs:
     - sequencer/logic job (`~30/s` in both 30 and 60 mode)
     - physics step (`~30/s` and `s0` sum `~1.000s/s` in both modes)
     - render job (`~60/s` in 60 mode, `~30/s` in 30 mode)
     - 2D layout step (`~60/s` in 60 mode, `~30/s` in 30 mode)
     - particle/effect step (`~60/s` in 60 mode, `~30/s` in 30 mode)
2. **`step3:` line:**
   - `water_dt`, `cloud_dt`, `star_dt`, `exp_a`: real-time advance rates for water, clouds, stars, and the adjusted exposure factor. Water/cloud/star rates per second should match 30 mode.
   - `cam`, `obj`, `skel`, `emit` `mix/cut` counts and `vfx_view` count: how many transforms were smoothly blended vs cut. During steady movement, `mix` rises while `cut` stays near zero; warps and scene transitions increment `cut`.

In 60 mode, `[smooth60]` also prints a summary of every component class that executed `Update` or `LateUpdate` on frame I (both periodically and at exit) so any component unexpectedly running outside the paused slots can be spotted.

## Testing a change

1. **Unit tests (no game build needed beyond each test's small C harness):**
   - `python tools/test_pace.py` — pacing slots and frame-period logic, and `tools/test_frame_rate.c`: the real hooks of each mode on a stand-in for the game with a simulated clock. It checks that the capture reticle is where each picture's camera sees its target (also when the target changes or is lost), and the pattern, that every picture moves by exactly the time its clocks got, game time per second, late frames, stalls, area changes and a PC that is always too slow. `test_frame_rate 60 trace` prints every value of an uneven run, to compare two versions of the code with `diff`.
   - `python tools/test_dynres.py` — Auto resolution controller simulation (`test_dynres.c` and `test_dynres_clock.c`): fixed-speed and dynamic-clock GPUs at 30, 45, and 60 FPS, fast floor recovery, area-change resets, CPU/display-bound detection via `DynSplit` (plus fallback without it), and zero-oscillation checks.
   - `python -m unittest discover -s tools/remaster -p test_shots.py` — capture tooling (`tools/remaster/shots.py`), including 30, 45, and 60 FPS clip encoding and validation.
   - `python tools/test_settings.py` — `frame_rate = 30|60` ini parsing, defaults, and legacy `fps60 = 0` enforcement.
   - `python tools/test_settings_api.py` — in-game settings row labels, descriptions, choices, and restart flag.
   - `python tools/test_hook.py` — runtime hook installation and chaining.
   - `tools/test_hud_smooth.c` — standalone C11 unit test for `runtime/hud_smooth.h` (`clang -std=c11 -O2 -Wall -Wextra -Werror tools/test_hud_smooth.c`): verifies `CEUS_SMOOTH60_HUD` parsing, a pane that changes its subject, static waypoint re-projection across moving cameras, moving-target interpolation and warp cuts, vertical clamps and screen offsets, behind-camera/near-zero depth guards, eviction, clearing, stale-tick snaps, and table capacity LRU eviction.
2. **Smoothness verification on captured frames:**
   - Record consecutive PNGs and a `CEUS_SMOOTH60_CSV` file during a steady walk and camera turn, then run `tools/playtest/smoothness.py` (see [Smoothness analysis](testing/smoothness.md)).
   - Check that camera, player, bone, and VFX camera steps are approximately equal on T and I frames (`I/T` ratio near `1.0`; in 45 mode also compare the two kinds of T by the CSV column `blend`) and that world speed (`[speed]` `1.00x`) and end positions match 30 FPS.

## Known limits

- **45 FPS live-game verification:** the schedule, blending, clocks, scoped effect-step scaling (`1 1/3` / `2 2/3` 60ths), and `shots.py` 45 FPS capture are verified in unit simulations. What still requires live-game verification: confirming in-game `nn::vfx` `.ptcl` particle emission counts and visual steadiness with fractional `1.333` 60ths steps and two consecutive ticks (`T T I`).
- **World-placed UI icons:** mission waypoints, requests, map pins, satchels, Investigate/Talk prompts, enemy HP/vigilance plates, NPC floating speech popups, battle target plates, and the capture reticle are re-projected smoothly at 45/60 FPS (`CEUS_SMOOTH60_HUD=1`, default). Behind-camera edge indicators and any other world-placed 2D overlays outside those systems still update at 30 Hz.
- **Restart required:** switching between 30, 45 and 60 applies on the next start. An in-place game reboot preserves the active mode and resets all smoothing caches cleanly.
- **Platform and game version:** only supported on Windows and Linux x86-64 with game update 1.1.1. On macOS, non-x86-64 builds, or other build IDs, Ceus stays at 30 FPS and hides the setting.
- **Deterministic lab mode:** `--lab` full mode forces `CEUS_SMOOTH60=0` so runs stay reproducible.

## Adding a new hook

`runtime/frame_rate.c` follows an **all-or-nothing** contract:

1. **Install before the job-graph hook:** `frame_rate_boot()` installs every required hook (one more in 45 mode) before hooking the job-graph entry point that alternates T and I frames. Chain every new required hook into the same `ok = ok && game_hook(...)` sequence. If any single hook fails, `frame_rate_boot()` logs the failure and clears `g_mode` to `0` so the game runs cleanly at 30 FPS rather than half-installed.
2. **Zero impact in 30 mode:** never install gameplay-altering hooks when `smooth` is false (diagnostic hooks install only when `CEUS_SMOOTH60_LOG=1` or `CEUS_SMOOTH60_CSV` is set, or when the recording tools above request them).
3. **Reset cleanly on in-place reboot:** clear any cached guest pointers, handles, or host-side history tables inside `RT_ON_RESET(frame_rate_reset)`. Never dereference guest pointers during reset because the guest heap is already being torn down.
4. **Restore mutated guest state:** if a hook modifies guest memory for frame T, restore the exact unmixed tick value before the next frame runs (or guard against stale pointers with destructor hooks / live checks).
5. **Keep `GAMELIB_ID` untouched:** implement 60 FPS changes strictly via runtime hooks—never edit the code generator, `cpu.h`, `simd*.h`, `gamelib.h`, or `hle_symbols.txt`, which would force players to recompile the game.
