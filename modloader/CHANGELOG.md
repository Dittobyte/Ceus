# Ceus Mod Loader Changelog

## [modloader-v0.1.0](https://github.com/Dittobyte/Ceus/releases/tag/modloader-v0.1.0)

- Initial standalone release of the Ceus Mod Loader, built on Modtopia core.
- Mods that edit the same game files now work together by merging settings tables, message files, layouts and archive entries instead of overwriting whole files.
- Loads `mod.toml` folders, `.pkmod` and `.zip` packages, and legacy `romfs/` folders, using `mods/mods.toml` for load order and enabled state (with one-time import from legacy `ceus.ini` settings).
- Adds a **Mods** tab inside the game's settings screen to enable or disable mods, approve code mods before their code runs, and change mod settings.
- Can be updated independently from Ceus through Dittobyte Launcher without waiting for a full game release.

[All mod loader releases](https://github.com/Dittobyte/Ceus/releases?q=modloader-v)
