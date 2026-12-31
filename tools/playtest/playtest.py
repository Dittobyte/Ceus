#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""One-command bulk playtest runner for Ceus.

Runs scenarios at the cheapest level that supports their commands:
  1. code   (--lab=code)          - direct game code/data calls, batched, parallelizable
  2. frozen (--lab=frozen:FILE)   - copy-on-write frozen world snapshot, lab.reset between cases
  3. full   (--lab / --play)      - full headless game, only when --full or explicitly named, 1 process at a time

And `playtest.py offline` runs offline data/mod/catalog checks with no game process.
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
import time
from typing import Any, Sequence

# Allow running directly as `python tools/playtest/playtest.py` from any working directory.
_THIS_DIR = Path(__file__).resolve().parent
if str(_THIS_DIR) not in sys.path:
    sys.path.insert(0, str(_THIS_DIR))

from bridge import (  # noqa: E402
    BridgeDisconnectedError,
    BridgeError,
    BridgeTimeoutError,
    LEVEL_ORDER,
    MAX_BATCH_CMDS,
)
from game import (  # noqa: E402
    DEFAULT_MIN_MEM_GIB,
    GameProcess,
    GameProcessError,
    InsufficientMemoryError,
    REPO_ROOT,
    find_ceus_exe,
    find_data_dir,
    find_frozen_file,
    free_memory_gib,
)
import offline as offline_mod  # noqa: E402
from scenario import (  # noqa: E402
    STATUS_FAILED,
    STATUS_NOT_REACHABLE,
    STATUS_OBSERVED,
    STATUS_TOOL_FAULT,
    Scenario,
    ScenarioParseError,
    discover_scenarios,
    execute_scenario,
    load_scenario,
)

DEFAULT_SCENARIOS_DIR = _THIS_DIR / "scenarios"

# Approximate RAM budget per worker process for capping --jobs automatically.
_WORKER_RAM_GIB: dict[str, float] = {
    "code": 0.5,
    "frozen": 1.0,
    "full": 4.5,
}


def select_scenarios(
    all_scenarios: Sequence[Scenario],
    selectors: Sequence[str],
    *,
    scenarios_dir: Path,
    allow_full: bool,
) -> tuple[list[Scenario], list[Scenario], list[str]]:
    """Filter scenarios by selectors and --full gating.

    Returns (selected, skipped_full, explicit_names).
    A `full`-level scenario runs ONLY when `--full` is True OR when explicitly named.
    """
    if not selectors:
        selected: list[Scenario] = []
        skipped_full: list[Scenario] = []
        for sc in all_scenarios:
            lvl = sc.infer_level()
            if lvl == "full" and not allow_full:
                skipped_full.append(sc)
            else:
                selected.append(sc)
        return selected, skipped_full, []

    chosen: list[Scenario] = []
    seen: set[str] = set()
    explicit_names: list[str] = []
    skipped_full = []

    for raw_sel in selectors:
        sel = raw_sel.replace("\\", "/").strip()
        if not sel:
            continue

        # Direct path to a scenario file on disk
        cand_path = Path(raw_sel)
        if cand_path.is_file():
            sc = load_scenario(cand_path, base_dir=scenarios_dir)
            key = str(sc.path.resolve())
            if key not in seen:
                seen.add(key)
                chosen.append(sc)
                explicit_names.append(sc.name)
            continue

        # Prefix/directory selector (e.g. `code/`, `full/`, `battle/`) vs exact name vs tag
        is_prefix = sel.endswith("/")
        prefix = sel.rstrip("/")
        matched_any = False
        for sc in all_scenarios:
            rel = sc.name.replace("\\", "/")
            stem = sc.path.stem
            exact = (rel == sel or stem == sel)
            dir_match = is_prefix and (rel.startswith(prefix + "/") or rel == prefix)
            group_match = (not is_prefix) and (rel.startswith(prefix + "/") or sel in sc.tags)
            if exact or dir_match or group_match:
                matched_any = True
                key = str(sc.path.resolve())
                if key in seen:
                    continue
                lvl = sc.infer_level()
                if lvl == "full" and not allow_full and not exact and not (is_prefix and prefix == "full"):
                    skipped_full.append(sc)
                    continue
                seen.add(key)
                chosen.append(sc)
                if exact:
                    explicit_names.append(sc.name)
        if not matched_any:
            raise ValueError(f"selector {raw_sel!r} matched no scenario")

    return chosen, skipped_full, explicit_names


def group_by_level(scenarios: Sequence[Scenario]) -> dict[str, list[Scenario]]:
    """Group scenarios into ordered buckets: code, frozen, full."""
    groups: dict[str, list[Scenario]] = {"code": [], "frozen": [], "full": []}
    for sc in scenarios:
        lvl = sc.infer_level()
        groups[lvl].append(sc)
    return {k: v for k, v in groups.items() if v}


def _effective_jobs(level: str, requested_jobs: int, *, fake: bool, min_mem_gib: float | None) -> int:
    if level == "full":
        return 1  # Contract: full runs one process at a time.
    jobs = max(1, int(requested_jobs))
    if fake or jobs == 1:
        return jobs
    avail = free_memory_gib()
    if avail is None:
        return jobs
    floor = DEFAULT_MIN_MEM_GIB[level] if min_mem_gib is None else min_mem_gib
    headroom = max(0.0, avail - floor)
    per_worker = _WORKER_RAM_GIB[level]
    affordable = max(1, int(headroom // per_worker) + 1)
    return max(1, min(jobs, affordable))


def _reset_between_cases(bridge: Any, timeout: float = 15.0) -> None:
    """Restore clean starting state between scenarios on a reused process."""
    if bridge.has_command("lab.reset"):
        bridge.call("lab.reset", timeout=timeout)
    elif bridge.has_command("lab.load"):
        try:
            bridge.call("lab.load default", timeout=timeout)
        except Exception:
            pass
    elif bridge.has_command("save.reload"):
        bridge.call("save.reload", timeout=timeout)


def _make_out_dir(out_arg: str | None) -> Path | None:
    if not out_arg:
        return None
    p = Path(out_arg)
    if p.exists():
        if not p.is_dir():
            raise ValueError(f"--out path exists and is not a directory: {p}")
        if any(p.iterdir()):
            sub = Path(tempfile.mkdtemp(prefix="run-", dir=str(p)))
            return sub
        return p
    p.mkdir(parents=True, exist_ok=True)
    return p


def _run_worker_batch(
    level: str,
    worker_idx: int,
    scenarios: list[Scenario],
    *,
    exe: Path | None,
    data_dir: Path | None,
    frozen_file: Path | None,
    save_src: Path | None,
    mods_src: Path | None,
    hidden: bool,
    fake: bool,
    fake_args: Sequence[str],
    batch_size: int,
    timeout: float,
    min_mem_gib: float | None,
    keep_logs: bool,
    fail_fast_event: threading.Event,
    out_dir: Path | None,
    scratch_root: Path | None,
    isolated_label: str | None = None,
) -> tuple[list[dict[str, Any]], float]:
    """Run a list of scenarios on one GameProcess (restarting if the process dies mid-batch)."""
    rows: list[dict[str, Any]] = []
    peak_mb = 0.0
    proc: GameProcess | None = None
    bridge = None
    ran_on_proc = 0

    def start_proc(sc: Scenario) -> tuple[GameProcess, Any]:
        # Per-scenario save/mods override if specified
        sc_save = Path(sc.save) if sc.save else save_src
        sc_mods = Path(sc.mods) if sc.mods else mods_src
        gp = GameProcess(
            level=level,
            exe=exe,
            data_dir=data_dir,
            frozen_file=frozen_file,
            save_src=sc_save,
            mods_src=sc_mods,
            hidden=hidden,
            fake=fake,
            fake_args=fake_args,
            min_mem_gib=min_mem_gib,
            cmd_timeout=max(timeout, sc.timeout),
            scratch_root=scratch_root,
            keep_log=keep_logs,
        )
        br = gp.start()
        return gp, br

    def stop_proc(gp: GameProcess | None, label: str) -> None:
        nonlocal peak_mb
        if gp is None:
            return
        log_dst = None
        if out_dir is not None and (gp._failed_flag or keep_logs):
            safe = "".join(c if c.isalnum() or c in "._-" else "_" for c in label)
            log_dst = out_dir / "logs" / f"{level}-w{worker_idx}-{safe}.log"
        gp.stop(save_log_to=log_dst)
        if gp.peak_rss_mb > peak_mb:
            peak_mb = gp.peak_rss_mb

    try:
        for idx, sc in enumerate(scenarios):
            if fail_fast_event.is_set():
                break

            # If scenario specifies its own custom save or mods, give it a fresh process.
            needs_own = bool(sc.save or sc.mods)
            if proc is not None and (needs_own or not proc.alive()):
                stop_proc(proc, f"before-{sc.name}")
                proc = None
                bridge = None
                ran_on_proc = 0

            if proc is None:
                try:
                    proc, bridge = start_proc(sc)
                    ran_on_proc = 0
                except InsufficientMemoryError as exc:
                    rows.append({
                        "name": sc.name,
                        "path": str(sc.path),
                        "level": level,
                        "status": STATUS_TOOL_FAULT,
                        "reason": str(exc),
                        "elapsed_s": 0.0,
                        "subcases": sc.case_count,
                        "commands_run": 0,
                        "observed_data": {},
                        "last_commands": [],
                        "state": None,
                        "log_errors": [],
                    })
                    fail_fast_event.set()
                    break
                except GameProcessError as exc:
                    # If the binary itself failed to start cleanly on an empty worker, do not
                    # respawn it repeatedly for every remaining scenario in this worker.
                    for rem in scenarios[idx:]:
                        rows.append({
                            "name": rem.name,
                            "path": str(rem.path),
                            "level": level,
                            "status": STATUS_TOOL_FAULT,
                            "reason": f"failed to start game process: {exc}",
                            "elapsed_s": 0.0,
                            "subcases": rem.case_count,
                            "commands_run": 0,
                            "observed_data": {},
                            "last_commands": [],
                            "state": None,
                            "log_errors": [],
                        })
                    break
            elif ran_on_proc > 0:
                try:
                    _reset_between_cases(bridge, timeout=min(15.0, timeout))
                except (BridgeError, BridgeDisconnectedError, BridgeTimeoutError, Exception) as exc:
                    # Reset failed -> recycle process cleanly before running this scenario.
                    proc.mark_failed()
                    stop_proc(proc, f"reset-fail-{sc.name}")
                    proc = None
                    bridge = None
                    ran_on_proc = 0
                    try:
                        proc, bridge = start_proc(sc)
                    except GameProcessError as start_exc:
                        rows.append({
                            "name": sc.name,
                            "path": str(sc.path),
                            "level": level,
                            "status": STATUS_TOOL_FAULT,
                            "reason": f"reset failed ({exc}) and restart failed ({start_exc})",
                            "elapsed_s": 0.0,
                            "subcases": sc.case_count,
                            "commands_run": 0,
                            "observed_data": {},
                            "last_commands": [],
                            "state": None,
                            "log_errors": [],
                        })
                        continue

            row = execute_scenario(sc, bridge, proc, level=level, batch_size=batch_size)
            row["shared_process"] = (len(scenarios) > 1 and isolated_label is None)
            ran_on_proc += 1

            if proc.peak_rss_mb > peak_mb:
                peak_mb = proc.peak_rss_mb

            if row["status"] in (STATUS_FAILED, STATUS_TOOL_FAULT):
                proc.mark_failed()
                # If process crashed, hung, or emitted fatal log errors, restart fresh for the next case.
                if not proc.alive() or row.get("log_errors") or "hang/timeout" in row.get("reason", ""):
                    log_tag = isolated_label or sc.name
                    stop_proc(proc, log_tag)
                    if proc.preserved_log:
                        row["log_file"] = str(proc.preserved_log)
                    proc = None
                    bridge = None
                    ran_on_proc = 0

            rows.append(row)
            if needs_own and proc is not None:
                stop_proc(proc, sc.name)
                proc = None
                bridge = None
                ran_on_proc = 0

            if row["status"] in (STATUS_FAILED, STATUS_TOOL_FAULT) and fail_fast_event is not None:
                # Set by caller only if --fail-fast is active (we pass a real event only when enabled)
                pass
    finally:
        if proc is not None:
            stop_proc(proc, isolated_label or "end")

    return rows, peak_mb


def run_suite(
    scenarios: Sequence[Scenario],
    *,
    exe: Path | None = None,
    data_dir: Path | None = None,
    frozen_file: Path | None = None,
    save_src: Path | None = None,
    mods_src: Path | None = None,
    jobs: int = 1,
    batch_size: int = MAX_BATCH_CMDS,
    timeout: float = 30.0,
    min_mem_gib: float | None = None,
    hidden: bool = False,
    fake: bool = False,
    fake_args: Sequence[str] = (),
    retry_isolated: bool = False,
    fail_fast: bool = False,
    keep_logs: bool = False,
    out_dir: Path | None = None,
    scratch_root: Path | None = None,
    skipped_full: Sequence[Scenario] = (),
) -> dict[str, Any]:
    """Execute selected scenarios grouped by level, returning full structured report."""
    suite_t0 = time.monotonic()
    groups = group_by_level(scenarios)
    all_rows: list[dict[str, Any]] = []
    level_stats: dict[str, dict[str, Any]] = {}
    stop_event = threading.Event() if fail_fast else None

    for level in ("code", "frozen", "full"):
        lvl_scenarios = groups.get(level)
        if not lvl_scenarios:
            continue

        lvl_t0 = time.monotonic()

        # If frozen level has no frozen snapshot (and not --fake), mark cleanly as not reachable!
        if level == "frozen" and not fake and (frozen_file is None or not frozen_file.is_file()):
            lvl_rows = []
            for sc in lvl_scenarios:
                lvl_rows.append({
                    "name": sc.name,
                    "path": str(sc.path),
                    "level": level,
                    "status": STATUS_NOT_REACHABLE,
                    "reason": "frozen world snapshot not found (generate with `lab.freeze` or pass --frozen-file)",
                    "elapsed_s": 0.0,
                    "subcases": sc.case_count,
                    "commands_run": 0,
                    "observed_data": {},
                    "last_commands": [],
                    "state": None,
                    "log_errors": [],
                })
            all_rows.extend(lvl_rows)
            level_stats[level] = _summarize_level(level, lvl_rows, time.monotonic() - lvl_t0, 0.0, 0)
            continue

        n_workers = min(len(lvl_scenarios), _effective_jobs(level, jobs, fake=fake, min_mem_gib=min_mem_gib))
        # Partition scenarios round-robin across workers so heavy tables spread evenly
        buckets: list[list[Scenario]] = [[] for _ in range(n_workers)]
        for i, sc in enumerate(lvl_scenarios):
            buckets[i % n_workers].append(sc)

        lvl_rows_by_name: dict[str, dict[str, Any]] = {}
        lvl_peak_mb = 0.0

        def worker_fn(w_idx: int, w_scenarios: list[Scenario]) -> tuple[list[dict[str, Any]], float]:
            dummy_ev = stop_event if stop_event is not None else threading.Event()
            res_rows, w_peak = _run_worker_batch(
                level,
                w_idx,
                w_scenarios,
                exe=exe,
                data_dir=data_dir,
                frozen_file=frozen_file,
                save_src=save_src,
                mods_src=mods_src,
                hidden=hidden,
                fake=fake,
                fake_args=fake_args,
                batch_size=batch_size,
                timeout=timeout,
                min_mem_gib=min_mem_gib,
                keep_logs=keep_logs,
                fail_fast_event=dummy_ev,
                out_dir=out_dir,
                scratch_root=scratch_root,
            )
            if fail_fast and stop_event is not None:
                if any(r["status"] in (STATUS_FAILED, STATUS_TOOL_FAULT) for r in res_rows):
                    stop_event.set()
            return res_rows, w_peak

        if n_workers == 1:
            if fail_fast:
                # Run one by one inside the single worker, honoring fail-fast cleanly
                w_rows, w_peak = _run_single_worker_failfast(
                    level,
                    buckets[0],
                    exe=exe,
                    data_dir=data_dir,
                    frozen_file=frozen_file,
                    save_src=save_src,
                    mods_src=mods_src,
                    hidden=hidden,
                    fake=fake,
                    fake_args=fake_args,
                    batch_size=batch_size,
                    timeout=timeout,
                    min_mem_gib=min_mem_gib,
                    keep_logs=keep_logs,
                    out_dir=out_dir,
                    scratch_root=scratch_root,
                    stop_event=stop_event,
                )
            else:
                w_rows, w_peak = worker_fn(0, buckets[0])
            lvl_peak_mb = max(lvl_peak_mb, w_peak)
            for r in w_rows:
                lvl_rows_by_name[r["name"]] = r
        else:
            with ThreadPoolExecutor(max_workers=n_workers) as pool:
                futs = [pool.submit(worker_fn, i, b) for i, b in enumerate(buckets) if b]
                for fut in as_completed(futs):
                    w_rows, w_peak = fut.result()
                    lvl_peak_mb = max(lvl_peak_mb, w_peak)
                    for r in w_rows:
                        lvl_rows_by_name[r["name"]] = r

        # Preserve original scenario order
        ordered_lvl_rows = [lvl_rows_by_name[sc.name] for sc in lvl_scenarios if sc.name in lvl_rows_by_name]

        # Optional --retry-isolated for failures that occurred on a shared process
        if retry_isolated:
            sc_map = {sc.name: sc for sc in lvl_scenarios}
            for row in ordered_lvl_rows:
                if row["status"] == STATUS_FAILED and row.get("shared_process"):
                    retry_rows, r_peak = _run_worker_batch(
                        level,
                        99,
                        [sc_map[row["name"]]],
                        exe=exe,
                        data_dir=data_dir,
                        frozen_file=frozen_file,
                        save_src=save_src,
                        mods_src=mods_src,
                        hidden=hidden,
                        fake=fake,
                        fake_args=fake_args,
                        batch_size=batch_size,
                        timeout=timeout,
                        min_mem_gib=min_mem_gib,
                        keep_logs=keep_logs,
                        fail_fast_event=threading.Event(),
                        out_dir=out_dir,
                        scratch_root=scratch_root,
                        isolated_label=f"retry-{row['name']}",
                    )
                    lvl_peak_mb = max(lvl_peak_mb, r_peak)
                    if retry_rows:
                        row["retry"] = {
                            "status": retry_rows[0]["status"],
                            "reason": retry_rows[0]["reason"],
                            "elapsed_s": retry_rows[0]["elapsed_s"],
                        }

        all_rows.extend(ordered_lvl_rows)
        level_stats[level] = _summarize_level(
            level, ordered_lvl_rows, time.monotonic() - lvl_t0, lvl_peak_mb, n_workers
        )

        if fail_fast and stop_event is not None and stop_event.is_set():
            break

    return _build_report(
        all_rows,
        level_stats=level_stats,
        total_elapsed_s=time.monotonic() - suite_t0,
        mode="fake" if fake else "real",
        skipped_full=[sc.name for sc in skipped_full],
    )


def _run_single_worker_failfast(
    level: str,
    scenarios: list[Scenario],
    *,
    exe: Path | None,
    data_dir: Path | None,
    frozen_file: Path | None,
    save_src: Path | None,
    mods_src: Path | None,
    hidden: bool,
    fake: bool,
    fake_args: Sequence[str],
    batch_size: int,
    timeout: float,
    min_mem_gib: float | None,
    keep_logs: bool,
    out_dir: Path | None,
    scratch_root: Path | None,
    stop_event: threading.Event | None,
) -> tuple[list[dict[str, Any]], float]:
    """Run scenarios sequentially on a shared process, stopping immediately on first failure."""
    rows: list[dict[str, Any]] = []
    peak_mb = 0.0
    proc: GameProcess | None = None
    bridge = None
    ran = 0

    def stop_cur(tag: str) -> None:
        nonlocal proc, bridge, peak_mb, ran
        if proc is None:
            return
        log_dst = None
        if out_dir is not None and (proc._failed_flag or keep_logs):
            safe = "".join(c if c.isalnum() or c in "._-" else "_" for c in tag)
            log_dst = out_dir / "logs" / f"{level}-w0-{safe}.log"
        proc.stop(save_log_to=log_dst)
        if proc.peak_rss_mb > peak_mb:
            peak_mb = proc.peak_rss_mb
        proc = None
        bridge = None
        ran = 0

    try:
        for sc in scenarios:
            if stop_event is not None and stop_event.is_set():
                break
            if proc is None or not proc.alive():
                stop_cur(f"before-{sc.name}")
                try:
                    proc = GameProcess(
                        level=level,
                        exe=exe,
                        data_dir=data_dir,
                        frozen_file=frozen_file,
                        save_src=Path(sc.save) if sc.save else save_src,
                        mods_src=Path(sc.mods) if sc.mods else mods_src,
                        hidden=hidden,
                        fake=fake,
                        fake_args=fake_args,
                        min_mem_gib=min_mem_gib,
                        cmd_timeout=max(timeout, sc.timeout),
                        scratch_root=scratch_root,
                        keep_log=keep_logs,
                    )
                    bridge = proc.start()
                    ran = 0
                except GameProcessError as exc:
                    rows.append({
                        "name": sc.name,
                        "path": str(sc.path),
                        "level": level,
                        "status": STATUS_TOOL_FAULT,
                        "reason": f"failed to start game process: {exc}",
                        "elapsed_s": 0.0,
                        "subcases": sc.case_count,
                        "commands_run": 0,
                        "observed_data": {},
                        "last_commands": [],
                        "state": None,
                        "log_errors": [],
                    })
                    if stop_event is not None:
                        stop_event.set()
                    break
            elif ran > 0:
                _reset_between_cases(bridge, timeout=min(15.0, timeout))

            row = execute_scenario(sc, bridge, proc, level=level, batch_size=batch_size)
            row["shared_process"] = len(scenarios) > 1
            ran += 1
            if proc.peak_rss_mb > peak_mb:
                peak_mb = proc.peak_rss_mb
            rows.append(row)
            if row["status"] in (STATUS_FAILED, STATUS_TOOL_FAULT):
                proc.mark_failed()
                stop_cur(sc.name)
                if stop_event is not None:
                    stop_event.set()
                break
    finally:
        stop_cur("end")
    return rows, peak_mb


def _summarize_level(
    level: str,
    rows: Sequence[dict[str, Any]],
    elapsed_s: float,
    peak_mb: float,
    workers: int,
) -> dict[str, Any]:
    counts = {s: 0 for s in (STATUS_OBSERVED, STATUS_FAILED, STATUS_NOT_REACHABLE, STATUS_TOOL_FAULT)}
    subcases = 0
    commands = 0
    for r in rows:
        st = r.get("status", STATUS_TOOL_FAULT)
        counts[st] = counts.get(st, 0) + 1
        subcases += int(r.get("subcases", 1))
        commands += int(r.get("commands_run", 0))
    cpm = round(len(rows) * 60.0 / elapsed_s, 1) if elapsed_s > 0 else 0.0
    scpm = round(subcases * 60.0 / elapsed_s, 1) if elapsed_s > 0 else 0.0
    scps = round(subcases / elapsed_s, 1) if elapsed_s > 0 else 0.0
    return {
        "level": level,
        "cases": len(rows),
        "subcases": subcases,
        "commands_run": commands,
        "elapsed_s": round(elapsed_s, 3),
        "cases_per_min": cpm,
        "subcases_per_min": scpm,
        "subcases_per_sec": scps,
        "peak_rss_mb": round(peak_mb, 1),
        "workers": workers,
        "counts": counts,
    }


def _compute_exit_code(counts: dict[str, int]) -> int:
    if counts.get(STATUS_FAILED, 0) > 0:
        return 1
    if counts.get(STATUS_TOOL_FAULT, 0) > 0:
        return 2
    if counts.get(STATUS_NOT_REACHABLE, 0) > 0:
        return 3
    return 0


def _build_report(
    rows: list[dict[str, Any]],
    *,
    level_stats: dict[str, dict[str, Any]],
    total_elapsed_s: float,
    mode: str,
    skipped_full: Sequence[str] = (),
) -> dict[str, Any]:
    counts = {s: 0 for s in (STATUS_OBSERVED, STATUS_FAILED, STATUS_NOT_REACHABLE, STATUS_TOOL_FAULT)}
    total_subcases = 0
    total_commands = 0
    for r in rows:
        st = r.get("status", STATUS_TOOL_FAULT)
        counts[st] = counts.get(st, 0) + 1
        total_subcases += int(r.get("subcases", 1))
        total_commands += int(r.get("commands_run", 0))

    exit_code = _compute_exit_code(counts)
    cpm = round(len(rows) * 60.0 / total_elapsed_s, 1) if total_elapsed_s > 0 else 0.0
    scpm = round(total_subcases * 60.0 / total_elapsed_s, 1) if total_elapsed_s > 0 else 0.0
    scps = round(total_subcases / total_elapsed_s, 1) if total_elapsed_s > 0 else 0.0
    return {
        "tool": "ceus-playtest",
        "mode": mode,
        "ok": exit_code == 0,
        "exit_code": exit_code,
        "elapsed_s": round(total_elapsed_s, 3),
        "cases": len(rows),
        "subcases": total_subcases,
        "commands_run": total_commands,
        "cases_per_min": cpm,
        "subcases_per_min": scpm,
        "subcases_per_sec": scps,
        "counts": counts,
        "levels": level_stats,
        "skipped_full": list(skipped_full),
        "rows": rows,
    }


def render_report(report: dict[str, Any]) -> str:
    """Render concise, human-readable output: one line per case, then per-level summary & failures."""
    lines: list[str] = []
    mode_tag = f" ({report.get('mode', 'real')})" if report.get("mode") else ""
    lines.append(f"Ceus Playtest Results{mode_tag}")
    lines.append("")

    for row in report["rows"]:
        st = row["status"]
        lvl = row.get("level", "?")
        el = float(row.get("elapsed_s", 0.0))
        sub = int(row.get("subcases", 1))
        sub_txt = f" ({sub} rows)" if sub > 1 else ""
        retry_txt = ""
        if isinstance(row.get("retry"), dict):
            retry_txt = f" [isolated retry: {row['retry']['status']}]"
        reason = f" - {row['reason']}" if row.get("reason") else ""
        lines.append(f"  [{st:<13}] {row['name']:<28} {lvl:<7} {el:6.2f}s{sub_txt}{retry_txt}{reason}")

    lines.append("")
    lines.append("Summary by level:")
    for lvl, st in report.get("levels", {}).items():
        c = st["counts"]
        scps = st.get("subcases_per_sec", round(st["subcases"] / st["elapsed_s"], 1) if st["elapsed_s"] > 0 else 0.0)
        lines.append(
            f"  {lvl:<8} cases={st['cases']} (rows={st['subcases']}, cmds={st.get('commands_run', 0)})  "
            f"observed={c['observed']} failed={c['failed']} "
            f"not_reachable={c['not reachable']} tool_fault={c['tool fault']}  "
            f"time={st['elapsed_s']:.2f}s  rate={scps:.1f} rows/s ({st['subcases_per_min']:.1f}/min)  "
            f"peak={st['peak_rss_mb']:.1f} MB"
        )

    c_tot = report["counts"]
    tot_scps = report.get("subcases_per_sec", round(report["subcases"] / report["elapsed_s"], 1) if report["elapsed_s"] > 0 else 0.0)
    lines.append(
        f"Total: {report['cases']} scenarios ({report['subcases']} rows, {report.get('commands_run', 0)} cmds) "
        f"in {report['elapsed_s']:.2f}s ({tot_scps:.1f} rows/s, {report['subcases_per_min']:.1f} rows/min) | "
        f"observed={c_tot['observed']} failed={c_tot['failed']} "
        f"not_reachable={c_tot['not reachable']} tool_fault={c_tot['tool fault']} | "
        f"exit={report['exit_code']}"
    )
    if report.get("skipped_full"):
        lines.append(
            f"Skipped {len(report['skipped_full'])} full-level scenario(s) (pass --full or name them explicitly)."
        )

    # Detailed failure diagnostics
    bad = [r for r in report["rows"] if r["status"] in (STATUS_FAILED, STATUS_TOOL_FAULT)]
    if bad:
        lines.append("")
        lines.append("Failure details:")
        for r in bad:
            lines.append(f"  * {r['name']} [{r['status']}] ({r.get('level')}): {r.get('reason')}")
            if r.get("last_commands"):
                lines.append(f"    last commands: {', '.join(r['last_commands'][-5:])}")
            if r.get("state"):
                lines.append(f"    state: {json.dumps(r['state'], separators=(',', ':'))}")
            if r.get("log_errors"):
                lines.append("    log errors:")
                for err_line in r["log_errors"][:5]:
                    lines.append(f"      {err_line}")
            if r.get("log_file"):
                lines.append(f"    log file: {r['log_file']}")
    return "\n".join(lines)


def render_plan(scenarios: Sequence[Scenario], skipped_full: Sequence[Scenario], jobs: int) -> dict[str, Any]:
    groups = group_by_level(scenarios)
    plan_levels: dict[str, Any] = {}
    for lvl, items in groups.items():
        plan_levels[lvl] = {
            "scenarios": len(items),
            "rows": sum(sc.case_count for sc in items),
            "max_workers": 1 if lvl == "full" else max(1, jobs),
            "names": [sc.name for sc in items],
        }
    return {
        "mode": "plan",
        "scenarios": len(scenarios),
        "rows": sum(sc.case_count for sc in scenarios),
        "levels": plan_levels,
        "skipped_full": [sc.name for sc in skipped_full],
    }


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(
        prog="playtest.py",
        description="Ceus bulk playtest runner (levels: offline, code, frozen, full).",
    )
    p.add_argument(
        "selectors",
        nargs="*",
        help="Scenario names, folder prefixes (e.g. code/ full/), file paths, or 'offline'.",
    )
    p.add_argument("--list", action="store_true", dest="do_list", help="List available scenarios and exit.")
    p.add_argument("--plan", action="store_true", help="Validate scenarios and print level plan without launching a game.")
    p.add_argument("--full", action="store_true", help="Include full-level scenarios (runs 1 process at a time).")
    p.add_argument("--jobs", type=int, default=1, help="Parallel worker processes for code/frozen (default: 1).")
    p.add_argument("--batch-size", type=int, default=MAX_BATCH_CMDS, help=f"Max commands per batch RPC (default: {MAX_BATCH_CMDS}).")
    p.add_argument("--json", action="store_true", dest="as_json", help="Emit machine-readable JSON to stdout.")
    p.add_argument("--out", default=None, help="Directory to write result.json, report.txt, and failure logs.")
    p.add_argument("--retry-isolated", action="store_true", help="Retry shared-process failures alone on a fresh process.")
    p.add_argument("--fail-fast", action="store_true", help="Stop after the first failed or tool-fault scenario.")
    p.add_argument("--exe", default=None, help="Path to Ceus executable (default: build/lab or build/console).")
    p.add_argument("--data", default=None, help="Path to Ceus read-only data folder (containing extracted/).")
    p.add_argument("--frozen-file", default=None, help="Path to frozen world snapshot (default: build/frozen.bin).")
    p.add_argument("--save", default=None, help="Seed save folder to copy into each run's isolated save dir.")
    p.add_argument("--mods", default=None, help="Test mods folder to copy/check (for scenarios or offline).")
    p.add_argument("--scenarios-dir", default=str(DEFAULT_SCENARIOS_DIR), help="Scenarios directory.")
    p.add_argument("--hidden", action="store_true", help="Use hidden --play launch instead of --lab.")
    p.add_argument("--fake", action="store_true", help="Run against fake_game.py (self-testing only).")
    p.add_argument("--fake-arg", action="append", default=[], help="Extra argument forwarded to fake_game.py.")
    p.add_argument("--timeout", type=float, default=30.0, help="Default command timeout in seconds (default: 30).")
    p.add_argument("--min-mem-gib", type=float, default=None, help="Override minimum free RAM preflight floor (GiB).")
    p.add_argument("--keep-logs", action="store_true", help="Keep process logs even when all cases succeed.")
    p.add_argument("--scratch", default=None, help="Base folder for temporary per-run scratch dirs.")
    return p


def main(argv: Sequence[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    scenarios_dir = Path(args.scenarios_dir)

    # Subcommand: `playtest.py offline`
    if args.selectors and args.selectors[0] == "offline":
        t0 = time.monotonic()
        rows = offline_mod.run_offline_suite(
            data_dir=args.data,
            mods_dir=args.mods,
            playtest_dir=_THIS_DIR,
        )
        elapsed = time.monotonic() - t0
        lvl_stats = {"offline": _summarize_level("offline", rows, elapsed, 0.0, 1)}
        report = _build_report(rows, level_stats=lvl_stats, total_elapsed_s=elapsed, mode="offline")
        return _emit_report(report, args.as_json, args.out)

    # Load all scenarios cleanly
    try:
        all_scenarios = discover_scenarios(scenarios_dir)
    except ScenarioParseError as exc:
        print(f"scenario parse error: {exc}", file=sys.stderr)
        return 2

    # `--list`
    if args.do_list:
        if args.as_json:
            payload = [
                {
                    "name": sc.name,
                    "level": sc.infer_level(),
                    "declared_level": sc.declared_level or "auto",
                    "format": sc.format,
                    "rows": sc.case_count,
                    "tags": sc.tags,
                    "description": sc.description,
                }
                for sc in all_scenarios
            ]
            print(json.dumps(payload, indent=2))
        else:
            print(f"Available scenarios ({len(all_scenarios)} in {scenarios_dir}):")
            for sc in all_scenarios:
                lvl = sc.infer_level()
                rows_s = f"{sc.case_count} rows" if sc.case_count > 1 else "1 case"
                desc = f" - {sc.description}" if sc.description else ""
                print(f"  {sc.name:<30} level={lvl:<7} ({rows_s}){desc}")
            print("  offline                        level=offline (no game process)")
        return 0

    try:
        selected, skipped_full, _ = select_scenarios(
            all_scenarios, args.selectors, scenarios_dir=scenarios_dir, allow_full=args.full
        )
    except (ValueError, ScenarioParseError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    if not selected:
        print("no scenarios selected (try --list, or pass --full for full-level scenarios)", file=sys.stderr)
        return 2

    # `--plan`
    if args.plan:
        plan = render_plan(selected, skipped_full, args.jobs)
        if args.as_json:
            print(json.dumps(plan, indent=2))
        else:
            print(f"Ceus Playtest Plan (offline validation only, no game launched)")
            print(f"Total: {plan['scenarios']} scenarios, {plan['rows']} expanded rows")
            for lvl, info in plan["levels"].items():
                print(
                    f"  level={lvl:<7} scenarios={info['scenarios']} rows={info['rows']} "
                    f"max_workers={info['max_workers']}: {', '.join(info['names'])}"
                )
            if plan["skipped_full"]:
                print(f"  skipped full (pass --full): {', '.join(plan['skipped_full'])}")
        return 0

    try:
        out_dir = _make_out_dir(args.out)
    except ValueError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    exe = None if args.fake else find_ceus_exe(args.exe)
    data_dir = None if args.fake else find_data_dir(args.data)
    frozen_file = Path(args.frozen_file) if args.frozen_file else find_frozen_file()
    save_src = Path(args.save) if args.save else None
    mods_src = Path(args.mods) if args.mods else None
    scratch_root = Path(args.scratch) if args.scratch else None

    report = run_suite(
        selected,
        exe=exe,
        data_dir=data_dir,
        frozen_file=frozen_file,
        save_src=save_src,
        mods_src=mods_src,
        jobs=args.jobs,
        batch_size=args.batch_size,
        timeout=args.timeout,
        min_mem_gib=args.min_mem_gib,
        hidden=args.hidden,
        fake=args.fake,
        fake_args=args.fake_arg,
        retry_isolated=args.retry_isolated,
        fail_fast=args.fail_fast,
        keep_logs=args.keep_logs,
        out_dir=out_dir,
        scratch_root=scratch_root,
        skipped_full=skipped_full,
    )
    return _emit_report(report, args.as_json, str(out_dir) if out_dir else None, already_reserved=True)


def _emit_report(
    report: dict[str, Any],
    as_json: bool,
    out_arg: str | None,
    *,
    already_reserved: bool = False,
) -> int:
    text = render_report(report)
    if out_arg:
        out_dir = Path(out_arg) if already_reserved else _make_out_dir(out_arg)
        assert out_dir is not None
        (out_dir / "result.json").write_text(
            json.dumps(report, indent=2, ensure_ascii=False) + "\n",
            encoding="utf-8",
            newline="\n",
        )
        (out_dir / "report.txt").write_text(text + "\n", encoding="utf-8", newline="\n")
    if as_json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    else:
        print(text)
    return int(report["exit_code"])


if __name__ == "__main__":
    raise SystemExit(main())
