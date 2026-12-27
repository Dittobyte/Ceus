# Changelog

## Unreleased

- Ceus caps gameplay at 30 FPS to keep feeding, menus and dialogue running at the intended speed. Older settings can no longer enable 60 FPS or frame generation.
- Frame pacing now compensates for small timing slips and resets after longer stalls in every VSync mode.
- Choose Quick Play to load shaders as you play or Preload all to prepare known shaders before gameplay. Auto uses Quick Play on AMD GPUs and Preload all elsewhere.
- Set up Ceus directly from a compressed NSZ or XCZ base game and use either an NSP or NSZ update.
- Both audio outputs smooth volume changes and limit loud peaks. Buffering now accounts for differences between game and device sample rates.

## [v0.28.0](https://github.com/Dittobyte/Ceus/releases/tag/v0.28.0)

- Install, set up and update Ceus in Dittobyte Launcher.
- Manage settings, controller bindings, mods and saves from the Ceus tabs.
- View setup logs and export diagnostics from About.
- Game updates keep your saves and settings in a separate data folder.
- After setup, use `--play` to start Ceus directly.

First-time setup requires a Dittobyte Launcher version with Ceus support. If Ceus is missing from your library, keep your current installation until the launcher update arrives.

## [v0.27.3](https://github.com/Dittobyte/Ceus/releases/tag/v0.27.3)

- Fixed rendering of area names and battle style text during transitions.
- Improved recovery from failed builds and damaged game libraries on Windows.
- Enabled Vulkan robustness2 by default on supported AMD GPUs on Linux.
- Flagged cheats that conflict with the built-in 60 FPS mode.

[All releases](https://github.com/Dittobyte/Ceus/releases)
