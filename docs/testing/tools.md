---
title: Playtest tools reference
parent: Testing
nav_order: 6
---

# Playtest tools reference

Besides the main runner [`playtest.py`](README.md) and [`smoothness.py`](smoothness.md), `tools/playtest/` contains three command-line utilities (`compare.py`, `coverage.py`, and the offline suite in `offline.py`) and two shared Python libraries (`bridge.py` and `game.py`). All five use the Python 3.12+ standard library only.

## `offline.py` — RomFS, mod, and catalog checks

`offline.py` validates game data, mods, and the playtest catalog in pure Python without launching Ceus.

### Running it

Run through `playtest.py`:

```bash
python tools/playtest/playtest.py offline
python tools/playtest/playtest.py offline --data PATH/data --mods PATH/mods --out build/offline-out
```

Or call `run_offline_suite(data_dir=..., mods_dir=..., playtest_dir=...)` directly from Python.

### Checks performed

| Check | What it verifies |
|---|---|
| `offline/romfs_index` | Opens `extracted/romfs.bin` or `extracted/romfs/` (read-only) and verifies core files exist (`app_config_list.bin`, `script_id_record_release.bin`, `bin/message/`). |
| `offline/app_config_rows` | Parses every `bin/misc/app_config/*.bin` FlatBuffer table and checks that rows have keys and valid numeric values. |
| `offline/app_config_list` | Confirms every `.bin` listed in `app_config_list.bin` exists in RomFS. |
| `offline/script_records` | Confirms every script path listed in `script_id_record_release.bin` exists in RomFS. |
| `offline/message_pairs` | Checks every `bin/message/**/*.dat` file and confirms paired `.tbl` (AHTB) label counts match. |
| `offline/mod_merge` | Validates `mod.toml`, `changes/**/*.toml` (TOML syntax, known `app_config` keys, known message labels, `{...}` control-tag syntax), loose asset files under `assets/` or `romfs/`, and reports cross-mod key conflicts. Falls back to `modloader/examples/` when `--mods` is omitted. |
| `offline/scenarios_catalog` | Discovers all scenarios under `tools/playtest/scenarios/` and validates `tools/playtest/regressions.md` via `coverage.parse_catalog`. |

### Limits

- `offline.py` has no standalone CLI entry point; invoke it via `playtest.py offline` or Python import.
- Checks that require RomFS report `not reachable` when no game data folder is found (never `failed`).

---

## `compare.py` — diff two `result.json` baselines

`compare.py` compares two `result.json` files produced by `playtest.py --out` (before vs after a change) and highlights status transitions, changed `observed_data`, timing slowdowns, and peak memory deltas.

### Usage

```bash
python tools/playtest/compare.py <before.json> <after.json> [options]
```

| Option | Default | What it does |
|---|---|---|
| `--slow-threshold FLOAT` | `1.25` | Speed ratio (`after / before`) above which a case is flagged slower. |
| `--min-delta-s FLOAT` | `0.05` | Minimum absolute slowdown in seconds before flagging (avoids noise on sub-50 ms cases). |
| `--fail-on-data-diff` | off | Exit `1` if any case's recorded `observed_data` changed. |
| `--fail-on-slower` | off | Exit `1` if any case exceeded the slowdown thresholds. |
| `--json` | off | Emit machine-readable JSON instead of text. |

### Example

```bash
python tools/playtest/playtest.py --fake --out build/before code/species_catalog
python tools/playtest/playtest.py --fake --out build/after code/species_catalog
python tools/playtest/compare.py build/before/result.json build/after/result.json
```

### Exit codes

- `0`: no regressions (and no triggered `--fail-on-*` flags).
- `1`: at least one case regressed (e.g. `observed` -> `failed` or `tool fault`), or `--fail-on-data-diff` / `--fail-on-slower` triggered.
- `2`: failed to load or parse either JSON file.

---

## `coverage.py` — regression catalog audit

`coverage.py` parses `tools/playtest/regressions.md` offline (without running any tests) and checks that every referenced scenario or test file exists, every ID is unique, and coverage statuses are valid.

### Usage

```bash
python tools/playtest/coverage.py [options]
```

| Option | Default | What it does |
|---|---|---|
| `--catalog FILE` | `tools/playtest/regressions.md` | Path to the markdown regression table. |
| `--tools-dir DIR` | `tools/playtest` | Directory used to resolve relative script references. |
| `--fixes FILE` | *(none)* | Optional markdown file containing `#N` issue references to cross-check for untracked issues. |
| `--json` | off | Emit machine-readable JSON instead of the formatted table. |

### Output and exit codes

Prints totals (`Total`, `Scripted`, `Partial`, `No script`, `Visual-only`, `Issues tracked`), counts by level, and the formatted catalog table.

- `0`: catalog is valid and all referenced files exist.
- `1`: duplicate ID, unknown coverage status, missing referenced script, or unreadable catalog.

---

## `bridge.py` — TCP bridge client library

`bridge.py` implements the JSON-lines TCP client used by `playtest.py` and Python scenarios to talk to Ceus's console bridge (`CEUS_BRIDGE_PORT`; see [Console commands](commands.md)). It is a library module, not a standalone CLI.

### Key API (`BridgeClient`)

```python
from bridge import BridgeClient

with BridgeClient(port=7777, default_timeout=30.0) as client:
    info = client.call("lab.info")            # returns result, raises BridgeCommandError on ok=false
    caps = client.help()                      # caches command list and level tags
    rows = client.batch(["state", "player.pos"])  # auto-chunks into `batch` RPCs
```

### Protocol limits and safety behavior

- **Wire limits:** `MAX_CMD_BYTES = 4095`, `MAX_RESULT_BYTES = 32768`, `MAX_BATCH_BYTES = 262144` (256 KiB), `MAX_BATCH_CMDS = 1024`, `MAX_BATCH_RESULT_BYTES = 4 MiB`.
- **Automatic splitting:** `batch()` splits command lists by count and byte size (`split_batch_chunks`) and recursively halves a chunk if the bridge reports a batch result-buffer overflow. If a server does not support `batch`, it falls back cleanly to single commands.
- **Per-command overflow:** if a single command exceeds `MAX_RESULT_BYTES`, `raw_call()` / `call()` raises `BridgeResultTooLargeError` (and `batch()` marks that item `tool_fault=True`) rather than failing a game assertion.
- **Reconnects:** `BridgeClient` automatically retries transient socket disconnects up to `reconnect_attempts` times when `alive_check` confirms the game process is still alive.

---

## `game.py` — headless process lifecycle library

`game.py` starts, monitors, and stops an isolated Ceus process (or `fake_game.py` when `fake=True`) for `playtest.py` and custom Python scripts. It is a library module, not a standalone CLI.

### Key API (`GameProcess` and helpers)

```python
from game import GameProcess

with GameProcess(level="code", fake=True) as proc:
    ans = proc.bridge.call("ping")
```

- **Isolation:** every run gets a fresh temporary directory with its own `ceus.ini`, `save/`, `mods/`, and `ceus.log`. All inherited `CEUS_*` environment variables are stripped first, then safe defaults are set (`CEUS_DATA`, `CEUS_SETTINGS`, `CEUS_SAVE_DIR`, `CEUS_MODS_DIR`, `CEUS_BRIDGE_PORT=0`, `CEUS_NO_AUDIO=1`, `CEUS_NO_USER_INPUT=1`, `CEUS_HIDDEN=1`, `CEUS_KBD_AUTO=Test`). Player saves and settings are never touched.
- **Memory floors:** before launching, `wait_for_memory()` checks free host RAM (default `3.0 GiB` for `code` / `frozen`, `7.0 GiB` for `full`) and fails with `MemoryInsufficientError` rather than OOMing the PC.
- **Safe shutdown:** sends `quit` over the bridge first, then terminates **only its own PID** (`_safe_terminate_pid`) if needed — never killing by process name. Temporary files are removed on exit; `ceus.log` is preserved only on failure or when `keep_log=True`.
- **Log inspection:** `find_log_errors(lines)` scans log output for fatal/crash/hang signatures (`FATAL`, `[crash]`, `[hang]`, `EXCEPTION`, `segfault`, etc.) so silent crashes never pass.

### Discovery environment variables

Helper functions (`find_ceus_exe`, `find_data_dir`, `find_frozen_file`) check these environment variables before falling back to repository/OS defaults:

| Variable | Used by | What it overrides |
|---|---|---|
| `CEUS_TEST_EXE` | `find_ceus_exe()` | Path to `Ceus.exe` / `Ceus` (fallback: `build/lab`, `build/console`, `build/Ceus*`). |
| `CEUS_TEST_DATA` | `find_data_dir()` | Read-only game data folder containing `extracted/` (preferred over `CEUS_DATA`). |
| `CEUS_DATA` | `find_data_dir()` | Fallback data folder if `CEUS_TEST_DATA` is unset (overridden per child process to the scratch dir). |
| `CEUS_FROZEN_FILE` | `find_frozen_file()` | Frozen world snapshot for `--lab=frozen:FILE` (fallback: `build/frozen.bin`). |
| `CEUS_SAVE_DIR` | Child process env | Set automatically to the run's isolated `save/` copy so player saves stay untouched. |
