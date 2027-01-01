---
title: File ownership and atomic state
parent: Mods
nav_order: 5
---

# File ownership and atomic state

When several mods and Ceus built-in layers touch the same game files, layer-ownership inspection tells you which mod or layer won each resolved file, whether it was merged or replaced outright, and how many files each mod actively owns, shares through merges, has shadowed, or adds as new files.

At the same time, loader state files (`mods/mods.toml`, `.loader/known-code.toml`, `.loader/starting.txt`, hook plan dumps, and `.loader/patched/refused.txt`) are written atomically through a sibling temporary file, flushed to disk, and renamed into place so an interrupted or failed write leaves the previous file intact.

## What it is for

- **Inspecting mod priority and shadowing:** See at a glance whether a mod's files are active, merged with other mods, or completely overridden (shadowed) by a higher-priority mod or a Ceus built-in layer.
- **Diagnostics without opening game archives:** Enable `CEUS_MODS_OWNERSHIP=1` to log a concise per-mod summary during boot.
- **Host and UI integration:** Query per-file ownership (`file_owner`) and per-mod summaries (`mod_file_stats`) over the ABI-safe `CmLoaderApi` without breaking compatibility with older `ceus-modloader` binaries.
- **Crash-safe state persistence:** Keep `mods/mods.toml` and code-trust records valid even if the process exits mid-write or disk replacement fails.

## Working example

### Logging an ownership summary at startup

Set `CEUS_MODS_OWNERSHIP=1` before starting Ceus.

On Windows (Command Prompt):

```bat
set "CEUS_MODS_OWNERSHIP=1"
Ceus.exe
```

On Windows (PowerShell):

```powershell
$env:CEUS_MODS_OWNERSHIP = "1"
.\Ceus.exe
```

On Linux:

```sh
CEUS_MODS_OWNERSHIP=1 ./Ceus.AppImage
```

When Ceus builds the game's file table, `logs/Ceus.log` records one line per active mod plus a total line:

```text
[loader] ownership: alpha (fs-alpha): 4 active, 1 merged, 1 shadowed, 1 new
[loader] ownership: Beta Mod (beta): 2 active, 1 merged, 1 shadowed, 0 new
[loader] ownership: 8 resolved files (1 merged, 2 from Ceus layers)
```

### Querying ownership from host code (C)

```c
#include "modloader_host.h"

void inspect_mod_ownership(void) {
    int nmods = modloader_mod_count();
    for (int i = 0; i < nmods; i++) {
        const MtModInfo *m = modloader_mod(i);
        CmModFileStats s;
        if (m && modloader_mod_file_stats(i, &s)) {
            /* s.active, s.merged, s.shadowed, s.new_files */
        }
    }

    int nfiles = modloader_file_count();
    for (int i = 0; i < nfiles; i++) {
        const CmFileOwner *o = modloader_file_owner(i);
        if (!o) break;  /* older mod loader binary without ownership API */
        /* o->path matches modloader_file(i)->path */
    }
}
```

## Options and API reference

### Environment variable

| Variable | Values | Default | Effect |
|---|---|---|---|
| `CEUS_MODS_OWNERSHIP` | Any non-empty value other than `0` (for example `1`) | unset (`0`) | Calls `modloader_log_ownership()` right after `modloader_files()` builds the resolved file list. Set to `0` or leave unset to disable logging. |

### Mod loader ABI (`modloader/src/cm_api.h`)

`CM_INTERFACE` remains `1u`. Two structs and two trailing function pointers are appended at the end of `CmLoaderApi`. Callers must check `api->size` before reading the appended pointers.

#### `CmFileOwner`

| Field | Type | Meaning |
|---|---|---|
| `path` | `const char *` | Game file path, matching `file(i)->path` for the same index `i`. |
| `owner_id` | `const char *` | Winning mod's `id`, or `NULL` when a Ceus built-in layer owns the file. |
| `owner_name` | `const char *` | Winning mod's display name or the Ceus built-in layer's name. |
| `contributors` | `int` | Total number of distinct mods and Ceus built-in layers that touched this path. |
| `merged` | `bool` | `true` when two or more distinct sources contributed to the final merged bytes; `false` for single-source files or single-winner whole-file replacement. |
| `from_layer` | `bool` | `true` when the highest-priority winner is a Ceus built-in layer (such as a randomizer seed or controller prompts). |

#### `CmModFileStats`

| Field | Type | Meaning |
|---|---|---|
| `active` | `int` | Files this mod owns outright or participates in via a multi-source merge. |
| `merged` | `int` | Subset of `active` files where this mod's changes were merged with at least one other mod or layer. |
| `shadowed` | `int` | Readable, valid files this mod provided that were completely overridden by a higher-priority mod or Ceus built-in layer without merging. |
| `new_files` | `int` | Subset of `active` files added by this mod that do not exist in the base game (neither loose nor inside a `.gfpak`). |

#### `CmLoaderApi` trailing functions

- `const CmFileOwner *(*file_owner)(int i)`: Returns ownership metadata for resolved file `i` (`0 <= i < n` from the last `files()` call), or `NULL` if `i` is out of range. Pointers stay valid until the next `files()` call.
- `bool (*mod_file_stats)(int mod, CmModFileStats *out)`: Populates `*out` for mod index `mod` (`0 <= mod < mod_count()`) in load order, matching `mod(i)`. Returns `false` if `out` is `NULL` or `mod` is out of range. Disabled, held, or errored mods return `true` with all counts set to `0`.

### Host wrappers (`runtime/modloader_host.h`)

All wrappers guard `g_api->size` before calling the new `CmLoaderApi` fields so older `ceus-modloader.dll` / `libceus-modloader.so` binaries continue to load and run normally.

- `int modloader_file_count(void)`: Number of resolved files returned by the last `modloader_files()` call (`0` when inactive).
- `const CmFileOwner *modloader_file_owner(int i)`: Safe wrapper around `g_api->file_owner(i)`. Returns `NULL` when inactive, out of range, or running against an older mod loader binary.
- `int modloader_mod_count(void)`: Number of discovered mods (`0` when inactive).
- `const MtModInfo *modloader_mod(int i)`: Safe wrapper around `g_api->mod(i)`.
- `bool modloader_mod_file_stats(int mod, CmModFileStats *out)`: Zeroes `*out` first; returns `false` if `out` is `NULL`, inactive, out of range, or running against an older mod loader binary.
- `void modloader_log_ownership(void)`: Logs the per-mod summary and resolved-file totals to `logs/Ceus.log`. If the loaded mod loader binary predates the ownership API, logs a single `unavailable` note instead.

### Atomic state-file writes (`modloader/core/src/mt_loader.c`)

State saves write to a unique sibling temporary file (`<target>.<pid>.<seq>.tmp`) in the same directory as the target:

1. Create and write all bytes to the sibling `.tmp` file.
2. Flush OS buffers (`FlushFileBuffers` on Windows; `fsync` on POSIX) and close the handle/descriptor.
3. Atomically replace the target (`MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)` on Windows; `rename()` on POSIX).
4. On any error during write, flush, close, or replace, delete the `.tmp` file, leave the previous target file untouched, and roll back in-memory changes in `mt_loader_set_enabled()` and `mt_loader_move()`.

## What comes out

- With `CEUS_MODS_OWNERSHIP=1`, each active mod gets one `[loader] ownership:` summary line followed by one line reporting total resolved files, merged files, and Ceus-layer-owned files.
- `file_owner(i)` always lines up index-for-index with `file(i)` after `files()`.
- When saving `mods/mods.toml` succeeds, no `.tmp` files remain in `mods/`. When saving fails (for example, `mods.toml` is read-only or the directory is not writable), the loader logs `cannot write ...mods.toml`, removes the temporary file, preserves the existing `mods.toml` bytes, and keeps in-memory enable/order state rolled back.

## Limits

- **Older mod loader binaries:** Because the mod loader updates independently of Ceus, an older `ceus-modloader.dll` / `libceus-modloader.so` whose `CmLoaderApi.size` ends at `setting_default` will still work, but `modloader_file_owner()` returns `NULL`, `modloader_mod_file_stats()` returns `false`, and `CEUS_MODS_OWNERSHIP=1` logs that ownership data is unavailable.
- **Per-value conflicts inside merged files:** When two mods both edit a mergeable file (such as `app_config/*.bin` or `.dat` messages), `CmFileOwner.merged` is `true` and both mods count the file under `active` and `merged` even if one individual key conflicted; `owner_id` and `owner_name` identify the highest-priority contributor, and individual key clashes remain available through `clash_count()` / `clash(i)`.
- **Synthesized `.gfpak` entries:** When loose mod files override entries inside a base-game `.gfpak` without any mod supplying the whole `.gfpak`, the loader synthesizes a patched `.gfpak` entry in `file(i)` so the game reads the loose files. `file_owner(i)` reports the highest-priority loose contributor for that synthesized pack entry, while `mod_file_stats()` counts only the files each mod actually supplied (not the synthesized pack entry itself).
- **Damaged or unreadable files:** A file that cannot be read or is rejected as malformed is omitted from `active`, `merged`, and `shadowed` so broken inputs are not mistaken for shadowed overrides.
- **State-file atomicity scope:** Atomic replacement guarantees a single writer never leaves a truncated `mods.toml`. It does not coordinate concurrent edits from two separate processes editing `mods.toml` at the same instant.
