---
title: Comparing remaster captures
---

# Comparing remaster captures

Use `tools/remaster/shots.py` from the repository root with Python 3.12+, Pillow and NumPy. Use a Vulkan developer build with the console bridge and live input enabled, installed game data and a disposable field save. The bridge allows cheats. Only run it on a trusted machine.

## Capture

This PowerShell example assumes a save that loads into a playable field. Substitute your local paths. All testers sharing a PC must use the same existing folder for `--slots`.

```powershell
New-Item -ItemType Directory -Force build/shots
"shot start-play","pad.stick R 0 -1 36","wait 2","shot start-above" | Set-Content build/shots/route.txt
python -B tools/remaster/shots.py run --exe build/remaster/Ceus.exe --ini build/test.ini --save build/test-save --slots build/shots --route build/shots/route.txt --out build/shots/original
```

Repeat with the second settings file and `--out build/shots/painted`. Enable both remaster and water settings in that file. Use a new output folder per run. Repeated names replace earlier pictures.

- `--exe` selects the executable. `--data` overrides the installed data folder containing `extracted`.
- `--embedded` tests the shaders shipped in that executable with developer mode unset. Omit `--remaster` for these runs. The runner still uses the test bridge, isolated settings, and the chosen capture options.
- `--ini` and `--save` supply settings and a save folder containing `save_0` or its contents. The runner copies these into temporary storage and discards changes on exit.
- `--slots` holds the exclusive `game-slot` directory. A `game-slot-release` marker takes priority. The runner requires 8 GiB free memory, hides the window, disables sound and user input, and stops its own process after 290 seconds.
- `--route` gives the UTF-8 route file. `--follow` reads appended lines until `end` or timeout.
- `--out` receives named PNG files, JSON sidecars and a filtered pipelines.txt log.
- `--still pier 630` requests the game's screen-filtered frame 630 as `pier.png` through `CEUS_SHOT_AT`. Repeat with distinct names and keep the route running past the last requested frame. Use frames outside the clip. The clip already supplies its first frame as `first.png`. Live route shots bypass the screen filter, so use the same capture method on both sides of a comparison.
- `--camera` writes camera.csv. `--scene-log` adds remaster observations to the pipeline log.
- `--trace 900 990` saves short fragment hashes in draw order for these frames in draws.txt. These differ from full stage hashes. `--skip-fs` omits one short hexadecimal fragment hash for diagnosis.
- `--clip 1100 240 30` requests 240 consecutive images starting at drawn frame 1100 and encodes at 30 FPS. Choose 2–600 frames and 30 or 60 FPS matching the settings. At 60 FPS this requests every intermediate frame, even when slow. Include `record` in the route. Use `--input "1110:rs:-9500/0:95,1220:ls:-32000/5000:88"` to schedule a turn then a walk by drawn frame. Each entry gives start frame, stick, signed X/Y values from −32767 to 32767 and duration.
- `--gpu-frames 720 780` requests GPU pass timings at those frames. `--validation` enables Vulkan validation and stops at errors if supported. Both save gpu.txt. For validation only, `--validation-window 1024` limits the imported guest memory window to 1024 MiB. Use `--full-depth` or `--quarter-depth` to request full resolution or quarter dimensions for water depth. Keep tracing, validation and per-pass timings off for performance comparisons.
- `--remaster` overrides the developer remaster folder. `--debug` sets mode 0 through 6. Mode 1 marks surfaces pink. `--layers` sets a decimal or hexadecimal mask, for example `0xFE` for layers 1 through 7. These overrides take priority over the debug section in areas.ini.

Write one [console command](../testing/commands.md) per line. Use virtual pad input for travel and the camera. The runner rejects `area.go` because landings can be unreliable. A hash sign starts a comment. The runner also understands these lines.

| Line | Effect |
|---|---|
| `wait 2.5` | Wait in wall-clock seconds. Allow for camera easing and loading. |
| `shot sea-play 4` | Wait for the player to move less than 1 cm over 0.3 seconds and record position, clock and weather. Request a picture after four drawn frames by default. |
| `snap menu` | Skip the position check for movement, menus or transitions. The optional frame delay works here too. |
| `burst waves 60` | Write 2–64 consecutive numbered PNGs under a new folder. Capture can slow rendering. Keep only the sequence needed for motion analysis. |
| `perf 12` | Print available Vulkan summaries with frame, FPS and game and window GPU milliseconds. Exclude the first partial interval and keep captures outside this window. |
| `record` | Encode the requested clip into motion.mp4 via FFmpeg with libx264 and limited-range BT.709. The lossless first frame is saved as first.png for comparison. Call before or near the start frame to limit temporary storage. Readback slows the game. |
| `end` | Stop the run. |

The runner presses A during boot until it can read a field position. It requests weather 2 and 12:30 once. Story locks can override these. The clock keeps advancing and the world random seed is uncontrolled. Compare the JSON sidecars and framing before attributing differences to a shader. A still player does not guarantee a settled camera. Calibrate stick directions and durations for the test settings.

### Wind timing in recordings

Saving a PNG can take longer than one display interval. The wind normally
uses elapsed time, so playing those images back at 30 or 60 FPS can make
leaves, flowers and grass shake too fast. The capture tool sets
`CEUS_CAPTURE_WIND=1` for `--clip`, routes with a `burst`, and live follow
sessions that can accept bursts. On supported builds the hook takes one
wind step per requested frame at the configured game rate. Keep the ini
and encoder FPS equal. Outside scheduled or live shots the wind follows
real time. This option changes neither the game clock nor wind strength.

To check a recording, set `CEUS_WIND_LOG=1` in the test process. Each
`[wind]` line gives the upcoming frame, whether the step was fixed, the
renderer clock in seconds and the wind delta. Compare the delta sum with
elapsed seconds outside capture and with frame count divided by FPS during
capture. A still or a movie recorded with an older build cannot establish
wind speed. See [Frame rate](../frame-rate.md#recording-wind).

## Compare

```powershell
python -B tools/remaster/shots.py compare build/shots/original build/shots/painted --out build/shots/comparison --look build/targets
```

The two positional folders must have matching PNG names and dimensions. The first folder determines the list. The required `--out` receives a labelled JPEG per view and `differences.json`. Numbers use full resolution RGB before resizing. They give the mean absolute channel difference and largest channel difference on a 0–255 scale, changed pixel count and total pixel count. Alpha is ignored.

Omit `--look` for two panels. Otherwise it points to a folder of reference pictures named with prefixes 02 for play, 03 for names containing above, 04 for level and 05 for wild. References are visual guides. Pixel differences compare only the two game runs.

## Shoreline motion

Use the Prelude Beach story save just before the starter choice, the standard camera and 1920 × 1080 output. Set the same frame rate in the ini and the command. Keep weather, screen filter and water vibrance matched across builds. Use the normal capture command above with `--camera --embedded`, `--route tools/remaster/shore.txt` and the options for the chosen rate.

| FPS | Capture options |
| --- | --- |
| 30 | `--clip 1100 182 30 --input "1110:rs:-9500/0:95,1220:rs:15400/0:20,1250:ls:-32000/5000:32"` |
| 60 | `--clip 2200 364 60 --input "2220:rs:-9500/0:190,2440:rs:15400/0:40,2500:ls:-32000/5000:64"` |

With SciPy installed, run `python -B tools/remaster/water_motion.py build/shots/original --fps 30` on the output folder, adjusting the rate as needed. The analyser uses the recorded camera to project small patches onto a horizontal reference plane. It estimates displacement along the dominant image gradient and measures deviation from the midpoint of neighbouring frames. The CSV gives the root mean square, 95th percentile and maximum in pixels. The still, slow turn, settled camera, fast return and walk are measured separately. The walk uses a second set of patches clear of the player.

Inspect the three patch strips for occlusion, weak texture or highlights. Each row is a successive frame. Columns follow the region order in the CSV. Compare the water against sand and pier controls. Animation, compression and parallax can contribute to the result. With the effect off, the same coordinates may show different features. The tool assumes the exact route, resolution and 50-degree vertical field of view.

## Grass comparisons

The `grass` command replays one route three times from fresh copies of the same save.
It needs FFmpeg with libx264 on PATH and a folder containing `02.jpg` through
`05.jpg` from the reference set. Use a new output folder and leave room to run
forward from the final camera position. This example starts at the beach tutorial.

```powershell
"pad.stick L 0 1 88","wait 4","shot path","end" | Set-Content build/shots/grass.txt
python -B tools/remaster/shots.py grass --exe build/remaster/Ceus.exe --ini build/test.ini --save build/test-save --slots build/shots --route build/shots/grass.txt --out build/shots/meadow --look build/targets --camera --fps 30
```

- Use the same paths as `run`. Finish the route file before launching. Include a
  named still before `end` and reserve the burst name `running` for the clip.
- The command enables the master switch and keeps the input water choice. It writes
  `original`, `pink` and `painted` folders. The original has grass off. Pink uses
  marker mode 1. Painted uses mode 0. The final run adds a forward stick and dash
  press, then encodes 60 consecutive frames to `running.mp4` and discards the
  temporary frames. Choose `--fps 30` (default, two seconds) or `--fps 60` (one second).
  Check the clip for obstacles, story locks and camera turns.
- In `comparison`, each board shows the original, painted, pink and reference pictures.
  Names containing `path`, `shade` and `tall` select 05, 04 and 03 respectively. Other
  names select 02. RGB statistics compare original and painted. Check the JSON
  positions before interpreting differences. The grass command always records
  camera CSVs. In `framing.json` the distances in metres and the length of
  the change in camera direction are relative to the original. A missing sample
  appears as null. Differences above 1 cm or 0.001 in direction print a warning.
  Replaying a route does not lock the clock, random seed or camera.
- Both commands accept `--grass-layers` as a mask, for example `0x3FE` for all nine layers.
  For a single run use `run --grass-debug 4` with the master and grass switches on.
  Modes 0 through 6 override grass.ini. The water options `--debug` and `--layers`
  remain independent.

Check the workflow offline with `python -B tools/remaster/test_grass_shots.py`.
The test runs three fake bridge sessions with synthetic images and camera rows.
It needs the same Python packages and FFmpeg. It checks the settings, clip,
framing report, comparison statistics and cleanup. It cannot test shaders,
actual stick movement or the game camera.

### Repeatability and motion checks

Keep input timing, camera direction, weather, time, save and graphics options
the same. Run the disabled build twice as a control. In a 1920 × 1080 beach
test, all three runs reached frame 900 with the same recorded player and
camera pose. The earlier build and the build with the master switch off
differed at 309,456 pixels, with a mean absolute RGB difference of 0.575
on the 0–255 scale. Two runs of the disabled build differed at 125,346 pixels,
with a mean of 0.063. The same 99 vertex and fragment shader pairs appeared
with the same counts across 131 first pipeline visits. With the switch off,
the draw path skips the replacement code. The path and rock samples differed
by 0.077 and 0.072, within the repeat run's 0.152 and 0.091. Moving leaves,
cloud edges and the quest marker differed more. Capturing every frame from
896 to 904 slowed the game and changed the character animation. No frame
in that sequence matched the earlier image. Pixel equality remains unproven.

After moving, let the light and camera settle. Check two stills a second
apart. Use the same capture method throughout a colour comparison. On
Vulkan, live shots and bursts omit the screen filter and crop. Scheduled
frames from `--clip` include both, so use `first.png` to match the movie.
With the Hisui Vibrant filter at the beach, a sky patch averaged RGB
(185, 214, 216) in two live stills and (187, 222, 223) in the scheduled
frame. A longer wait cannot compensate for this difference.

Keep screenshots and video recording outside the timing interval. For the
30 FPS beach test, use the position beside the log in [Painted grass](grass.md#settings-and-testing).
Capture one still, run `perf 12` and exclude the first partial summary. Each
reported game GPU time is the time spent on the game's entire frame, including
other scenery. Record the window GPU time separately.

For motion checks, stand still for two seconds and then run across a patch
and turn the camera. Review consecutive frames at the roots, along the path
and near the far edge of the grass. Check the camera trace before counting a
jump. On the beach route the story camera took over at (459.507, 60.435,
636.991), 225 frames into an eight-second recording. Stop the comparison
before that cut. At 60 FPS compare adjacent T and I rows in the camera CSV,
including the grass by the feet.
