#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for compare.py, coverage.py, and offline.py (synthetic data only)."""
from __future__ import annotations

import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest

PLAYTEST_DIR = Path(__file__).resolve().parent.parent
if str(PLAYTEST_DIR) not in sys.path:
    sys.path.insert(0, str(PLAYTEST_DIR))

import compare  # noqa: E402
import coverage  # noqa: E402
import offline  # noqa: E402
from scenario import STATUS_FAILED, STATUS_OBSERVED  # noqa: E402


def _make_app_config_bin(rows: list[tuple[str, list[str], str, str]]) -> bytes:
    """Build a minimal valid FlatBuffer app_config binary for unit testing."""
    b = bytearray(struct.pack("<IHHH", 12, 6, 8, 4) + b"\0\0" + struct.pack("<iI", 8, 4) + struct.pack("<I", len(rows)))
    slots = len(b)
    b += bytes(4 * len(rows))

    def put_str(ref: int, s: str) -> None:
        while len(b) % 4:
            b.append(0)
        struct.pack_into("<I", b, ref, len(b) - ref)
        raw = s.encode("utf-8")
        b.extend(struct.pack("<I", len(raw)) + raw + b"\0")

    for i, (key, vals, lo, hi) in enumerate(rows):
        b += bytes(-len(b) % 8)
        vt = len(b)
        b += struct.pack("<HH", 18, 40) + struct.pack("<7H", 4, 32, 8, 12, 16, 20, 24)
        b += bytes(-len(b) % 8)
        t = len(b)
        struct.pack_into("<I", b, slots + 4 * i, t - slots - 4 * i)
        b += struct.pack("<i", t - vt) + bytes(4) + struct.pack("<I", 2) + bytes(28)
        put_str(t + 24, "")
        while len(b) % 4:
            b.append(0)
        struct.pack_into("<I", b, t + 20, len(b) - t - 20)
        v = len(b)
        b += struct.pack("<I", len(vals)) + bytes(4 * len(vals))
        for k, val in enumerate(vals):
            put_str(v + 4 + 4 * k, val)
        put_str(t + 16, hi)
        put_str(t + 12, lo)
        put_str(t + 4, key)
    return bytes(b)


def _make_ahtb(labels: list[str]) -> bytes:
    out = bytearray(b"AHTB" + struct.pack("<I", len(labels)))
    for i, lbl in enumerate(labels):
        raw = lbl.encode("utf-8") + b"\0"
        out += struct.pack("<QH", i + 1, len(raw)) + raw
    return bytes(out)


def _make_msg_dat(count: int) -> bytes:
    # Minimal valid header: n_sec=1, n_lines=count, pad=0, sec_off=16, section bytes follow
    sec = bytearray(struct.pack("<I", 4 + count * 8 + count * 4))
    str_off = 4 + count * 8
    for i in range(count):
        sec += struct.pack("<IHH", str_off + i * 4, 2, 0)
    sec += b"\x00" * (count * 4)
    return struct.pack("<HHIII", 1, count, 0, 0, 16) + bytes(sec)


class CompareTests(unittest.TestCase):
    def test_compare_statuses_data_diffs_and_timing(self) -> None:
        before = {
            "elapsed_s": 2.0,
            "levels": {"code": {"elapsed_s": 2.0, "peak_rss_mb": 50.0, "subcases_per_min": 600.0}},
            "rows": [
                {"name": "a", "level": "code", "status": "failed", "elapsed_s": 0.5, "observed_data": {}},
                {"name": "b", "level": "code", "status": "observed", "elapsed_s": 0.4, "observed_data": {"k1": 10}},
                {"name": "c", "level": "code", "status": "observed", "elapsed_s": 0.2, "observed_data": {"hp": 50}},
            ],
        }
        after = {
            "elapsed_s": 3.0,
            "levels": {"code": {"elapsed_s": 3.0, "peak_rss_mb": 65.0, "subcases_per_min": 400.0}},
            "rows": [
                {"name": "a", "level": "code", "status": "observed", "elapsed_s": 0.5, "observed_data": {}},
                {"name": "b", "level": "code", "status": "failed", "reason": "boom", "elapsed_s": 0.4, "observed_data": {"k1": 10}},
                {"name": "c", "level": "code", "status": "observed", "elapsed_s": 0.8, "observed_data": {"hp": 75}},
            ],
        }
        diff = compare.compare_results(before, after, slow_threshold=1.25, min_delta_s=0.05)
        self.assertEqual(diff["summary"]["improved"], 1)
        self.assertEqual(diff["summary"]["regressed"], 1)
        self.assertEqual(diff["summary"]["data_diffs"], 1)
        self.assertEqual(diff["summary"]["slower"], 1)
        text = compare.render_comparison(diff)
        self.assertIn("Regressed", text)
        self.assertIn("Improved", text)
        self.assertIn("Observed data changes", text)
        self.assertIn("Slower", text)


class CoverageTests(unittest.TestCase):
    def test_real_regressions_catalog_is_valid(self) -> None:
        rows = coverage.parse_catalog(PLAYTEST_DIR / "regressions.md", tools_dir=PLAYTEST_DIR)
        self.assertGreaterEqual(len(rows), 15)
        report = coverage.build_report(rows)
        self.assertGreater(report["summary"]["scripted"], 5)
        table = coverage.render_table(report)
        self.assertIn("Ceus Regression Catalog Coverage", table)

    def test_coverage_rejects_stale_script_and_duplicates(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            bad = Path(td) / "regressions.md"
            bad.write_text(
                "| ID | Symptom | Issues / Release | Level | Scenario | Gap & notes |\n"
                "|---|---|---|---|---|---|\n"
                "| R1 | bug | #1 | `code` | `does_not_exist.scn` | gap |\n"
                "| R1 | dup | #2 | `code` | None | gap |\n",
                encoding="utf-8",
            )
            with self.assertRaises(coverage.CatalogError) as ctx:
                coverage.parse_catalog(bad, tools_dir=Path(td))
            msg = str(ctx.exception)
            self.assertIn("stale script reference", msg)
            self.assertIn("duplicate ID", msg)


class OfflineTests(unittest.TestCase):
    def test_synthetic_romfs_dir_and_mod_merge_checks(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            romfs_dir = root / "extracted" / "romfs"
            cfg_dir = romfs_dir / "bin" / "misc" / "app_config"
            cfg_dir.mkdir(parents=True)
            cfg_bytes = _make_app_config_bin([
                ("TryCount_Item", ["3"], "0", "10"),
                ("Radius", ["40"], "1", "100"),
            ])
            (cfg_dir / "pokemon_rare.bin").write_bytes(cfg_bytes)

            msg_dir = romfs_dir / "bin" / "message" / "English" / "common"
            msg_dir.mkdir(parents=True)
            (msg_dir / "option.dat").write_bytes(_make_msg_dat(2))
            (msg_dir / "option.tbl").write_bytes(_make_ahtb(["msg_01", "msg_02", "END"]))

            with offline.RomfsReader(root) as reader:
                self.assertEqual(offline.check_romfs_index(reader)["status"], STATUS_OBSERVED)
                self.assertEqual(offline.check_app_configs(reader)["status"], STATUS_OBSERVED)
                self.assertEqual(offline.check_message_pairs(reader)["status"], STATUS_OBSERVED)

                # Valid two-mod merge with one conflict (reported cleanly, still valid)
                mods_dir = root / "mods"
                m1 = mods_dir / "mod_a" / "changes" / "bin" / "misc" / "app_config"
                m1.mkdir(parents=True)
                (mods_dir / "mod_a" / "mod.toml").write_text('id = "mod_a"\nname = "Mod A"\n', encoding="utf-8")
                (m1 / "pokemon_rare.bin.toml").write_text("TryCount_Item = 5\n", encoding="utf-8")

                m2 = mods_dir / "mod_b" / "changes" / "bin" / "misc" / "app_config"
                m2.mkdir(parents=True)
                (m2 / "pokemon_rare.bin.toml").write_text("TryCount_Item = 7\nRadius = 60\n", encoding="utf-8")

                res_ok = offline.check_mods_dir(mods_dir, reader)
                self.assertEqual(res_ok["status"], STATUS_OBSERVED)
                self.assertEqual(len(res_ok["observed_data"]["conflicts"]), 1)

                # Unknown key in mod must fail!
                (m2 / "pokemon_rare.bin.toml").write_text("NoSuchSetting = 99\n", encoding="utf-8")
                res_bad = offline.check_mods_dir(mods_dir, reader)
                self.assertEqual(res_bad["status"], STATUS_FAILED)
                self.assertIn("unknown setting key", res_bad["reason"])


if __name__ == "__main__":
    unittest.main()
