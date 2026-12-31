# Ceus development notes

Ceus runs Pokémon Legends: Arceus **1.1.1** on Windows and Linux x86-64. The generator translates ARM64 to C ahead of time.
The runtime implements OS services and NVN graphics on Vulkan. Dittobyte Launcher manages setup, play and updates and sets `CEUS_DATA`.

Machine-specific paths (game files, install folder) are in `CLAUDE.local.md` when present.

## Where things are

- `tools/gen.py`, `lifter.py`, `analyze.py`, `patches.py`, `simd_c.py`, `flagfuse.py`, `ceus_patches.py`: the generator,
  which turns ARM64 into C. Players' machines run it from the start screen (`runtime/gamebuild.c`). `flagfuse.py`
  fuses a compare with its branch when nothing else reads the flags (a flag-liveness pass); `regpromote.py` keeps x19..x28 in C locals (callee-saved: written back only at exits). (`tools/passes.py`
  is a log summarizer, not part of the generator.)
- `runtime/kernel.c`: threads, mutexes and condvars, the address arbiter, the memory map, SVCs.
- `runtime/services/fs.c`: the RomFS, the mod layers (`mods/<name>/romfs`, with `arc/data.trpfd` unlisting) and the
  save files (`save/save_0/`).
- `modloader/`: the Ceus Mod Loader, a library of its own (`$(B)/modloader/`, shipped beside the program). `core/` is Modtopia's
  loader (MIT, our changes in `core/CHANGES.md`: keep them few), `src/cm_files.c` makes the list of the game's files,
  `src/cm_merge*.c` lets several mods change one file. `VERSION` is its version; a newer library in the data folder's
  `modloader/` is used instead of the shipped one. `runtime/modloader_host.c` loads it, gives it the game (memory, hooks, files)
  and makes the Mods tab. Player and modder docs: `docs/mods/`.
- `runtime/nvn/rqueue.c`: the render thread. `nvnQueueSubmitCommands` queues the call's lists (one item:
  `rq_submit_lists`) and returns; the render thread translates them. Fences are item numbers.
- `runtime/nvn/vulkan/exec.c`: command-list translation, per draw: pipeline key (with a memo), descriptor sets (reused
  while their contents repeat), uniforms. Also GMEM_FAST (compute-buffer copies with a merge copy-back,
  `gfast_merge.comp`), the vertex cache, page-write tracking, and the guest window (`gwin`).
- `runtime/nvn/vulkan/record.c`: the recorder thread. Every `vkCmd*` / descriptor / queue call goes through a `rec_*`
  wrapper - never call `vkCmd*` directly from translation code (a race with the recorder).
- `runtime/nvn/vulkan/textures.c`: texture upload and change checks. Unpacking (deswizzle) is queued and done on a
  few threads just before the submission (`vk_tex_unpack_finish`, `CEUS_TEX_UNPACK_THREADS`). Textures are
  uploaded when the game registers them (`backend_prefetch_texture`, a render-queue item from
  `nvnTexturePoolRegisterTexture`; `CEUS_TEX_PREFETCH=0` off): a battle's textures load during its loading
  freeze, not on its first frame. Costs ~350 MB more GPU memory.
- `runtime/nvn/shader_prep.c` / `shader_seen.c`: shader preparation. Ceus records every variant it builds
  (`cache/shader_seen.txt`) and its shader code (`cache/shader_code.bin`, the player's own data, never shipped), and
  prepares them at its GPU device setup (`shader_prep_boot`, ~0.2 s warm; `CEUS_SHADER_PREP=0` off). Not from the
  start screen: before boot the guest memory window is Zelda's and the translations would bake the wrong one in.
- `runtime/crash_explain.c`: the crash dialog's plain-language explanation.
- `runtime/nvn/vulkan/device.c`: present, `[mem]` and `[scale]` log lines, screenshots.
- `runtime/nvn/maxwell/translate.c`: Maxwell shader -> GLSL/MSL.
- `runtime/ui/launcher.mm`: setup and launch handling.
- `runtime/ui/menu.mm`: the small F1 menu (rebinding, shortcuts, information) and the overlays.
- `runtime/hle/*`: host-side function hooks. The Zelda-only ones (warp, souls, digs, rando, cheats...) read Zelda
  addresses through `GA()` (`runtime/game_addresses.h`); for Arceus that table is Zelda 1.0.0's and the hooks are gated
  off by `g_game_is_la`. Any new per-frame or per-draw code that reads or writes `GA()` must check it.
- Keep `romfs.bin` intact. The importer can store game assets there without an unpacked `romfs/` directory.
- `tools/ceus/` contains platform builds, packaging and performance tools.

## Building

See the [Windows](docs/BUILD-windows.md) and [Linux](docs/linux.md) build notes.

- **`GAMELIB_ID`** (Makefile) hashes the generator sources, `cpu.h`, `simd*.h`, `gamelib.h`, `hle_symbols.txt` and the
  flags. Changing any of them makes every player recompile the game (10-30 min). Runtime, Vulkan and UI changes
  don't, so prefer them.
- LF line endings everywhere (`core.autocrlf=false`, set by the setup script).

## Testing and debugging

For automated and headless testing without launching a visible window, see the playtest toolkit in [docs/testing/README.md](docs/testing/README.md), the live console and TCP bridge in [docs/testing/commands.md](docs/testing/commands.md), and the deterministic `--lab` modes in [docs/testing/lab.md](docs/testing/lab.md) (plus [docs/testing/smoothness.md](docs/testing/smoothness.md) and [docs/frame-rate.md](docs/frame-rate.md) for 60 FPS checks).

- Test windows ignore keyboard and controller. Warn the user before starting one, and never kill or replace their
  running game.
- `tools/ceus/perf-win.sh`: a scripted run on a scratch copy (never touches the player's save, settings or caches).
  Takes `GAME=`, `EXE=`, `IN=@<recorded input>`, `SAVE=`, `INI=`, `T=`. Settings and data paths must be absolute
  Windows paths, or the run silently uses defaults.
- Record input: `CEUS_RECORD_INPUT=<file>`. Replay: `CEUS_INPUT=@<file>`. Steer a running game: `CEUS_INPUT_LIVE=<file>` (runtime/hle/input.c).
- `CEUS_SCREENSHOT_DIR=<existing folder>`: where `CEUS_SCREENSHOT_EVERY=<n>` writes its pictures (default
  `<data root>/build`, which runs at the same time would share).
- `GAME=<install> tools/ceus/watch-log.sh`: follows `logs/Ceus.log` live (hitches, errors, crashes, `[shot]`).
- Profiling:
  - `CEUS_VK_PROF=1`: ms per second by category in the fps line (recorder, set reuse, key memo stats too).
  - `[slow]` lines: every frame over `CEUS_SLOW_FRAME_MS` (default 50) with what it did.
  - `CEUS_SAMPLE=<delay>,<dur>` with `CEUS_SAMPLE_EXEC=1`: stack sampling of the command-list thread into
    `build/stacks.txt`; symbolize it with `tools/ceus/stacks.py`. Without `_EXEC`: every thread's instruction pointer
    (~30 Hz each) into `<data root>/build/samples.txt`, for `tools/ceus/samples.py`. Run with `CEUS_RENDER_THREAD=0`
    to stack-sample the game thread.
  - `CEUS_PROF_SVC=1`: kernel calls over 10 ms, and per-thread call counts (`[svcprof]`).
  - `CEUS_LOG_READS=<file>`: every RomFS read with its time and duration.
- Windows: never `VirtualQuery` inside the guest window on a hot path. It measures the run of like pages, GBs here,
  ~15 ms a call (it made every file read 3 ms and every first touch of guest memory slow until 2026-10-27).
- Frame rate defaults to 30 (`frame_rate = 30` in `ceus.ini`; legacy `fps60` and `CEUS_FPS` are no longer used). Pass `CEUS_SMOOTH60=1` to test 60 FPS mode (see [docs/frame-rate.md](docs/frame-rate.md)).
- In game: F1 opens the small menu, F9 dumps the next frame's passes, F10 cycles the performance overlay, F12 saves a
  screenshot to `screenshots/`.
- Kill switches for recent changes, to bisect visual bugs:
  - `CEUS_VK_GMEM_FAST=0`, `CEUS_VK_GMEM_FAST_GFX=0`, `CEUS_VK_GFAST_MERGE=0`, `CEUS_IB_GUARD=0`, `CEUS_VK_CLAMP_COLOR=1`,
    `CEUS_WARP_EMU=0`
  - `CEUS_VK_SUBMIT_EACH=1`, `CEUS_VK_BATCH_DRAWS=<n>`
  - `CEUS_RENDER_THREAD=0` (translate on the game thread), `CEUS_VK_RECORDER=0`, `CEUS_VK_NO_SET_REUSE=1`,
    `CEUS_VK_NO_KEY_MEMO=1`, `CEUS_VK_NO_CBUF_LEAN=1`
  - `CEUS_VK_PAGES_OUTSIDE=0`, `CEUS_VK_NO_SLOT_MEMO=1`
  - `CEUS_OPTIONS_SCREEN=0` (the game's settings screen without our pages). `CEUS_OPTIONS_LOG=1` logs its pages, rows and
    changes, `CEUS_OPTIONS_TABS=<y>` moves the row of tab names
  - `CEUS_MODLOADER=0` (no mod loader), `CEUS_MODLOADER=<file>` (this library and no other). `CEUS_MODS_DIR=<folder>`: another
    `mods` folder, so tests leave the player's alone. `CEUS_MODS_SHOW=<path>` writes the names and values of a game file to
    `mods/.loader/names/`
- Unit and fuzz tests exist (`tools/test_translate.sh`, `test_vk_pipelines.sh`, `test_lift.py`, `test_simd.py`,
  `test_flagfuse.py`, `test_regpromote.py`, `test_widescreen_proj.py`: the ultrawide camera math and its generator
  patch, `test_modloader.py` and `test_modloader_merge.py`) and complement in-game checks.

## Rules

- **Document what you make, in the same change.** Every new feature, tool, test, `CEUS_` switch, setting and file format gets a page in
  `docs/` (or its place in an existing page) and a line in `docs/README.md`: what it is for, an example that works, every option, what
  comes out, its limits. When behaviour changes, the page changes too. Without it the work is not finished, and it is not merged.
- Never commit or attach Nintendo files: game files, `extracted/`, `generated/`, fonts, textures, saves.
- Mods from GameBanana etc. are not ours to bundle. They go in the player's `mods/` folder only.
- Comments follow the existing style: dense, explaining *why*, with parenthetical asides and the env var that
  changes the behaviour. Match it.
- Guest threads are host threads. Any shared kernel state needs a lock (`g_klock`, or
  `g_mlock` for the memory map).
