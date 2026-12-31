#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Python soak scenario: advance thousands of virtual ticks while watching RSS and log errors.

Catches memory leaks (e.g. #7) and rare worker-thread crashes over sustained play.
Set CEUS_SOAK_TICKS (default 3000) and CEUS_SOAK_MAX_GROWTH_MB (default 512) to tune.
"""
from __future__ import annotations

import os

META = {
    "name": "full/soak_field",
    "description": "Advance thousands of ticks in the field while monitoring RSS growth and log errors",
    "level": "full",
    "tags": ["soak", "stability", "full"],
    "requires": ["lab.step", "state"],
    "timeout": 180.0,
}


def run(game):
    game.require("lab.step", "state")
    total_ticks = int(os.environ.get("CEUS_SOAK_TICKS", "3000"))
    chunk = max(1, min(300, total_ticks // 10 or 1))
    max_growth_mb = float(os.environ.get("CEUS_SOAK_MAX_GROWTH_MB", "512.0"))

    start_mem = game.sample_memory_mb()
    peak_mem = start_mem or 0.0
    stepped = 0

    while stepped < total_ticks:
        n = min(chunk, total_ticks - stepped)
        game.step(n)
        stepped += n
        st = game.state()
        if not isinstance(st, dict):
            raise AssertionError(f"invalid state during soak at tick {stepped}: {st!r}")
        cur_mem = game.sample_memory_mb()
        if cur_mem is not None and cur_mem > peak_mem:
            peak_mem = cur_mem
        if start_mem is not None and cur_mem is not None:
            growth = cur_mem - start_mem
            if growth > max_growth_mb:
                raise AssertionError(
                    f"memory grew by {growth:.1f} MB ({start_mem:.1f} -> {cur_mem:.1f} MB) "
                    f"at tick {stepped}, exceeding limit {max_growth_mb:.1f} MB"
                )

    summary = {
        "ticks_stepped": stepped,
        "start_rss_mb": start_mem,
        "peak_rss_mb": round(peak_mem, 1),
        "growth_mb": round(peak_mem - start_mem, 1) if start_mem is not None else None,
    }
    game.record("soak", summary)
    return summary
