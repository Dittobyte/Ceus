#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Bulk code-level scenario: test calc.stats on EVERY species present in the game.

Queries `data.species 1..905` in one batch to discover every species with
`present == true` directly from the game's own table (zero hardcoded lists),
then computes leveled stats for every present species across levels [1, 25, 50, 75, 100]
and effort levels [0, 5, 10] via batched `calc.stats` calls.

Verifies universal invariants (never reimplementing game formulas):
  - all 6 stats >= 1
  - stats never decrease as level increases (for fixed effort)
  - stats never decrease as effort increases (for fixed level)
  - values are unchanged after `lab.reset`
Records every output for `compare.py` baseline diffing.
"""
from __future__ import annotations

META = {
    "name": "code/all_present_species_stats",
    "description": "Every present species across 5 levels x 3 effort ranks via calc.stats + lab.reset check",
    "level": "code",
    "tags": ["bulk", "stats", "species"],
    "requires": ["data.species", "calc.stats"],
    "timeout": 60.0,
}

LEVELS = (1, 25, 50, 75, 100)
EFFORTS = (0, 5, 10)
STAT_KEYS = ("hp", "attack", "defence", "sp_attack", "sp_defence", "speed")


def run(game):
    game.require("data.species", "calc.stats")

    # 1. Discover every species present in the game via one batch
    sp_cmds = [f"data.species {sp}" for sp in range(1, 906)]
    sp_replies = game.batch(sp_cmds)
    present_species: list[int] = []
    for sp, rep in enumerate(sp_replies, 1):
        if not rep.get("ok"):
            raise AssertionError(f"data.species {sp} failed: {rep.get('error')}")
        res = rep["result"]
        if res.get("present") is True:
            present_species.append(sp)
            if res.get("hp", 0) < 1:
                raise AssertionError(f"present species {sp} has hp < 1: {res}")

    if not present_species:
        raise AssertionError("no present species returned by data.species 1..905")

    # 2. Compute stats for every present species x LEVELS x EFFORTS in bulk batches
    stat_cmds: list[str] = []
    meta_keys: list[tuple[int, int, int]] = []
    for sp in present_species:
        for lv in LEVELS:
            for ef in EFFORTS:
                stat_cmds.append(f"calc.stats {sp} {lv} {ef}")
                meta_keys.append((sp, lv, ef))

    stat_replies = game.batch(stat_cmds)
    grid: dict[tuple[int, int, int], dict[str, int]] = {}
    for (sp, lv, ef), rep in zip(meta_keys, stat_replies):
        if not rep.get("ok"):
            raise AssertionError(f"calc.stats {sp} {lv} {ef} failed: {rep.get('error')}")
        res = rep["result"]
        for k in STAT_KEYS:
            val = res.get(k)
            if not isinstance(val, int) or val < 1:
                raise AssertionError(f"invalid stat {k}={val!r} for species={sp} lv={lv} ef={ef}")
        grid[(sp, lv, ef)] = res
        game.record(f"sp{sp}_lv{lv}_ef{ef}", {k: res[k] for k in STAT_KEYS})

    # 3. Monotonicity invariants (higher level / higher effort must not lower stats)
    for sp in present_species:
        for ef in EFFORTS:
            for i in range(len(LEVELS) - 1):
                lo, hi = grid[(sp, LEVELS[i], ef)], grid[(sp, LEVELS[i + 1], ef)]
                for k in STAT_KEYS:
                    if hi[k] < lo[k]:
                        raise AssertionError(
                            f"species {sp} ef={ef} {k} decreased from lv {LEVELS[i]} ({lo[k]}) to lv {LEVELS[i + 1]} ({hi[k]})"
                        )
        for lv in LEVELS:
            for i in range(len(EFFORTS) - 1):
                lo, hi = grid[(sp, lv, EFFORTS[i])], grid[(sp, lv, EFFORTS[i + 1])]
                for k in STAT_KEYS:
                    if hi[k] < lo[k]:
                        raise AssertionError(
                            f"species {sp} lv={lv} {k} decreased from ef {EFFORTS[i]} ({lo[k]}) to ef {EFFORTS[i + 1]} ({hi[k]})"
                        )

    # 4. Verify determinism across lab.reset
    sample_sp = present_species[0]
    before_reset = grid[(sample_sp, 50, 5)]
    if game.has("lab.reset"):
        game.call("lab.reset")
        after_reset = game.call(f"calc.stats {sample_sp} 50 5")
        if after_reset != before_reset:
            raise AssertionError(f"calc.stats changed after lab.reset: {before_reset} != {after_reset}")

    return {
        "present_species_count": len(present_species),
        "stat_cases_checked": len(stat_cmds),
    }
