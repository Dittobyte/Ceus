# Ceus documentation

## For players

- [Ceus Legends guide](guide.md) — setup, requirements, features, controls, and FAQ
- [Mods](mods/index.md) — installing, ordering, and enabling mods in the Mods tab

## For modders

- [Making a mod](mods/making-a-mod.md) — mod folder layout, `mod.toml`, mod settings, and mod-loader switches
- [Changing the game's files](mods/changing-files.md) — editing game settings and text with `changes/` TOML files, whole-file overrides, and patches
- [Code mods](mods/code-mods.md) — writing native code mods with function hooks, memory access, and events
- [Settings for mods](settings-api.md) — adding tabs and controls to the in-game settings screen (`runtime/settings_api.h`)

## For developers

- [Building on Windows](BUILD-windows.md) — building, packaging, and running shader tests on Windows x86-64
- [Building on Linux](linux.md) — dependencies, building, and packaging the Linux x86-64 AppImage
- [60 FPS mode](frame-rate.md) — architecture, setting, `CEUS_SMOOTH60*` switches, CSV output, logs, tests, and hook rules
- [Controller rumble](rumble.md) — SDL gamepad vibration mapping, timing watchdog, and rumble tests

## Testing

- [Bulk playtesting](testing/README.md) — running `tools/playtest/playtest.py` across `offline`, `code`, `frozen`, and `full` levels
- [Writing scenarios](testing/scenarios.md) — plain-text, JSON, and Python playtest scenario formats
- [Console commands](testing/commands.md) — live developer console and TCP bridge commands (`CEUS_DEV`, `CEUS_BRIDGE_PORT`)
- [The lab](testing/lab.md) — headless deterministic modes (`--lab=code`, `--lab=frozen`, `--lab`)
- [Smoothness analysis](testing/smoothness.md) — measuring 60 FPS frame motion and visual artifacts (`smoothness.py`)
- [Playtest tools reference](testing/tools.md) — `offline.py`, `compare.py`, `coverage.py`, `bridge.py`, and `game.py`

## Graphics remaster

- [Remaster overview](remaster/README.md) — graphics remaster index
- [Painted light](remaster/light.md) — cool shade, golden low sun, layered distance: setting, test switches, limits
- [Ambient occlusion](remaster/ambient-occlusion.md) — the game's own corner shadows, switched on by a setting
- [Painted grass](remaster/grass.md) — mesh replacement, area palettes, leaf packing and offline tests
- [Water](remaster/water.md) — water remaster notes
- [Areas](remaster/areas.md) — area remaster notes
- [Shots](remaster/shots.md) — water and grass comparisons, capture routes, wind timing and running clips

## Older notes

- [Arceus port notes (EN)](ARCEUS.md) — early Arceus port notes in English
- [Arceus port notes (PT-BR)](ARCEUS.pt-BR.md) — early Arceus port notes in Portuguese
- [LASRecomp README](LASRecomp-README.md) — upstream LASRecomp project README
- [Xbox attack layout](XBOX-ATTACK-LAYOUT.md) — historical controller attack-layout notes
- [Ceus–Violet sync](ceus-violet-sync.md) — historical cross-project sync notes
