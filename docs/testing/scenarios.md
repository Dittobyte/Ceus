---
title: Writing scenarios
parent: Testing
nav_order: 2
---

# Writing scenarios

Scenarios live in `tools/playtest/scenarios/`, organized by level (`code/`, `frozen/`, `full/`). You can write a scenario in plain text (`.scn` or `.txt`), JSON (`.json`), or Python (`.py`).

If a command named by your scenario is not yet available in `help` on the running build, the runner reports `not reachable` instead of failing.

## Plain-text format (`.scn`)

Plain-text scenarios are designed so any developer or modder can write a bulk table in ten lines.

### Directives

| Directive | Meaning |
|---|---|
| `name <id>` | Scenario name (defaults to relative path without extension) |
| `description <text>` | One-line summary shown by `--list` |
| `level code\|frozen\|full\|auto` | Required level; `auto` infers the cheapest level from `help` |
| `tags a, b` | Optional tags for filtering on the command line |
| `requires cmd1, cmd2` | Extra commands that must exist in `help` |
| `batch on\|off` | Bundle table rows into `batch [...]` RPCs (default `on` for pure tables) |
| `reset on\|off` | Run `lab.reset` between sequential table rows (default `on`) |
| `save <path>` / `mods <path>` | Optional seed save or test mods folder copied into an isolated temp directory |
| `timeout <seconds>` | Per-command / wait timeout (default `30`) |

### Tables (bulk testing)

Define columns with ranges, lists, or pipe-separated rows. Multiple `table <col> = ...` lines form a Cartesian product:

```text
table species = 1..905
table level = [1, 50, 100]
table step_demo = 10..100 step 10
```

Or write explicit multi-column rows:

```text
table:
  hour | weather | expect_night
  10.0 | sunny   | false
  22.5 | rain    | true
```

Use `{column}` placeholders in commands, expectations, and `record` keys.

### Commands, waits, and expectations

- `do <command>` (or just `<command>`): send a bridge command.
- `repeat <N> <command>`: repeat a command `N` times.
- `wait-for <target> [op] <value> <N> ticks`: step ticks until a state/query matches (e.g. `wait-for state.phase battle 600 ticks`).
- `save-var <var> <field>`: save a field from the last reply into `{var}` for later steps.
- `reset`: call `lab.reset` explicitly mid-scenario.
- `record <key>`: store the last JSON result under `<key>` in `result.json` so `compare.py` can diff values across changes.
- `expect ok` / `expect error`: assert whether the previous command succeeded or errored.
- `expect <field_or_query> <op> <value>`:
  - Operators: `==`, `!=`, `<`, `<=`, `>`, `>=`, `in lo..hi`, `near x y z [tol]`, `contains text`, `nonzero`, `nonempty`, `exists`, `true`, `false`.
  - Queries: if the left side is a bridge command (`expect player.pos near 100 20 300 2.0`, `expect bag.count 17 >= 1`, `expect state.phase == field`), the runner queries the bridge directly.

### Complete example: bulk table at level `code`

```text
name code/species_stats
description Check leveled stats for representative species
level code
tags bulk, stats
batch on

table species = [25, 133, 155, 396, 501, 722]
table level = [1, 50, 100]
table effort = [0, 10]

do calc.stats {species} {level} {effort}
expect ok
expect species == {species}
expect hp >= 1
expect attack >= 1
expect speed >= 1
record sp{species}_lv{level}_el{effort}
```

Test it without launching the game first:

```bash
python tools/playtest/playtest.py --plan code/species_stats
```

## JSON format (`.json`)

Tools or generators can emit the same structure as JSON:

```json
{
  "name": "code/sample_json",
  "level": "code",
  "batch": true,
  "table": {
    "species": "1..20",
    "level": [1, 50]
  },
  "steps": [
    "do calc.stats {species} {level}",
    "expect ok",
    "expect hp >= 1",
    "record sp{species}_lv{level}"
  ]
}
```

## Python format (`.py`)

For soak tests, loops, or multi-step logic, write a `.py` file with a `META` dictionary and a `run(game)` function:

```python
META = {
    "name": "full/my_check",
    "description": "Custom multi-step check",
    "level": "full",
    "requires": ["lab.step", "state"],
    "timeout": 60.0,
}

def run(game):
    game.require("lab.step", "state")
    game.step(120)
    st = game.state()
    assert st.get("tick", 0) >= 120, st
    game.record("after_120", st)
```

`game` provides `call(cmd)`, `raw_call(cmd)`, `batch(cmds)`, `state()`, `step(ticks)`, `reset()`, `has(cmd)`, `require(*cmds)`, `record(key, val)`, and `sample_memory_mb()`.
