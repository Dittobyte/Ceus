# Modtopia's core in the Ceus Mod Loader

`src/` and `include/modtopia/` are copies of `core/src/` and `sdk/include/modtopia/` of Modtopia (core 0.12.4, SDK API 0.12, commit
`bed7e60899c54d8a452c237d4344b74879340146`), under its MIT licence (`LICENSE`). `modtopia.h`, what mods are built with, is unchanged.

Changed here. Keep this list complete: it is what has to be done again after an update from Modtopia.

| Where | What | Why |
|---|---|---|
| `mt_loader.c`, `mt_loader.h`, `modtopia_host.h` | `mods/modtopia.toml` is `mods/mods.toml`, `mods/.modtopia/` is `mods/.loader/`, log lines start with `[loader]`, two messages name the loader | Ceus's names |
| `mt_loader.c` `disc_entry` | names that start with `_` are skipped too | Ceus keeps its own folders there, and players switch a mod off that way |
| `mt_loader.c` `mod_roots`, `MtMod.romfs_root`, `.changes_root` | a mod may have `romfs/` beside or in place of its data folder, and `changes/`. A folder without `mod.toml` may have `changes/` too | the list of game files (`modloader/src/cm_files.c`) reads them |
| `mt_loader.c`, `MtOptions.found` | called when all mods are found, before switches and order are applied | `mods_order` and `mods_off` of Ceus's launcher |
| `mt_loader_set_order` | new: several ids at once | the same |
| `mt_loader.c` `mt_loader_scan` | new mods are saved to the order also with `allowed_code_only` | Ceus always runs with it, and players look for `mods.toml` |
| `mt_loader.c` `save_known`, `mt_starting`, `untrust_crashed`, `mt_runtime.c` `mt_loader_start` | a mod in whose start the game stopped is held at the next start, until it is allowed again | one bad mod must not lock the player out |
| `mt_toml.c` `MAX_DEPTH` | at most 32 brackets inside each other, and 32 parts in a name | a damaged or hostile file must not use up the stack |
| `mt_runtime.c` `check_points`, `MtLoader.hook_why` | a hook point the host refuses is an error with the host's reason | Ceus hooks functions while it starts, nothing is rebuilt |
| `mt_loader.c` `shorten_paths`, `mt_log`, `mt_mod_message` | strip host parent directories from absolute paths under `mods_dir` / `config_dir` / `cache_dir` / `mappings_dir` | players post logs publicly, and host paths can carry their user name |
| `mt_util.c` `mt_list_dir` | guard `qsort` with `if (n > 1)` | passing `NULL` to `qsort` on an empty folder is UB (caught by UBSan) |
| `mt_runtime.c` `event_slot` | guard `memcpy` with `if (L->nevents)` | passing `NULL` to `memcpy` on the first event slot is UB (caught by UBSan) |
