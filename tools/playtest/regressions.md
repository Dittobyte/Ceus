# Ceus regression catalog

Known Ceus bugs and regressions mapped to the cheapest test level and scenario that catches them. Run `python tools/playtest/coverage.py` to inspect coverage offline and verify that no script references are stale.

## Levels

- **offline**: no game process (`playtest.py offline`); parses RomFS, settings tables, script records, message files, and mod merges directly.
- **code**: `--lab=code`; calls the game's own code and data functions directly in bulk batches (stats, damage, items, shops, drops, evolutions, text, scripts).
- **frozen**: `--lab=frozen:FILE`; copy-on-write snapshot of a field world for manager/world queries without booting.
- **full**: `--lab` (or hidden `--play`); full headless game with virtual ticks for walking, menus, battles, quests, saving, and soak tests.
- **visual**: requires a rendered window to inspect pixels, shaders, fonts, or UI layout.

## Game data, mods, and core logic

| ID | Symptom | Issues / Release | Level | Scenario | Gap & notes |
|---|---|---|---|---|---|
| R1 | Game settings tables (`app_config/*.bin`), script records, and message `.dat`/`.tbl` pairs fail to parse or point to missing files | v0.28.0 | `offline` | `offline.py` | Covers RomFS index, `app_config` rows, `app_config_list.bin`, `script_id_record_release.bin`, and message pairs without starting the game. |
| R2 | Mod `changes/*.toml` files or multi-mod merges fail to parse, target unknown keys, or fail to load together | v0.28.0 | `offline` + `full` | `offline.py`, `scenarios/full/mods_load.py`, `tools/test_modloader_merge.py` | Offline check validates TOML, base RomFS keys, and conflicts; `mods_load.py` verifies live mod loading via bridge. |
| R3 | Species stats, move damage, item tables, shops, drops, evolutions, or catch rates regress or crash after a code or mod change | — | `code` | `scenarios/code/species_catalog.scn`, `scenarios/code/all_present_species_stats.py`, `scenarios/code/species_stats.scn`, `scenarios/code/battle_exp.scn`, `scenarios/code/move_damage.scn`, `scenarios/code/items_catalog.scn`, `scenarios/code/shops_drops.scn`, `scenarios/code/evolutions.scn`, `scenarios/code/catch_rates.scn` | Bulk table checks record game outputs for `compare.py` diffing; never reimplements game formulas. |
| R4 | Message banks or game scripts fail to load cleanly | — | `code` | `scenarios/code/texts_load.scn`, `scenarios/code/scripts_load.scn` | Checks code-level loading of text entries and scripts in bulk. |

## Stability, memory, and saves

| ID | Symptom | Issues / Release | Level | Scenario | Gap & notes |
|---|---|---|---|---|---|
| R5 | Out-of-memory crash within two minutes of gameplay | #7 | `full` | `scenarios/full/soak_field.py` | Runs thousands of virtual ticks in the field and fails on runaway RSS growth or fatal log errors. |
| R6 | Random crashes during gameplay or worker-thread object lookup crash | #18, #36, #57 | `full` | `scenarios/full/soak_field.py`, `scenarios/full/warp_areas.scn` *(partial)* | Area warps and long field soak exercise streaming and worker threads; rare races may still need longer soaks. |
| R7 | Save and reload loses player state or fails to write | v0.28.0 | `full` | `scenarios/full/save_reload.scn`, `tools/test_save.py` | Verifies round-trip save/reload through the bridge on an isolated save directory. |
| R8 | Build recovery fails or 60 FPS cheat conflicts prevent compilation | v0.27.3, #44, #47 | `offline` | `tools/test_build_cache.py` | Covered by existing unit test for build cache and recovery. |

## Gameplay, menus, and input

| ID | Symptom | Issues / Release | Level | Scenario | Gap & notes |
|---|---|---|---|---|---|
| R9 | Boot to title or opening dialogue stalls or fails to advance | — | `full` | `scenarios/full/boot_title.scn`, `scenarios/full/opening_dialogue.scn` | Verifies title reach and dialogue progression via virtual button presses. |
| R10 | Settings screen pages or custom tabs misbehave or fall back | v0.28.0 | `full` | `scenarios/full/settings_pages.scn`, `tools/test_options_screen.py` | Opens every page of the settings screen; `test_options_screen.py` also unit-tests the host hook. |
| R11 | Player walking, area warping, time/weather changes, spawning, catching, battles, or quests fail | — | `frozen` + `full` | `scenarios/frozen/field_state.scn`, `scenarios/frozen/bag_give_items.scn`, `scenarios/full/field_walk.scn`, `scenarios/full/warp_areas.scn`, `scenarios/full/spawn_catch.scn`, `scenarios/full/battle_roundtrip.scn`, `scenarios/full/quest_progress.scn`, `scenarios/full/time_weather.scn` | State-only checks run cheaply at `frozen`; tick-driven checks run at `full`. |
| R12 | On-screen keyboard / name entry does not appear | #20 | `full` | `scenarios/full/opening_dialogue.scn` *(partial)* | Headless run verifies auto-keyboard progression (`CEUS_KBD_AUTO`); visual prompt rendering requires a rendered window. |
| R13 | Frame pacing or 30 FPS cap drifts or feeds/menus run too fast | v0.29.0 | `offline` | `tools/test_pace.py` | Covered by unit tests of the frame pacing math; live feel checked separately. |

## Graphics, text, and audio (rendered / platform)

| ID | Symptom | Issues / Release | Level | Scenario | Gap & notes |
|---|---|---|---|---|---|
| R14 | Blank dialogue boxes, missing scene backgrounds, white text blocks, or text flickering (AMD / Linux / SteamOS) | v0.29.1, #24, #50, #54, #67 | `visual` | None | Requires a rendered GPU window and screenshot inspection; log diagnostics checked via `tools/log_triage.py`. |
| R15 | Opaque background on area names and battle style text during transitions | v0.27.3, #26 | `visual` | None | Requires a rendered window during area/battle transitions. |
| R16 | Ultrawide stretched image, misplaced reticle, or 16:10 unlocked texture artifacts | #1, #15, #30 | `visual` | `tools/test_widescreen_proj.py` *(partial)* | Projection math is unit-tested; reticle screen placement and texture lines require a rendered window. |
| R17 | Camera panning causes severe frame drops | #10 | `visual` | None | Performance regression requiring GPU timing (`tools/ceus/perf-win.sh`). |
| R18 | PlayStation button icons do not appear | #3 | `visual` | None | Controller glyph rendering requires a rendered window. |
| R19 | Missing game music or audio clipping during volume changes | v0.29.0, #28 | `offline` | `tools/test_audio_output.c` *(partial)* | Audio output limiter/resampler unit-tested; live Wwise playback needs an audio device. |
