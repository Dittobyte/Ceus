# 60 FPS mode (developer notes)

Ceus can draw the game at 60 frames per second while keeping the game world at its original 30 updates per second. All runtime logic lives in [`runtime/frame_rate.c`](../runtime/frame_rate.c) and [`runtime/frame_rate.h`](../runtime/frame_rate.h).

Without 60 FPS enabled (and without diagnostic switches), Ceus installs no frame-rate hooks and runs identically to 30 FPS mode.

## How it works

### Alternating T and I frames

In 60 FPS mode, the main loop runs at 60 Hz and alternates two frame phases:

- **Frame T (tick):** every game clock slot runs normally (30 times per second). World logic, physics, AI, input, and menus advance by one full 1/30 s tick.
- **Frame I (in-between):** the world and field-object clock slots are set to zero before the job graph runs, so game logic and physics pause while the engine and drawing slot still renders a frame.

### Midpoint smoothing and restoration

Drawing the finished tick twice would still look like 30 FPS. Instead, Ceus renders halfway between ticks:

- On **frame T**, Ceus blends the previous tick and the newly finished tick halfway (0.5) for:
  - 3D perspective camera views (position and orientation quaternion, rebuilding the view matrix for all rendering, culling, shadow, and effect passes).
  - Moving mesh transforms (position, rotation quaternion, and scale).
  - Skeleton bone matrices (rebuilding and re-uploading the skinning matrices so limbs, hair, cloth, and held items move smoothly).
  - Particle emitters attached to moving objects or bones (reading the unmixed tick bone matrix first so emitter smoothing never double-blends).
  - Particle effect views (moved into the drawing clock slot so effects use the exact same blended camera as the main scene).
- On **frame I**, Ceus draws the exact finished tick.
- Before every frame starts, Ceus restores any blended camera views and skeleton bone buffers back to their exact unmixed tick values. Game logic, physics, and collision always read untouched 30 Hz world state.

### Cut rules

Blending is skipped automatically whenever consecutive ticks are not continuous, preventing objects or cameras from sliding across the scene:

- **Map loads and transitions:** all camera, object, skeleton, and emitter history is cleared while a map jump is active.
- **New or recycled entries:** first appearance of a camera view, mesh, skeleton, or emitter (tracked by generation counter / consecutive tick check).
- **Camera cuts:** non-perspective (orthographic) views, projection mode changes, field-of-view or aspect-ratio changes above `0.01`, near-plane changes above `0.05`, camera moves over `3.0` units in one tick, or rotations over `30` degrees in one tick.
- **Object and emitter cuts:** moves over `4.0` units in one tick, rotations over `90` degrees in one tick, or scale changes over `50%` in one tick.
- **Skeleton cuts:** any bone moving over `1.5` units in model space in a single tick.

### Private 60 Hz clocks and render-pass scaling

Parts of the game that advance per drawn frame or need 60 Hz animation are adjusted so they run at the same real-world speed as 30 FPS:

- **Effects and 2D UI layouts:** each receives a private guest-memory clock set to 1/60 s on normal 60 Hz frames (or 1/30 s after a dropped frame I), so particles and UI animations run smoothly at 60 Hz without doubling speed.
- **Water, sky, exposure, flash, and screen noise:** per-frame increments for water time, cloud/star scroll, eye-adaptation exposure, flash dimming, and screen noise are scaled to half-tick steps on 1/60 s frames.
- **Dynamic resolution budget:** the game's dynamic resolution controller compares GPU time against a 33.3 ms budget. In 60 FPS mode, Ceus doubles the GPU time passed to that step on every frame (including during drops) so the controller targets 16.7 ms cleanly without oscillating.
- **Status screen chart:** the status chart normally commits only on world ticks; on frame I, Ceus replays the commit if the status view is still alive (guarded by destructor eviction and vtable/state checks) so the chart does not flicker.

### Pacing and fallback to an even 30 FPS

`pace_present()` paces loops to 1/60 s (or 1/30 s while in 30 FPS fallback), with `frame_rate_vsyncs()` returning `1` in 60 mode and `2` in 30 mode.

When the PC falls behind:

1. **Drop frame I, never frame T:** if less than the adaptive margin (8–16 ms, based on an EMA of busy frame time) remains before the next 30 Hz tick deadline, Ceus drops frame I and runs the next tick T instead. If early for that deadline, it sleeps until the tick is due so the world never runs faster than real time.
2. **Hysteresis to an even 30 FPS:** if 2 or more frame-I drops happen within an 8-tick window, Ceus switches to an even 30 FPS hold instead of an uneven 40–50 FPS mix. The hold starts at 2.0 s (60 ticks) and backs off up to 10.0 s (300 ticks) on repeated fallbacks.
3. **Recovery:** once the hold expires and frame busy time stays under 13 ms for 20 consecutive ticks, Ceus returns to 60 FPS. After 60 consecutive drop-free ticks, the backoff resets to 2.0 s.

## Setting

Players choose the frame rate in three places:

- **`ceus.ini`**: `frame_rate = 30` (default) or `frame_rate = 60`. Any other value is treated as `30`.
- **In-game**: **Settings > Video > Frame rate** (hidden on platforms where 60 FPS hooks are unsupported).
- **Dittobyte Launcher**: **Settings > Video > Frame rate** (available for Ceus 0.30.0 and newer).

The mode is read once at startup and cached for the process lifetime. Changing the setting while playing takes effect on the next start so pacing, VSync interval, and dynamic resolution never half-switch mid-run.

Legacy keys from the old 60 FPS mode (`fps60`, `fps60_lock`, `framegen`) are always kept disabled and never turn 60 FPS mode on.

## Environment variables

All frame-rate switches are optional developer overrides. None are required for normal play.

| Variable | Values | What it does |
|---|---|---|
| `CEUS_SMOOTH60` | `1` or `0` | Overrides `frame_rate` from `ceus.ini`. Read once at startup; ignored on unsupported platforms. |
| `CEUS_SMOOTH60_LOG` | `1` | Prints `[smooth60]` summary lines every 10 s and lists frame-I component classes on exit. Works in both 30 and 60 mode for A/B comparison. Installs counter hooks only when set. |
| `CEUS_SMOOTH60_NO_DROP` | `1` | Disables dropping frame I and the even-30 fallback. Use for deterministic frame-by-frame screenshot bursts. |
| `CEUS_SMOOTH60_CSV` | `<path>` | Writes one CSV line per drawn frame (zero cost when unset). Works in both 30 and 60 mode. |
| `CEUS_SMOOTH60_BONE` | `<index>` | Selects which player skeleton bone index is written to the CSV (default `10`, or the last bone if the skeleton has fewer). |
| `CEUS_SPEED_LOG` | `<seconds>` | Interval in seconds between `[speed]` log lines (default `10`; `0` disables). |
| `CEUS_FORCE_PRESENT` | `1` | Forces real Vulkan swapchain presentation in hidden 60 FPS test windows (`CEUS_HIDDEN=1`). Normally skipped in hidden 60 mode (unless `CEUS_WINDOW_SHOT` is set) because 30 Hz virtual displays throttle `vkAcquireNextImageKHR` to 30 Hz even in immediate mode; full GPU rendering and screenshots still run without it. |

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
A requested frame uses 1/30 or 1/60 second according to the active mode.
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

Pass this CSV directly to `tools/playtest/smoothness.py --csv` (see [Smoothness analysis](testing/smoothness.md)).

## Reading `[smooth60]` and `[speed]` logs

### `[speed]` (on by default every 10 s)

```text
[speed] 10 s: game time 1.00x real time (300 game frames, 33.3 ms each), 60.0 fps drawn, 60.0 fps on screen, clock 30 ticks / 60 fps (smooth60), present interval 1 (paced), vsync on
```

- **game time vs real time:** should stay near `1.00x` in both 30 and 60 mode (`300` game frames per 10 s).
- **fps drawn:** should read `~60.0` in steady 60 mode, or `~30.0` while in even-30 fallback.

### `[smooth60]` (when `CEUS_SMOOTH60_LOG=1`)

Every 10 seconds, two summary lines are printed:

1. **Rates line:**
   - `drawn`, `ticks`, `inter`, `drop_i`: presented frames, world ticks, in-between frames, and dropped frame-I count. In healthy 60 mode expect `drawn ~60/s`, `ticks ~30/s`, `inter ~30/s`, `drop_i 0`.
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

Fallback transitions log explicitly:

```text
[smooth60] falling back to even 30 fps for 2.0 s (2 drops in 8 ticks)
[smooth60] frame time recovered; returning to 60 fps
```

## Testing a change

1. **Unit tests (no game build needed beyond each test's small C harness):**
   - `python tools/test_pace.py` — pacing slots and frame-period logic.
   - `python tools/test_dynres.py` — dynamic resolution budget behavior with doubled GPU time and dropped frames.
   - `python tools/test_settings.py` — `frame_rate = 30|60` ini parsing, defaults, and legacy `fps60 = 0` enforcement.
   - `python tools/test_settings_api.py` — in-game settings row labels, descriptions, choices, and restart flag.
   - `python tools/test_hook.py` — runtime hook installation and chaining.
2. **Smoothness verification on captured frames:**
   - Record consecutive PNGs and a `CEUS_SMOOTH60_CSV` file during a steady walk and camera turn, then run `tools/playtest/smoothness.py` (see [Smoothness analysis](testing/smoothness.md)).
   - Check that camera, player, bone, and VFX camera steps are approximately equal on T and I frames (`I/T` ratio near `1.0`) and that world speed (`[speed]` `1.00x`) and end positions match 30 FPS.

## Known limits

- **World-placed UI icons:** the Investigate prompt, lock-on reticles, alert marks, speech bubbles, and overhead icons still update at 30 Hz and can lag slightly behind the smoothed camera during fast turns.
- **Restart required:** switching between 30 and 60 applies on the next start. An in-place game reboot preserves the active mode and resets all smoothing caches cleanly.
- **Platform and game version:** only supported on Windows and Linux x86-64 with game update 1.1.1. On macOS, non-x86-64 builds, or other build IDs, Ceus stays at 30 FPS and hides the setting.
- **Deterministic lab mode:** `--lab` full mode forces `CEUS_SMOOTH60=0` so runs stay reproducible.

## Adding a new hook

`runtime/frame_rate.c` follows an **all-or-nothing** contract:

1. **Install before the job-graph hook:** `frame_rate_boot()` installs every required 60-mode hook before hooking the job-graph entry point that alternates T and I frames. Chain every new required hook into the same `ok = ok && game_hook(...)` sequence. If any single hook fails, `frame_rate_boot()` logs the failure and clears `g_mode` to `0` so the game runs cleanly at 30 FPS rather than half-installed.
2. **Zero impact in 30 mode:** never install gameplay-altering hooks when `mode60` is false (diagnostic hooks install only when `CEUS_SMOOTH60_LOG=1` or `CEUS_SMOOTH60_CSV` is set, or when the recording tools above request them).
3. **Reset cleanly on in-place reboot:** clear any cached guest pointers, handles, or host-side history tables inside `RT_ON_RESET(frame_rate_reset)`. Never dereference guest pointers during reset because the guest heap is already being torn down.
4. **Restore mutated guest state:** if a hook modifies guest memory for frame T, restore the exact unmixed tick value before the next frame runs (or guard against stale pointers with destructor hooks / live checks).
5. **Keep `GAMELIB_ID` untouched:** implement 60 FPS changes strictly via runtime hooks—never edit the code generator, `cpu.h`, `simd*.h`, `gamelib.h`, or `hle_symbols.txt`, which would force players to recompile the game.
