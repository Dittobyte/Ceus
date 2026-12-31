---
title: Testing
nav_order: 6
has_children: true
---

# Bulk testing without launching the game

Ceus includes a test toolkit under `tools/playtest/`. It runs the game's own code directly — no window, no picture, no sound, no mouse or keyboard — and checks hundreds or thousands of cases in seconds.

**Rule number one:** the game's own code does the work. Tests never reimplement game formulas (stats, damage, catch rates, drops, or quests). They put the real game code in a situation, let it run, check invariants, and compare outputs against a saved baseline with `compare.py`.

## First run in three commands

Run from the repository root (standard-library Python 3.12+ only, Windows and Linux):

```bash
# 1. Check what scenarios exist and validate their syntax (no game launched)
python tools/playtest/playtest.py --plan

# 2. Run offline checks on your game data and mods (no game process)
python tools/playtest/playtest.py offline

# 3. Run the fast code-level bulk tables and save a baseline in build/
python tools/playtest/playtest.py code/ --out build/playtest-before
```

After changing Ceus or a mod, run again into a new folder and diff the two runs:

```bash
python tools/playtest/playtest.py code/ --out build/playtest-after
python tools/playtest/compare.py build/playtest-before/result.json build/playtest-after/result.json
```

> [!NOTE]
> Saved `result.json` files and frozen world snapshots contain outputs from your game data. Keep them inside the local, git-ignored `build/` folder and never commit or share them.

## Levels: always use the cheapest one

Running a full game takes gigabytes of RAM and seconds to boot. The runner groups scenarios into four levels and always picks the cheapest level that supports the commands a scenario needs:

| Level | Flag / mode | What runs | When to use |
|---|---|---|---|
| `offline` | `playtest.py offline` | Pure Python readers on your read-only data folder and mods | RomFS structure, `app_config` settings rows, script records, message `.dat`/`.tbl` pairs, mod `changes/*.toml` merges |
| `code` | `--lab=code` | Game code, heaps, and files only; no boot, no main loop, batched over TCP | Bulk tables: every species, stats, experience, damage, items, shops, drops, evolutions, catch rates, text and script loading |
| `frozen` | `--lab=frozen:FILE` | Copy-on-write snapshot of a field world; `lab.reset` drops changed pages between cases | Player/bag/time/weather/spawn queries that need managers and world objects without booting |
| `full` | `--lab` (or `--play` hidden) | Full headless game with virtual ticks (1 process at a time, requires >= 7 GiB free RAM) | Only when `--full` is passed or a scenario is explicitly named: walking, warps, battles, quests, settings pages, save/reload, soak tests |

## Useful options

| Option | What it does |
|---|---|
| `--list` | List every scenario, its inferred level, and its expanded row count |
| `--plan` | Validate scenario files and show the level grouping without starting Ceus |
| `--full` | Allow `full`-level scenarios (always runs 1 process at a time) |
| `--jobs N` | Run up to `N` parallel processes for `code` / `frozen` (automatically capped by free memory) |
| `--out DIR` | Save `result.json`, `report.txt`, and logs of failed runs to `DIR` (creates a `run-*` subfolder if non-empty) |
| `--json` | Print machine-readable JSON only to stdout |
| `--retry-isolated` | Automatically retry any failure from a shared process alone in a fresh process, keeping both outcomes |
| `--fail-fast` | Stop immediately after the first `failed` or `tool fault` scenario |
| `--exe`, `--data`, `--frozen-file`, `--save`, `--mods` | Override auto-discovered paths (`build/lab` or `build/console`, OS default data folder, `build/frozen.bin`) |
| `--fake` | Run against `fake_game.py` (for testing the toolkit itself) |

## Reading results and statuses

Each scenario prints one line with its status, level, duration, and row count, followed by a per-level summary (cases, rows/min, peak memory) and detailed failure diagnostics (last commands, game state, and new log errors):

| Status | Meaning |
|---|---|
| `observed` | Every command and expectation succeeded with zero new error lines in the log and a clean exit. |
| `failed` | A game expectation failed, a command returned an error, a new `FATAL`/`[crash]`/`[hang]` line appeared in the log, or the game crashed/hung. |
| `not reachable` | A required bridge command is not implemented in this build yet, or a `frozen` snapshot file is absent. Never counted as a failure. |
| `tool fault` | The runner, bridge transport, memory preflight, or single-command buffer limit hit a tooling problem. |

Exit codes: `0` = all `observed`, `1` = at least one `failed`, `2` = `tool fault` or bad arguments, `3` = only `not reachable`.

## Regression catalog and self-tests

```bash
# Inspect regression coverage offline (validates all scenario links in regressions.md)
python tools/playtest/coverage.py

# Run the toolkit's own unit and fault-injection tests against fake_game.py (a few seconds)
python -m unittest discover -s tools/playtest/tests -v
```

## Related pages

- [Writing scenarios](scenarios.md) — plain-text, JSON, and Python scenario formats
- [Console commands](commands.md) — live bridge commands and protocol (`CEUS_DEV`, `CEUS_BRIDGE_PORT`)
- [The lab](lab.md) — `--lab=code`, `--lab=frozen`, and headless `--lab` deterministic runs
- [Smoothness analysis](smoothness.md) — measuring 60 FPS frame motion and artifacts (`smoothness.py`)
- [Playtest tools reference](tools.md) — `offline.py`, `compare.py`, `coverage.py`, `bridge.py`, and `game.py`
