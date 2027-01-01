# Pre-build Executable & RomFS Completeness Checks

## What it is for

Ceus expects an unmodified **Pokémon Legends: Arceus 1.1.1** dump (base game plus update v262144). Two automatic checks catch modified or incomplete game files early and explain how to fix them in plain language:

1. **Pre-build executable patch-site check (`tools/ceus_patches.py` + `tools/gen.py`)**:
   Before static recompilation of `extracted/exefs/main` begins, `tools/gen.py` calls `verify_ceus_patches()` to verify every required instruction word at all patch sites (including multi-word context checks). If an IPS/ExeFS mod or patch was applied or the dump is damaged, code generation stops immediately (in under a second instead of failing minutes later with a bare `AssertionError`) and tells the user to re-import an unmodified 1.1.1 dump.
2. **Incomplete-RomFS crash explanation (`runtime/crash_explain.c`)**:
   When a fatal error or crash occurs after RomFS has been read, `rt_crash_explain()` compares the discovered RomFS file count (`rt_romfs_files`) against the expected count for the active game (**19,095** files for Pokémon Legends: Arceus 1.1.1; **3,836** files for Link's Awakening). If files are missing (for example, an unpatched 1.0.0 dump with 18,370 files or an incomplete copy), the crash dialog explains how many files were found out of the expected total and advises re-importing the unmodified base game and 1.1.1 update in Dittobyte Launcher.

## Working example

Run the Python unit test for pre-build patch-site verification:

```powershell
python tools/test_ceus_patches.py
```

Build and run the standalone C unit test for incomplete-RomFS crash explanations (Windows UCRT64 / clang):

```powershell
C:\msys64\ucrt64\bin\clang.exe -std=gnu11 -O2 -Wall -Wextra -Werror -Iruntime tools/test_crash_explain.c -o test_crash_explain.exe
.\test_crash_explain.exe
Remove-Item test_crash_explain.exe
```

## Options

Both checks run automatically with no configuration flags or environment variables:

- `verify_ceus_patches(nso, base, build)` in `tools/ceus_patches.py`: runs automatically in `tools/gen.py` whenever `main` is generated for a supported Pokémon Legends: Arceus build ID (`PLA_BUILDS`). Unknown build IDs return an empty patch map.
- `rt_crash_explain(out, n, log_path)` in `runtime/crash_explain.c`: runs automatically when the runtime formats a fatal error or crash notice.

## What comes out

- **Pre-build executable mismatch**: `tools/gen.py` exits immediately with a non-zero status and a message naming the patch site, expected vs. found instruction word, and recovery step:
  ```text
  main: _ceus_frame_dt_init at <site>: expected instruction <expected>, found <found>. extracted/exefs/main does not match an unmodified Pokémon Legends: Arceus 1.1.1 executable (for example, an IPS/ExeFS patch is applied or the dump is damaged). Re-import an unmodified base game + 1.1.1 update dump in Dittobyte Launcher.
  ```
- **Incomplete RomFS at crash time**: the crash dialog displays:
  ```text
  Your game files are incomplete

  Ceus Legends found 18370 of the game's 19095 files (for example, the 1.1.1 update is missing or the dump is incomplete), and the game stopped when it needed a missing file. Re-import your unmodified base game and 1.1.1 update in Dittobyte Launcher.
  ```
- **Complete RomFS**: when `rt_romfs_files` meets or exceeds the expected file count (or has not been read yet, `-1`), the incomplete-files branch is skipped and normal crash classification runs.

## Limits

- The pre-build check validates the instruction words at Ceus's patch sites; it does not hash the entire `main` executable.
- The RomFS check compares total file count rather than per-file checksums and only reports when a crash or fatal error occurs after RomFS indexing (`rt_romfs_files >= 0`).
- Players who want to use mods should install them through the Ceus Mod Loader rather than pre-patching `extracted/exefs/main` before building.
