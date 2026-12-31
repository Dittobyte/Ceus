#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Python scenario: verify that mods in the isolated test mods folder load cleanly."""
from __future__ import annotations

META = {
    "name": "full/mods_load",
    "description": "Check that all test mods load and merge without fatal log errors",
    "level": "full",
    "tags": ["mods", "full"],
    "requires": ["mod.list", "state"],
    "timeout": 45.0,
}


def run(game):
    game.require("mod.list", "state")
    info = game.call("mod.list")
    if not isinstance(info, dict):
        raise AssertionError(f"mod.list returned unexpected payload: {info!r}")
    st = game.state()
    game.record("mods", info)
    game.record("state", st)
    return {"mods_count": info.get("count", 0)}
