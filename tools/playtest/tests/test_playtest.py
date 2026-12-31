#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for scenario parsing, game process management, playtest CLI, and fault proofs."""
from __future__ import annotations

import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest

PLAYTEST_DIR = Path(__file__).resolve().parent.parent
if str(PLAYTEST_DIR) not in sys.path:
    sys.path.insert(0, str(PLAYTEST_DIR))

from game import GameProcess, GameProcessError, find_log_errors, free_memory_gib  # noqa: E402
import playtest  # noqa: E402
from scenario import (  # noqa: E402
    STATUS_FAILED,
    STATUS_NOT_REACHABLE,
    STATUS_OBSERVED,
    STATUS_TOOL_FAULT,
    ScenarioParseError,
    discover_scenarios,
    load_scenario,
)


class ScenarioAndGameTests(unittest.TestCase):
    def test_discover_real_scenarios_and_plan(self) -> None:
        scenarios = discover_scenarios(PLAYTEST_DIR / "scenarios")
        self.assertGreaterEqual(len(scenarios), 18)
        names = {s.name for s in scenarios}
        self.assertIn("code/species_catalog", names)
        self.assertIn("code/species_stats", names)
        self.assertIn("frozen/field_state", names)
        self.assertIn("full/soak_field", names)

        # Default selection skips full scenarios unless --full is passed
        sel, skipped, _ = playtest.select_scenarios(
            scenarios, [], scenarios_dir=PLAYTEST_DIR / "scenarios", allow_full=False
        )
        self.assertTrue(all(s.infer_level() != "full" for s in sel))
        self.assertGreater(len(skipped), 0)

        # Explicitly naming a full scenario selects it even without --full
        sel_one, _, _ = playtest.select_scenarios(
            scenarios, ["full/boot_title"], scenarios_dir=PLAYTEST_DIR / "scenarios", allow_full=False
        )
        self.assertEqual([s.name for s in sel_one], ["full/boot_title"])

    def test_parse_json_and_invalid_scenarios(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "sample.json"
            p.write_text(json.dumps({
                "name": "code/json_test",
                "level": "code",
                "table": {"species": "25..26", "level": [10, 50]},
                "steps": ["do calc.stats {species} {level}", "expect ok", "expect hp >= 1", "record s{species}_{level}"],
            }), encoding="utf-8")
            sc = load_scenario(p)
            self.assertEqual(sc.case_count, 4)
            self.assertTrue(sc.can_bulk_batch())

            bad = Path(td) / "bad.scn"
            bad.write_text("level invalid_lvl\ndo ping\n", encoding="utf-8")
            with self.assertRaises(ScenarioParseError):
                load_scenario(bad)

    def test_game_process_lifecycle_and_cleanup(self) -> None:
        self.assertIsNotNone(free_memory_gib())
        with tempfile.TemporaryDirectory() as td:
            gp = GameProcess(level="code", fake=True, scratch_root=td)
            br = gp.start()
            run_dir = gp.run_dir
            self.assertIsNotNone(run_dir)
            self.assertTrue(run_dir.is_dir())
            self.assertEqual(br.ping(), "pong")
            self.assertGreater(gp.peak_rss_mb, 0.0)
            rc = gp.stop()
            self.assertEqual(rc, 0)
            # On clean run, temp dir is cleaned up and no log is kept
            self.assertFalse(run_dir.exists())
            self.assertIsNone(gp.preserved_log)

    def test_game_process_keeps_log_on_failure(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out_log = Path(td) / "saved.log"
            gp = GameProcess(level="code", fake=True, scratch_root=td)
            gp.start()
            gp.mark_failed()
            gp.stop(save_log_to=out_log)
            self.assertTrue(out_log.is_file())
            self.assertIn("[bridge] listening on 127.0.0.1:", out_log.read_text(encoding="utf-8"))

    def test_full_suite_against_fake_game(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out_dir = Path(td) / "out"
            with contextlib.redirect_stdout(io.StringIO()):
                rc = playtest.main([
                    "code/", "frozen/", "full/",
                    "--full", "--fake", "--jobs", "2",
                    "--out", str(out_dir), "--scratch", td,
                    "--json",
                ])
            # Also verify saved result.json
            res_file = out_dir / "result.json"
            self.assertTrue(res_file.is_file())
            data = json.loads(res_file.read_text(encoding="utf-8"))
            failed_rows = [(r["name"], r["reason"]) for r in data["rows"] if r["status"] != STATUS_OBSERVED]
            self.assertEqual(rc, 0, f"expected exit 0, got {rc}: {failed_rows}")
            self.assertEqual(data["counts"]["failed"], 0)
            self.assertEqual(data["counts"]["tool fault"], 0)
            self.assertIn("code", data["levels"])
            self.assertIn("frozen", data["levels"])
            self.assertIn("full", data["levels"])
            # Full must always use 1 worker even when --jobs 2 was passed!
            self.assertEqual(data["levels"]["full"]["workers"], 1)
            self.assertGreater(data["subcases"], 1000)

    def test_missing_command_is_not_reachable_not_failed(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out_dir = Path(td) / "out"
            with contextlib.redirect_stdout(io.StringIO()):
                rc = playtest.main([
                    "code/move_damage",
                    "--fake", "--fake-arg=--disable-cmd=calc.damage",
                    "--out", str(out_dir), "--scratch", td, "--json",
                ])
            self.assertEqual(rc, 3)  # exit 3 = not reachable only
            data = json.loads((out_dir / "result.json").read_text(encoding="utf-8"))
            self.assertEqual(data["rows"][0]["status"], STATUS_NOT_REACHABLE)
            self.assertIn("calc.damage", data["rows"][0]["reason"])


class FaultDetectionProofTests(unittest.TestCase):
    """Proof that playtest.py catches real faults and blames the right case."""

    def _run_quiet(self, argv: list[str]) -> int:
        with contextlib.redirect_stdout(io.StringIO()):
            return playtest.main(argv)

    def _write_scn(self, directory: Path, name: str, body: str) -> Path:
        p = directory / f"{name}.scn"
        p.write_text(body, encoding="utf-8", newline="\n")
        return p

    def test_fault_wrong_value_caught_as_failed(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            out_dir = Path(td) / "out"
            rc = self._run_quiet([
                "code/species_stats",
                "--fake", '--fake-arg=--fault={"bad_value":"zero_hp"}',
                "--out", str(out_dir), "--scratch", td, "--json",
            ])
            self.assertEqual(rc, 1)
            data = json.loads((out_dir / "result.json").read_text(encoding="utf-8"))
            self.assertEqual(data["rows"][0]["status"], STATUS_FAILED)
            self.assertIn("hp >= 1", data["rows"][0]["reason"])

    def test_fault_crash_blamed_on_exact_case_and_recovers(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            sdir = Path(td) / "scns"
            sdir.mkdir()
            self._write_scn(sdir, "a_ok", "name a_ok\nlevel code\ndo ping\nexpect ok\n")
            self._write_scn(sdir, "b_crash", "name b_crash\nlevel code\ndo fake.fault crash\nexpect ok\n")
            self._write_scn(sdir, "c_after", "name c_after\nlevel code\ndo ping\nexpect ok\n")

            out_dir = Path(td) / "out"
            rc = self._run_quiet([
                "--scenarios-dir", str(sdir),
                "--fake", "--jobs", "1",
                "--out", str(out_dir), "--scratch", td, "--json",
            ])
            self.assertEqual(rc, 1)
            rows = {r["name"]: r for r in json.loads((out_dir / "result.json").read_text())["rows"]}
            self.assertEqual(rows["a_ok"]["status"], STATUS_OBSERVED)
            self.assertEqual(rows["b_crash"]["status"], STATUS_FAILED)
            self.assertTrue("crashed" in rows["b_crash"]["reason"] or rows["b_crash"]["log_errors"])
            # Process restarted cleanly so c_after still runs and succeeds!
            self.assertEqual(rows["c_after"]["status"], STATUS_OBSERVED)

    def test_fault_hang_caught_as_failed_with_timeout(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            sdir = Path(td) / "scns"
            sdir.mkdir()
            self._write_scn(sdir, "hang_case", "name hang_case\nlevel code\ntimeout 0.4\ndo fake.fault hang 5\nexpect ok\n")
            out_dir = Path(td) / "out"
            rc = self._run_quiet([
                "--scenarios-dir", str(sdir),
                "--fake", "--timeout", "0.4",
                "--out", str(out_dir), "--scratch", td, "--json",
            ])
            self.assertEqual(rc, 1)
            row = json.loads((out_dir / "result.json").read_text())["rows"][0]
            self.assertEqual(row["status"], STATUS_FAILED)
            self.assertIn("hang/timeout", row["reason"])

    def test_fault_new_log_error_blamed_on_exact_case(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            sdir = Path(td) / "scns"
            sdir.mkdir()
            self._write_scn(sdir, "a_clean", "name a_clean\nlevel code\ndo ping\nexpect ok\n")
            self._write_scn(sdir, "b_logerr", "name b_logerr\nlevel code\ndo fake.fault log_error\nexpect ok\n")
            self._write_scn(sdir, "c_clean", "name c_clean\nlevel code\ndo ping\nexpect ok\n")
            out_dir = Path(td) / "out"
            rc = self._run_quiet([
                "--scenarios-dir", str(sdir),
                "--fake", "--jobs", "1",
                "--out", str(out_dir), "--scratch", td, "--json",
            ])
            self.assertEqual(rc, 1)
            rows = {r["name"]: r for r in json.loads((out_dir / "result.json").read_text())["rows"]}
            self.assertEqual(rows["a_clean"]["status"], STATUS_OBSERVED)
            self.assertEqual(rows["b_logerr"]["status"], STATUS_FAILED)
            self.assertTrue(rows["b_logerr"]["log_errors"])
            self.assertEqual(rows["c_clean"]["status"], STATUS_OBSERVED)

    def test_fault_dropped_connection_detected(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            sdir = Path(td) / "scns"
            sdir.mkdir()
            self._write_scn(sdir, "drop_case", "name drop_case\nlevel code\ndo data.species 25\nexpect ok\n")
            out_dir = Path(td) / "out"
            rc = self._run_quiet([
                "--scenarios-dir", str(sdir),
                "--fake", '--fake-arg=--fault={"kind":"drop","on_cmd":"data.species"}',
                "--out", str(out_dir), "--scratch", td, "--json",
            ])
            self.assertIn(rc, (1, 2))
            row = json.loads((out_dir / "result.json").read_text())["rows"][0]
            self.assertEqual(row["status"], STATUS_TOOL_FAULT)
            self.assertIn("disconnected", row["reason"])

    def test_retry_isolated_and_fail_fast(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            sdir = Path(td) / "scns"
            sdir.mkdir()
            self._write_scn(sdir, "a_fail", "name a_fail\nlevel code\ndo ping\nexpect result == nope\n")
            self._write_scn(sdir, "b_ok", "name b_ok\nlevel code\ndo ping\nexpect ok\n")
            out_retry = Path(td) / "out_retry"
            rc = self._run_quiet([
                "--scenarios-dir", str(sdir),
                "--fake", "--retry-isolated",
                "--out", str(out_retry), "--scratch", td, "--json",
            ])
            self.assertEqual(rc, 1)
            rows = json.loads((out_retry / "result.json").read_text())["rows"]
            self.assertEqual(len(rows), 2)
            self.assertEqual(rows[0]["retry"]["status"], STATUS_FAILED)

            out_ff = Path(td) / "out_ff"
            rc2 = self._run_quiet([
                "--scenarios-dir", str(sdir),
                "--fake", "--fail-fast",
                "--out", str(out_ff), "--scratch", td, "--json",
            ])
            self.assertEqual(rc2, 1)
            rows_ff = json.loads((out_ff / "result.json").read_text())["rows"]
            self.assertEqual(len(rows_ff), 1)


if __name__ == "__main__":
    unittest.main()
